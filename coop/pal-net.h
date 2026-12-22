#ifndef CITH_PAL_NET_H
#define CITH_PAL_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    PAL_NET_DEFAULT_PORT = 43725,
    PAL_NET_DISCOVERY_PORT = 43724,
};

#ifdef CITH_PAL_NATIVE_NET
/* Initializes the built-in native C socket lobby when no external lobby/session dir is set. */
bool pal_net_lobby_ensure(void);

/* Pumps native lobby / session housekeeping (non-blocking, safe from main thread). */
void pal_net_lobby_tick(void);

/* Shuts down all native sockets and threads cleanly (safe to call multiple times). */
void pal_net_shutdown(void);

/* Tears down any active native lobby session when returning to the Main Menu. */
void pal_net_leave_to_menu(void);

/* Pops a pending host-disconnect notice for guests so gameplay can return to Main Menu. */
bool pal_net_take_host_disconnect(char *reason, size_t cap);

/* Copies the local player's configured nickname (if any). */
void pal_net_local_name(char *out, size_t cap);
#else
static inline bool pal_net_lobby_ensure(void) { return false; }
static inline void pal_net_lobby_tick(void) {}
static inline void pal_net_shutdown(void) {}
static inline void pal_net_leave_to_menu(void) {}
static inline bool pal_net_take_host_disconnect(char *reason, size_t cap) { (void)reason; (void)cap; return false; }
static inline void pal_net_local_name(char *out, size_t cap) { if (out && cap) out[0] = '\0'; }
#endif

typedef enum {
    PAL_JOIN_ERR_NONE = 0,
    PAL_JOIN_ERR_FAILED = 1,
    PAL_JOIN_ERR_VERSION = 2,
    PAL_JOIN_ERR_FULL = 3,
    PAL_JOIN_ERR_PASSWORD_REQUIRED = 4,
    PAL_JOIN_ERR_WRONG_PASSWORD = 5,
} PalJoinError;

typedef struct {
    char lobby_name[49];
    char password[33];
    uint8_t max_players;   /* 2..8 */
    bool is_public;        /* true=listed in browser, false=private/unlisted (code only) */
    bool online_enabled;   /* true=coop-forwarder, false=LAN only */
} PalLobbySettings;

typedef struct {
    char name[25];
    uint8_t seat;   /* 1..8 */
    uint8_t color;  /* 1..9, or 0 if unknown */
    bool is_host;
    bool is_local;
} PalLobbyPlayer;

typedef struct {
    char name[64];
    char room_code[8];
    char address[64];
    char description[64];
    uint16_t port;
    uint8_t players;
    uint8_t capacity;
    bool is_online;
    bool has_password;
} PalBrowserEntry;

/* Testing helpers (direct host/guest control without UI). */
bool pal_net_start_host(const char *lobby_name, uint16_t port, uint16_t discovery_port,
                        const char *player_name, uint8_t preferred_color, uint16_t *bound_port,
                        uint16_t *bound_discovery_port);
bool pal_net_start_guest(const char *address, uint16_t port, const char *player_name,
                         bool hold_for_profile);
bool pal_net_start_guest_ex(const char *address, uint16_t port, const char *player_name,
                            bool hold_for_profile, const char *password);
bool pal_net_start_guest_room(const char *room_code, const char *player_name,
                              bool hold_for_profile);
bool pal_net_start_guest_room_ex(const char *room_code, const char *player_name,
                                 bool hold_for_profile, const char *password);
void pal_net_get_lobby_settings(PalLobbySettings *out);
void pal_net_apply_lobby_settings(const PalLobbySettings *in);
uint8_t pal_net_active_player_count(void);
unsigned pal_net_list_players(char names[][25], unsigned max_entries);
unsigned pal_net_list_lobby_players(PalLobbyPlayer *out, unsigned max_entries);
bool pal_net_get_connected_lobby_name(char *out, size_t cap);
uint8_t pal_net_local_color(void);
unsigned pal_net_browser_count(void);
bool pal_net_browser_get(unsigned index, PalBrowserEntry *out);
bool pal_net_browser_busy(void);
const char *pal_net_browser_status(void);
void pal_net_browser_refresh(void);
bool pal_net_browser_join(unsigned raw_index, const char *password);
bool pal_net_connect_direct(const char *code_or_addr, const char *password);
int  pal_net_last_join_error(void);
void pal_net_clear_join_error(void);
bool pal_net_get_room_code(char *out, size_t cap);
bool pal_net_online_accepted(void);
void pal_net_set_online_accepted(bool accepted);
bool pal_net_public_lobby(void);
void pal_net_set_public_lobby(bool is_public);
bool pal_net_censor_code(void);
void pal_net_set_censor_code(bool censor);
bool pal_net_host_online_enabled(void);
void pal_net_set_host_online_enabled(bool enabled);
bool pal_net_copy_to_clipboard(const char *text);
bool pal_net_is_room_code_text(const char *s);
void pal_net_stop_session(void);
bool pal_net_is_active(void);
int pal_net_role(void);
int pal_net_seat(void);
void pal_net_admit_guest(void);
bool pal_net_kick_player(uint8_t seat);
bool pal_net_select_color(uint8_t color);
void pal_net_set_player_name(const char *name);

#endif
