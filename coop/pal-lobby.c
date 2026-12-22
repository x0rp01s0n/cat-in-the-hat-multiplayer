#include "pal-lobby.h"
#include "pal-env.h"
#include "pal-net.h"
#include "pal-platform.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SERVER_COUNT = 3, LABEL_SIZE = 64 };
static int configured = -1;
static char temporary[PATH_MAX], request[PATH_MAX], view[PATH_MAX], accept[PATH_MAX];
static char status[LABEL_SIZE], servers[SERVER_COUNT][LABEL_SIZE];
static uint64_t next_read, next_accept;
static bool attached;
static PalFileStamp old_view;

static bool path(char out[PATH_MAX], const char *dir, const char *name)
{
    int n = snprintf(out, PATH_MAX, "%s/%s", dir, name);
    return n >= 0 && n < PATH_MAX;
}

static bool configure(void)
{
    if (configured < 0) {
        (void)pal_net_lobby_ensure();
        const char *dir = PAL_ENV(LOBBY_DIR);
        const char *session = getenv("CITH_SESSION_DIR");
        configured = dir && *dir && (!session || !*session) &&
            path(temporary, dir, "request.game") && path(request, dir, "request") &&
            path(view, dir, "view") && path(accept, dir, "accept");
    }
    return configured != 0;
}

bool pal_lobby_available(void)
{
    if (!configure()) return false;
#ifdef CITH_PAL_NATIVE_NET
    if (attached && pal_net_lobby_ensure() && !pal_net_is_active()) {
        attached = false;
        next_accept = 0;
        (void)pal_setenv("CITH_SESSION_DIR", "");
        (void)pal_setenv("CITH_SESSION_SLOT", "");
        (void)pal_setenv("CITH_PAL_SEAT", "");
        pal_session_bump_epoch();
    }
#endif
    return !attached;
}

void pal_lobby_on_frontend_menu(void)
{
    if (!configure()) return;
#ifdef CITH_PAL_NATIVE_NET
    if (pal_net_lobby_ensure()) {
        pal_net_leave_to_menu();
        if (attached) {
            attached = false;
            next_accept = 0;
            (void)pal_setenv("CITH_SESSION_DIR", "");
            (void)pal_setenv("CITH_SESSION_SLOT", "");
            (void)pal_setenv("CITH_PAL_SEAT", "");
            pal_session_bump_epoch();
        }
    }
#endif
}

bool pal_lobby_has_session(void)
{
    return attached;
}

static uint64_t milliseconds(void)
{
    return pal_monotonic_ms();
}

int pal_lobby_poll_session(void)
{
    pal_net_lobby_tick();
    if (!pal_lobby_available()) return 0;
    uint64_t now = milliseconds();
    if (now && now < next_accept) return 0;
    next_accept = now + 50;
    PalFile *in = pal_fopen(accept, "r");
    if (!in) return 0;
    char header[24], directory[PATH_MAX];
    unsigned role, seat;
    bool read = pal_fgets(header, sizeof header, in) && pal_fgets(directory, sizeof directory, in);
    pal_fclose(in);
    if (!read || sscanf(header, "CITHXATT1 %u %u", &role, &seat) != 2 ||
        (role == 1 ? seat != 1 : role != 2 || seat < 2 || seat > 8) || !pal_path_is_absolute(directory)) return 0;
    char *end = strpbrk(directory, "\r\n");
    if (!end) return 0;
    *end = '\0';
    char role_text[] = {(char)('0' + role), '\0'}, seat_text[] = {(char)('0' + seat), '\0'};
    if (!pal_setenv("CITH_SESSION_SLOT", role_text) || !pal_setenv("CITH_PAL_SEAT", seat_text) ||
        !pal_setenv("CITH_SESSION_DIR", directory)) return 0;
    attached = true;
    pal_session_bump_epoch();
    fprintf(stderr, "CITH Co-op: attached running title role=%u seat=%u\n", role, seat);
    return (int)role;
}

bool pal_lobby_request(const char *command, const char *optimistic_status)
{
    if (!pal_lobby_available() || !command || !*command || strpbrk(command, "\r\n")) return false;
    PalFile *out = pal_fopen(temporary, "wb");
    if (!out) return false;
    const bool written = pal_fprintf(out, "%s\n", command) > 0;
    PalFileStamp previous = {0};
    if (optimistic_status) pal_file_stamp(view, &previous);
    if (pal_fclose(out) != 0 || !written || !pal_replace_file(temporary, request)) return false;
    if (optimistic_status) {
        old_view = previous;
        snprintf(status, sizeof status, "%s", optimistic_status);
        next_read = 0;
    }
    pal_net_lobby_tick();
    return true;
}

void pal_lobby_action(enum PalLobbyAction action, unsigned index)
{
    char command[16];
    switch (action) {
    case PAL_LOBBY_HOST: strcpy(command, "host"); break;
    case PAL_LOBBY_REFRESH: strcpy(command, "refresh"); break;
    case PAL_LOBBY_DIRECT: strcpy(command, "direct"); break;
    case PAL_LOBBY_JOIN:
        if (index >= SERVER_COUNT) return;
        snprintf(command, sizeof(command), "join %u", index);
        break;
    default: return;
    }
    const char *pending = action == PAL_LOBBY_REFRESH ? "Searching..." :
                          action == PAL_LOBBY_HOST ? "Starting host..." : "Joining...";
    if (pal_lobby_request(command, pending) && action == PAL_LOBBY_REFRESH)
        /* Don't let a click on the previous list select a newly discovered host. */
        memset(servers, 0, sizeof servers);
}

static void label(PalFile *in, char out[LABEL_SIZE])
{
    unsigned n = 0;
    for (int c; (c = pal_fgetc(in)) != EOF && c != '\n'; )
        if (n + 1 < LABEL_SIZE && c >= 32 && c <= 126) out[n++] = (char)c;
    out[n] = '\0';
}

static void read_view(void)
{
    if (!configure()) return;
    pal_net_lobby_tick();
    uint64_t now = milliseconds();
    if (now < next_read) return;
    next_read = now + 100;
    PalFile *in = pal_fopen(view, "r");
    if (!in) return;
    PalFileStamp current = {0};
    if (old_view.valid && pal_stream_stamp(in, &current) && pal_file_stamp_same(current, old_view)) {
        pal_fclose(in);
        return;
    }
    old_view.valid = false;
    label(in, status);
    for (unsigned i = 0; i < SERVER_COUNT; ++i) label(in, servers[i]);
    pal_fclose(in);
}

const char *pal_lobby_status(void)
{
    read_view();
    return *status ? status : NULL;
}

const char *pal_lobby_server(unsigned index)
{
    read_view();
    return index < SERVER_COUNT && *servers[index] ? servers[index] : NULL;
}
