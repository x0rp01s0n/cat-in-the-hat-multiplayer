#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <direct.h>
#endif

#ifdef CITH_TARGET_PS2
#include "../cith-recomp/ps2/cith_ps2_pal_bridge.h"
#elif !defined(_WIN32) && !defined(CITH_PAL_NET_NO_SDL) && defined(__has_include) && __has_include(<SDL3/SDL.h>)
#define CITH_PAL_NET_HAS_SDL 1
#include <SDL3/SDL.h>
#endif
#include "pal-net.h"
#include "pal-coopnet-config.h"
#include "pal-coopnet-stream.h"
#include "pal-env.h"
#include "pal-platform.h"
#include "pal-store.h"
#include "coopnet/coopnet.h"

#ifdef CITH_PAL_NATIVE_NET

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <direct.h>
typedef SOCKET PalSocket;
#define PAL_INVALID_SOCK INVALID_SOCKET
#define pal_close_sock closesocket
#define pal_sock_errno() WSAGetLastError()
#define PAL_EWOULDBLOCK WSAEWOULDBLOCK
#define PAL_EINPROGRESS WSAEINPROGRESS
#define PAL_EINTR WSAEINTR
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
typedef int PalSocket;
#define PAL_INVALID_SOCK (-1)
#define pal_close_sock close
#define pal_sock_errno() errno
#define PAL_EWOULDBLOCK EWOULDBLOCK
#define PAL_EINPROGRESS EINPROGRESS
#define PAL_EINTR EINTR
#endif

#define LOBBY_DIR "mem://lobby"
#define SESSION_DIR "mem://session"

enum {
    PAL_WIRE_VERSION = 11,
    PAL_CAPACITY = 8,
    PAL_COLOR_COUNT = 9,
    PAL_NAME_LIMIT = 24,
    PAL_LOBBY_NAME_LIMIT = 64,
    PAL_HISTORY_MAX = 8,
    PAL_DISCOVERY_MAX = 32,
    PAL_ADDR_MAX = 96,

    OP_HELLO = 1,
    OP_WELCOME = 2,
    OP_REJECT = 3,
    OP_PING = 4,
    OP_ROSTER = 5,
    OP_COLOR_ROSTER = 6,
    OP_COLOR_WANT = 7,
    OP_PLAYER_NAME = 8,
    OP_SEAT_READY = 9,
    OP_HOST_CLOSED = 10,

    REJECT_VERSION = 1,
    REJECT_FULL = 2,
    REJECT_PASSWORD = 3,

    HEARTBEAT_MS = 1000,
    PEER_TIMEOUT_MS = 5000,
    HELLO_TIMEOUT_MS = 3000,
    CONNECT_TIMEOUT_MS = 3000,
    COLOR_OFFER_GRACE_MS = 350,
    COLOR_REPLY_TIMEOUT_MS = 1000,
    MAX_FRAME_BODY = 400 * 1024,
};

typedef enum {
    ROUTE_DIRECT = 0,     /* guest receives exact filename (host-only channels) */
    ROUTE_SEAT_REPORT,    /* host receives <filename>.<seat> */
    ROUTE_PEER_DOT,       /* receiver writes <peer_prefix>.<seat> */
    ROUTE_PEER_SEAT,      /* receiver writes <peer_prefix><seat> (xbox.bubbles.seat<N>) */
} RouteKind;

typedef struct {
    uint8_t opcode;
    uint8_t owner;            /* 1 = host, 2 = guest */
    bool peer_snapshot;       /* host forwards guest's snapshot to other guests */
    RouteKind route;
    const char *filename;     /* local outgoing filename in session dir */
    const char *peer_prefix;  /* for ROUTE_PEER_DOT / ROUTE_PEER_SEAT */
    uint32_t limit;
    int32_t timestamp_offset; /* >=0: overwrite 8-byte FILETIME on receive */
} PalChannel;

static const PalChannel CHANNELS[] = {
    /* Host-owned channels (order matches session_wire.py: campaign before location!) */
    {60, 1, false, ROUTE_DIRECT,    "xbox.campaign",        NULL,                 49152,  -1},
    {16, 1, false, ROUTE_DIRECT,    "p1.location",          NULL,                 40,     -1},
    {17, 1, false, ROUTE_DIRECT,    "hub.pose",             NULL,                 208,    -1},
    {20, 1, false, ROUTE_DIRECT,    "clock.host",           NULL,                 360460, -1},
    {30, 1, false, ROUTE_PEER_DOT,  "p1.xboxpose",          "xbox.pose",          420,    232},
    {32, 1, false, ROUTE_DIRECT,    "xbox.box.host",        NULL,                 16396,  -1},
    {34, 1, false, ROUTE_DIRECT,    "xbox.checkpoint.host", NULL,                 16,     -1},
    {36, 1, false, ROUTE_DIRECT,    "xbox.finish.host",     NULL,                 13,     -1},
    {38, 1, false, ROUTE_PEER_DOT,  "xbox.enemy.pose",      "xbox.enemy.pose",    13300,  -1},
    {39, 1, false, ROUTE_DIRECT,    "xbox.team.host",       NULL,                 216,    -1},
    {42, 1, false, ROUTE_PEER_DOT,  "xbox.enemy.lifecycle", "xbox.enemy.lifecycle", 2068, -1},
    {44, 1, false, ROUTE_DIRECT,    "xbox.enemy.capture",   NULL,                 4116,   -1},
    {46, 1, false, ROUTE_PEER_SEAT, "xbox.bubbles",         "xbox.bubbles.seat",  520,    -1},
    {48, 1, false, ROUTE_DIRECT,    "xbox.goo",             NULL,                 33236,  -1},
    {50, 1, false, ROUTE_DIRECT,    "xbox.platform",        NULL,                 16,     -1},
    {51, 1, false, ROUTE_DIRECT,    "xbox.switch.host",     NULL,                 32780,  -1},
    {53, 1, false, ROUTE_DIRECT,    "xbox.crumble.host",    NULL,                 1036,   -1},
    {55, 1, false, ROUTE_DIRECT,    "xbox.platform.sim",    NULL,                 16,     -1},
    {56, 1, false, ROUTE_DIRECT,    "xbox.key.host",        NULL,                 124,    -1},
    {58, 1, false, ROUTE_DIRECT,    "xbox.bonus.host",      NULL,                 20,     -1},
    {61, 1, false, ROUTE_DIRECT,    "xbox.pause",           NULL,                 14,     -1},
    {62, 1, false, ROUTE_DIRECT,    "xbox.bonus.start",     NULL,                 12,     -1},
    {63, 1, false, ROUTE_DIRECT,    "xbox.bonus.clock",     NULL,                 16,     -1},
    {65, 1, false, ROUTE_PEER_DOT,  "xbox.platform.pose",   "xbox.platform.pose", 2420,   -1},
    {67, 1, false, ROUTE_DIRECT,    "xbox.boss",            NULL,                 16,     -1},
    {68, 1, false, ROUTE_DIRECT,    "xbox.boss.motion",     NULL,                 120,    -1},
    {70, 1, false, ROUTE_DIRECT,    "xbox.boss.crate",      NULL,                 28,     -1},
    {72, 1, false, ROUTE_DIRECT,    "xbox.dialogue",        NULL,                 532,    -1},
    {73, 1, false, ROUTE_DIRECT,    "xbox.boss.reward",     NULL,                 60,     -1},
    {74, 1, false, ROUTE_DIRECT,    "xbox.start",           NULL,                 24,     -1},

    /* Guest-owned channels */
    {21, 2, false, ROUTE_SEAT_REPORT, "clock.guest",            NULL,                 360460, -1},
    {31, 2, true,  ROUTE_PEER_DOT,    "p2.xboxpose",            "xbox.pose",          420,    232},
    {33, 2, false, ROUTE_SEAT_REPORT, "xbox.box.guest",         NULL,                 16396,  -1},
    {35, 2, false, ROUTE_SEAT_REPORT, "xbox.checkpoint.guest",  NULL,                 16,     -1},
    {37, 2, false, ROUTE_SEAT_REPORT, "xbox.finish.guest",      NULL,                 13,     -1},
    {40, 2, false, ROUTE_SEAT_REPORT, "xbox.team.guest",        NULL,                 36,     -1},
    {41, 2, true,  ROUTE_PEER_DOT,    "xbox.enemy.pose.guest",  "xbox.enemy.pose",    13300,  -1},
    {43, 2, true,  ROUTE_PEER_DOT,    "xbox.enemy.lifecycle.guest", "xbox.enemy.lifecycle", 2068, -1},
    {45, 2, false, ROUTE_SEAT_REPORT, "xbox.enemy.capture.guest", NULL,               4116,   -1},
    {47, 2, true,  ROUTE_PEER_SEAT,   "xbox.bubbles.guest",     "xbox.bubbles.seat",  520,    -1},
    {49, 2, false, ROUTE_SEAT_REPORT, "xbox.goo.guest",         NULL,                 10260,  -1},
    {52, 2, false, ROUTE_SEAT_REPORT, "xbox.switch.guest",      NULL,                 32780,  -1},
    {54, 2, false, ROUTE_SEAT_REPORT, "xbox.crumble.guest",     NULL,                 1036,   -1},
    {57, 2, false, ROUTE_SEAT_REPORT, "xbox.key.guest",         NULL,                 124,    -1},
    {59, 2, false, ROUTE_SEAT_REPORT, "xbox.bonus.guest",       NULL,                 24,     -1},
    {64, 2, false, ROUTE_SEAT_REPORT, "xbox.bonus.ready",       NULL,                 12,     -1},
    {66, 2, true,  ROUTE_PEER_DOT,    "xbox.platform.pose",     "xbox.platform.pose", 2420,   -1},
    {69, 2, false, ROUTE_SEAT_REPORT, "xbox.boss.hits",         NULL,                 20,     -1},
    {71, 2, false, ROUTE_SEAT_REPORT, "xbox.boss.crate.guest",  NULL,                 28,     -1},
    {74, 2, false, ROUTE_SEAT_REPORT, "xbox.boss.reward.guest", NULL,                 60,     -1},
};

enum { CHANNEL_COUNT = (int)(sizeof CHANNELS / sizeof CHANNELS[0]) };

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
    uint64_t version;
} ChannelSlot;

typedef struct {
    bool used;
    bool handshake_done;
    bool via_coopnet;
    uint16_t cn_peer_id;
    PalCoopnetStream cn_stream;
    PalSocket sock;
    uint8_t seat;           /* 2..8 once assigned */
    uint64_t generation;
    uint64_t last_heard_ms;
    uint64_t last_sent_ms;
    uint64_t connected_ms;
    bool pending_first_frame;
    bool holding_profile;

    /* Receive buffer */
    uint8_t *rx;
    size_t rx_len;
    size_t rx_cap;

    /* Per-peer send tracking */
    uint64_t sent_roster[PAL_CAPACITY];
    uint8_t sent_colors[PAL_CAPACITY];
    bool sent_colors_valid;
    char sent_names[PAL_CAPACITY][PAL_NAME_LIMIT + 1];
    bool sent_names_valid;
    uint64_t sent_chan_ver[PAL_CAPACITY][CHANNEL_COUNT];
    uint64_t sent_chan_gen[PAL_CAPACITY][CHANNEL_COUNT];
} PeerConn;

typedef struct {
    bool is_coopnet;
    bool has_password;
    char room_code[COOPNET_ROOM_CODE_LEN + 1];
    char name[PAL_LOBBY_NAME_LIMIT + 1];
    char address[PAL_ADDR_MAX];
    char description[64];
    uint16_t port;
    uint8_t players;
    uint8_t capacity;
} DiscoveredServer;

typedef struct {
    bool pinned;
    char label[PAL_ADDR_MAX];
} HistoryEntry;

static struct {
    bool initialized;
    bool lobby_enabled;
    bool running;
    bool stop_requested;
    bool attached;
    bool session_ended;
    int role;               /* 0=idle, 1=host, 2=guest */
    int seat;               /* 1..8 */
    uint16_t listen_port;
    uint16_t discovery_port;
    char lobby_name[PAL_LOBBY_NAME_LIMIT + 1];
    char status_detail[128];

    /* Sockets & thread */
    PalSocket server_sock;
    PalSocket udp_sock;
    PalSocket guest_sock;
    PalSocket wake_rx;
    PalSocket wake_tx;
#ifdef _WIN32
    HANDLE thread;
    CRITICAL_SECTION lock;
    bool lock_ready;
#else
    pthread_t thread;
    pthread_mutex_t lock;
#endif
    bool thread_running;

    /* Host state */
    PeerConn peers[PAL_CAPACITY]; /* up to 8 concurrent connections */
    uint64_t join_serial;
    uint64_t seat_gen[PAL_CAPACITY];     /* index = seat - 1 */
    bool seat_pending[PAL_CAPACITY];     /* true while holding for profile */
    char seat_names[PAL_CAPACITY][PAL_NAME_LIMIT + 1];
    uint8_t color_world[16];
    uint64_t color_lease_gen[PAL_CAPACITY];
    uint8_t color_lease_id[PAL_CAPACITY]; /* 1..9 or 0 */

    /* Guest state */
    uint8_t guest_rx_buf_dummy;
    uint8_t *guest_rx;
    size_t guest_rx_len;
    size_t guest_rx_cap;
    uint64_t guest_last_heard_ms;
    uint64_t guest_last_sent_ms;
    bool guest_holding_profile;
    bool guest_send_ready;
    uint8_t guest_color_want;     /* 0 = none */
    bool guest_color_result_valid;
    uint8_t guest_color_req;
    uint8_t guest_color_got;
    bool guest_name_dirty;
    bool guest_colors_received;
    uint8_t guest_colors[PAL_CAPACITY];
    uint64_t guest_sent_ver[CHANNEL_COUNT];
    char join_host[PAL_ADDR_MAX];
    uint16_t join_port;
    bool record_join_history;

    /* Latest channel snapshots per seat (0..7) x channel index */
    ChannelSlot slots[PAL_CAPACITY][CHANNEL_COUNT];
    /* Store mirror tracking for local outgoing channels */
    uint64_t local_written_ver[CHANNEL_COUNT];
    /* Store mirror tracking for guest/host roster markers */
    uint64_t published_seat_gen[PAL_CAPACITY];
    char published_seat_name[PAL_CAPACITY][PAL_NAME_LIMIT + 1];
    uint8_t published_colors[PAL_CAPACITY];

    /* Lobby UI state */
    char nickname[PAL_NAME_LIMIT + 1];
    uint8_t menu_color;
    uint8_t preferred_color;
    bool profile_required;
    bool profile_confirmed;
    bool profile_waiting_reply;
    uint8_t profile_pending_color;
    uint64_t profile_reply_deadline_ms;
    uint64_t session_started_ms;
    char world_hex[33];
    bool world_matched;
    char last_profile_line[64];

    DiscoveredServer servers[PAL_DISCOVERY_MAX];
    int server_count;
    bool browser_busy;
    char browser_status[64];
    int last_join_error;

    HistoryEntry history[PAL_HISTORY_MAX];
    int history_count;

    char config_dir[PATH_MAX];
    bool dirty_flag;

    /* Host-disconnect notification state (sticky across stop_session) */
    bool guest_received_host_closed;
    bool guest_kicked;
    bool host_disconnect_pending;

    /* coop-forwarder (hybrid UDP P2P / relay) state */
    bool online_config_loaded;
    bool online_coop_accepted;   /* Persistent opt-in (Default false!) */
    bool public_lobby;           /* Persistent host visibility (Default true) */
    bool censor_code;            /* Persistent streamer privacy toggle (Default false) */
    bool host_online_enabled;    /* Per-host choice: true = publish room to forwarder */
    uint8_t max_players;         /* Persistent 2..8 player cap */
    char configured_lobby_name[49];
    char lobby_password[33];     /* Session-only, never persisted to disk */
    bool room_settings_dirty;
    coopnet_client_t *cn_client;
    bool guest_via_coopnet;
    PalCoopnetStream guest_cn_stream;
    char room_code[COOPNET_ROOM_CODE_LEN + 1];
    bool room_code_dirty;
    char room_base_desc[COOPNET_MAX_DESC_LEN + 1];
    char pending_room_desc[COOPNET_MAX_DESC_LEN + 1];
    char last_room_desc[COOPNET_MAX_DESC_LEN + 1];
    bool room_desc_dirty;
    bool room_name_dirty;
    bool cn_endpoint_checked;
    char cn_host[256];
    uint16_t cn_port;
    uint64_t cn_next_resolve_ms;
    char host_disconnect_reason[96];
} net;

/* ---- Locking & Platform Helpers --------------------------------------------------------- */

static void net_lock_init(void)
{
    static bool sock_init;
    if (!sock_init) {
        net.server_sock = net.udp_sock = net.guest_sock = net.wake_rx = net.wake_tx = PAL_INVALID_SOCK;
        for (int i = 0; i < PAL_CAPACITY; ++i) net.peers[i].sock = PAL_INVALID_SOCK;
#ifndef _WIN32
        pthread_mutex_init(&net.lock, NULL);
#endif
        sock_init = true;
    }
#ifdef _WIN32
    if (!net.lock_ready) {
        InitializeCriticalSection(&net.lock);
        net.lock_ready = true;
    }
#endif
}

static void net_lock(void)
{
#ifdef _WIN32
    EnterCriticalSection(&net.lock);
#else
    pthread_mutex_lock(&net.lock);
#endif
}

static void net_unlock(void)
{
#ifdef _WIN32
    LeaveCriticalSection(&net.lock);
#else
    pthread_mutex_unlock(&net.lock);
#endif
}

static void net_winsock_init(void)
{
#ifdef _WIN32
    static bool wsa_done;
    if (!wsa_done) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) wsa_done = true;
    }
#endif
}

static void sock_set_nonblock(PalSocket s, bool nb)
{
#ifdef _WIN32
    u_long mode = nb ? 1 : 0;
    ioctlsocket(s, FIONBIO, &mode);
#else
    int flags = fcntl(s, F_GETFL, 0);
    if (flags >= 0) fcntl(s, F_SETFL, nb ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK));
#endif
}

static void sock_set_nodelay(PalSocket s)
{
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
#ifdef SO_NOSIGPIPE
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, (const char *)&one, sizeof one);
#endif
}

static bool wake_pair_create(void)
{
    if (net.wake_rx != PAL_INVALID_SOCK && net.wake_tx != PAL_INVALID_SOCK) return true;
    PalSocket ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls == PAL_INVALID_SOCK) return false;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(ls, (struct sockaddr *)&addr, sizeof addr) != 0 || listen(ls, 1) != 0) {
        pal_close_sock(ls);
        return false;
    }
    socklen_t alen = sizeof addr;
    if (getsockname(ls, (struct sockaddr *)&addr, &alen) != 0) {
        pal_close_sock(ls);
        return false;
    }
    PalSocket tx = socket(AF_INET, SOCK_STREAM, 0);
    if (tx == PAL_INVALID_SOCK) {
        pal_close_sock(ls);
        return false;
    }
    if (connect(tx, (struct sockaddr *)&addr, sizeof addr) != 0) {
        pal_close_sock(tx);
        pal_close_sock(ls);
        return false;
    }
    PalSocket rx = accept(ls, NULL, NULL);
    pal_close_sock(ls);
    if (rx == PAL_INVALID_SOCK) {
        pal_close_sock(tx);
        return false;
    }
    sock_set_nonblock(rx, true);
    sock_set_nonblock(tx, true);
    sock_set_nodelay(tx);
    net.wake_rx = rx;
    net.wake_tx = tx;
    return true;
}

static void wake_signal(void)
{
    if (net.wake_tx != PAL_INVALID_SOCK) {
        char b = 1;
#ifdef MSG_NOSIGNAL
        (void)send(net.wake_tx, &b, 1, MSG_NOSIGNAL);
#else
        (void)send(net.wake_tx, &b, 1, 0);
#endif
    }
}

static void wake_drain(void)
{
    if (net.wake_rx != PAL_INVALID_SOCK) {
        char buf[64];
        while (recv(net.wake_rx, buf, sizeof buf, 0) > 0) {}
    }
}

/* ---- Big-Endian / Little-Endian Helpers ------------------------------------------------- */

static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void put_be64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (56 - i * 8));
}

static uint16_t get_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint64_t get_be64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
    return v;
}

static void put_le64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (i * 8));
}

static void random_bytes(uint8_t *out, size_t n)
{
    uint64_t seed = pal_monotonic_ns() ^ pal_filetime_now() ^ ((uint64_t)pal_pid() << 32);
    for (size_t i = 0; i < n; ++i) {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        out[i] = (uint8_t)(seed & 0xFF);
    }
}

static void uuid_to_hex(const uint8_t uuid[16], char out[33])
{
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 16; ++i) {
        out[i * 2] = hex[uuid[i] >> 4];
        out[i * 2 + 1] = hex[uuid[i] & 0xF];
    }
    out[32] = '\0';
}

static bool hex_to_uuid(const char *s, uint8_t out[16])
{
    if (!s || strlen(s) < 32) return false;
    for (int i = 0; i < 16; ++i) {
        int hi = isdigit((unsigned char)s[i * 2]) ? s[i * 2] - '0' :
                 (tolower((unsigned char)s[i * 2]) >= 'a' && tolower((unsigned char)s[i * 2]) <= 'f') ?
                 tolower((unsigned char)s[i * 2]) - 'a' + 10 : -1;
        int lo = isdigit((unsigned char)s[i * 2 + 1]) ? s[i * 2 + 1] - '0' :
                 (tolower((unsigned char)s[i * 2 + 1]) >= 'a' && tolower((unsigned char)s[i * 2 + 1]) <= 'f') ?
                 tolower((unsigned char)s[i * 2 + 1]) - 'a' + 10 : -1;
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

static void normalize_name(const char *in, char out[PAL_NAME_LIMIT + 1])
{
    size_t n = 0;
    if (in) {
        while (*in == ' ') in++;
        for (; *in && n < PAL_NAME_LIMIT; ++in) {
            unsigned char c = (unsigned char)*in;
            if (c >= 32 && c <= 126) out[n++] = (char)c;
        }
    }
    while (n > 0 && out[n - 1] == ' ') n--;
    out[n] = '\0';
}

/* ---- Channel & Storage Helpers ---------------------------------------------------------- */

static int find_channel_by_opcode(uint8_t opcode)
{
    for (int i = 0; i < CHANNEL_COUNT; ++i)
        if (CHANNELS[i].opcode == opcode) return i;
    return -1;
}

static int find_channel_by_local_name(const char *filename, uint8_t owner)
{
    for (int i = 0; i < CHANNEL_COUNT; ++i)
        if (CHANNELS[i].owner == owner && strcmp(CHANNELS[i].filename, filename) == 0)
            return i;
    return -1;
}

static void channel_slot_set(ChannelSlot *slot, const uint8_t *data, size_t len)
{
    if (!data || len == 0) {
        if (slot->len != 0) {
            slot->len = 0;
            slot->version++;
        }
        return;
    }
    if (slot->len == len && slot->data && memcmp(slot->data, data, len) == 0) return;
    if (len > slot->cap) {
        size_t cap = slot->cap ? slot->cap : 256;
        while (cap < len) cap *= 2;
        uint8_t *grown = (uint8_t *)realloc(slot->data, cap);
        if (!grown) return;
        slot->data = grown;
        slot->cap = cap;
    }
    memcpy(slot->data, data, len);
    slot->len = len;
    slot->version++;
}

static void channel_slot_clear(ChannelSlot *slot)
{
    slot->len = 0;
    slot->version++;
}

static bool received_store_path(const PalChannel *ch, int local_role, uint8_t sender_seat,
                                char out[256])
{
    if (ch->route == ROUTE_PEER_DOT) {
        snprintf(out, 256, "%s/%s.%u", SESSION_DIR, ch->peer_prefix, sender_seat);
        return true;
    }
    if (ch->route == ROUTE_PEER_SEAT) {
        snprintf(out, 256, "%s/%s%u", SESSION_DIR, ch->peer_prefix, sender_seat);
        return true;
    }
    if (local_role == 1 && ch->route == ROUTE_SEAT_REPORT) {
        snprintf(out, 256, "%s/%s.%u", SESSION_DIR, ch->filename, sender_seat);
        return true;
    }
    if (local_role == 2 && sender_seat == 1 && ch->route == ROUTE_DIRECT) {
        snprintf(out, 256, "%s/%s", SESSION_DIR, ch->filename);
        return true;
    }
    return false;
}

static void mirror_received_to_store(const PalChannel *ch, int local_role, uint8_t sender_seat,
                                     const uint8_t *data, size_t len)
{
    char path[256];
    if (!received_store_path(ch, local_role, sender_seat, path)) return;
    if (!data || len == 0) {
        pal_store_delete_no_notify(path);
        return;
    }
    if (ch->timestamp_offset >= 0 && (size_t)ch->timestamp_offset + 8 <= len) {
        uint8_t patched[512];
        if (len <= sizeof patched) {
            memcpy(patched, data, len);
            put_le64(patched + ch->timestamp_offset, pal_filetime_now());
            pal_store_put_no_notify(path, patched, len);
            return;
        }
    }
    pal_store_put_no_notify(path, data, len);
}

static void clear_seat_store_files(int local_role, uint8_t seat)
{
    char path[256];
    snprintf(path, sizeof path, "%s/xbox.seat.%u", SESSION_DIR, seat);
    pal_store_delete_no_notify(path);
    for (int i = 0; i < CHANNEL_COUNT; ++i) {
        const PalChannel *ch = &CHANNELS[i];
        if ((seat == 1 && ch->owner != 1) || (seat != 1 && ch->owner != 2)) continue;
        if (received_store_path(ch, local_role, seat, path))
            pal_store_delete_no_notify(path);
    }
}

/* ---- User Config Persistence (ONLY written when user edits profile/history/color) ------- */

static void ensure_dir_exists(const char *dir)
{
    if (!dir || !*dir) return;
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof tmp, "%s", dir);
    for (char *p = tmp + 1; *p; ++p) {
        if (*p == '/' || *p == '\\') {
            char saved = *p;
            *p = '\0';
#ifdef _WIN32
            (void)_mkdir(tmp);
#else
            (void)mkdir(tmp, 0700);
#endif
            *p = saved;
        }
    }
#ifdef _WIN32
    (void)_mkdir(tmp);
#else
    (void)mkdir(tmp, 0700);
#endif
}

static void init_config_dir(void)
{
    if (net.config_dir[0]) return;
    const char *user_dir = getenv("RECOMP_USER_DIR");
    if (user_dir && *user_dir) {
        snprintf(net.config_dir, sizeof net.config_dir, "%s/coop", user_dir);
    } else {
#ifdef _WIN32
        const char *base = getenv("LOCALAPPDATA");
        if (!base || !*base) base = getenv("APPDATA");
        snprintf(net.config_dir, sizeof net.config_dir, "%s/cith/coop", base ? base : ".");
#elif defined(__APPLE__)
        const char *home = getenv("HOME");
        snprintf(net.config_dir, sizeof net.config_dir, "%s/Library/Application Support/cith/coop",
                 home ? home : ".");
#else
        const char *xdg = getenv("XDG_DATA_HOME");
        const char *home = getenv("HOME");
        if (xdg && *xdg) snprintf(net.config_dir, sizeof net.config_dir, "%s/cith/coop", xdg);
        else snprintf(net.config_dir, sizeof net.config_dir, "%s/.local/share/cith/coop",
                      home ? home : ".");
#endif
    }
    ensure_dir_exists(net.config_dir);
    if (!net.online_config_loaded) {
        net.online_config_loaded = true;
        net.online_coop_accepted = false;
        net.public_lobby = true;
        net.censor_code = false;
        net.host_online_enabled = true;
        net.max_players = PAL_CAPACITY;
        net.configured_lobby_name[0] = '\0';
        net.lobby_password[0] = '\0';
        char path[PATH_MAX + 80];
        snprintf(path, sizeof path, "%s/online_coop.txt", net.config_dir);
        FILE *f = fopen(path, "rb");
        if (f) {
            char line[128];
            while (fgets(line, sizeof line, f)) {
                int v = 0;
                if (sscanf(line, "onlineCoopAccepted=%d", &v) == 1)
                    net.online_coop_accepted = (v != 0);
                else if (sscanf(line, "publicLobby=%d", &v) == 1)
                    net.public_lobby = (v != 0);
                else if (sscanf(line, "censorRoomCode=%d", &v) == 1)
                    net.censor_code = (v != 0);
                else if (sscanf(line, "maxPlayers=%d", &v) == 1) {
                    if (v < 2) v = 2;
                    if (v > PAL_CAPACITY) v = PAL_CAPACITY;
                    net.max_players = (uint8_t)v;
                } else if (strncmp(line, "lobbyName=", 10) == 0) {
                    char *val = line + 10;
                    char *nl = strpbrk(val, "\r\n");
                    if (nl) *nl = '\0';
                    snprintf(net.configured_lobby_name, sizeof net.configured_lobby_name, "%s", val);
                }
            }
            fclose(f);
        }
    }
}

static void disk_write_text(const char *rel, const char *text);

static void net_sleep_ms(unsigned ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)((ms % 1000u) * 1000000u);
    nanosleep(&ts, NULL);
#endif
}

static void save_online_config(void)
{
    init_config_dir();
    uint8_t mp = net.max_players;
    if (mp < 2) mp = 2;
    if (mp > PAL_CAPACITY) mp = PAL_CAPACITY;
    char buf[256];
    snprintf(buf, sizeof buf,
             "onlineCoopAccepted=%d\npublicLobby=%d\ncensorRoomCode=%d\nmaxPlayers=%u\nlobbyName=%s\n",
             net.online_coop_accepted ? 1 : 0,
             net.public_lobby ? 1 : 0,
             net.censor_code ? 1 : 0,
             (unsigned)mp,
             net.configured_lobby_name);
    disk_write_text("online_coop.txt", buf);
}

static bool disk_read_text(const char *rel, char *buf, size_t cap)
{
    char path[PATH_MAX + 80];
    snprintf(path, sizeof path, "%s/%s", net.config_dir, rel);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = '\0';
    return true;
}

static void disk_write_text(const char *rel, const char *text)
{
    ensure_dir_exists(net.config_dir);
    char path[PATH_MAX + 80], tmp[PATH_MAX + 96];
    snprintf(path, sizeof path, "%s/%s", net.config_dir, rel);
    snprintf(tmp, sizeof tmp, "%s/%s.tmp", net.config_dir, rel);
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    size_t len = strlen(text);
    bool ok = len == 0 || fwrite(text, 1, len, f) == len;
    if (fclose(f) == 0 && ok) (void)pal_replace_file(tmp, path);
    else (void)pal_unlink_file(tmp);
}

static void load_or_create_world_id(uint8_t out[16])
{
    char buf[64] = {0};
    if (disk_read_text("coop-world-id", buf, sizeof buf)) {
        char *nl = strpbrk(buf, "\r\n");
        if (nl) *nl = '\0';
        if (hex_to_uuid(buf, out)) return;
    }
    random_bytes(out, 16);
    out[6] = (uint8_t)((out[6] & 0x0F) | 0x40);
    out[8] = (uint8_t)((out[8] & 0x3F) | 0x80);
    char hex[36];
    uuid_to_hex(out, hex);
    strcat(hex, "\n");
    disk_write_text("coop-world-id", hex);
}

static uint8_t load_color_pref(const char *key)
{
    char rel[64], buf[32] = {0};
    snprintf(rel, sizeof rel, "color-%s", key);
    if (!disk_read_text(rel, buf, sizeof buf)) return 0;
    unsigned v = (unsigned)strtoul(buf, NULL, 10);
    return (v >= 1 && v <= PAL_COLOR_COUNT) ? (uint8_t)v : 0;
}

static void save_color_pref(const char *key, uint8_t color)
{
    if (color < 1 || color > PAL_COLOR_COUNT) return;
    char rel[64], buf[16];
    snprintf(rel, sizeof rel, "color-%s", key);
    snprintf(buf, sizeof buf, "%u\n", color);
    disk_write_text(rel, buf);
}

/* ---- Lobby View / History / Profile Writers (all in RAM mem://lobby/!) ------------------ */

static void lobby_write_view(const char *status_line, bool include_servers)
{
    char buf[512];
    int n = snprintf(buf, sizeof buf, "%s\n", status_line ? status_line : "Co-op");
    if (include_servers && n > 0) {
        /* Keep legacy view file capped at 3 rows for pal-lobby.c / test_pal_net.py. */
        for (int i = 0; i < net.server_count && i < 3; ++i) {
            int added = snprintf(buf + n, sizeof buf - (size_t)n, "%s\n", net.servers[i].name);
            if (added > 0 && n + added < (int)sizeof buf) n += added;
        }
    }
    pal_store_put_no_notify(LOBBY_DIR "/view", buf, (size_t)n);
}

static void lobby_write_nickname(void)
{
    char buf[PAL_NAME_LIMIT + 4];
    int n = snprintf(buf, sizeof buf, "%s\n", net.nickname);
    pal_store_put_no_notify(LOBBY_DIR "/nickname", buf, (size_t)n);
}

static void lobby_write_join_address(const char *addr)
{
    char buf[PAL_ADDR_MAX + 4];
    int n = snprintf(buf, sizeof buf, "%s\n", addr ? addr : "");
    pal_store_put_no_notify(LOBBY_DIR "/join-address", buf, (size_t)n);
}

static void lobby_write_history(bool persist)
{
    char buf[PAL_HISTORY_MAX * (PAL_ADDR_MAX + 4) + 1];
    int n = 0;
    /* Pinned entries first, matching pal-lobby.py RecentConnections.ordered(). */
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < net.history_count; ++i) {
            if ((pass == 0) != net.history[i].pinned) continue;
            int added = snprintf(buf + n, sizeof buf - (size_t)n, "%d\t%s\n",
                                 net.history[i].pinned ? 1 : 0, net.history[i].label);
            if (added > 0 && n + added < (int)sizeof buf) n += added;
        }
    }
    buf[n] = '\0';
    pal_store_put_no_notify(LOBBY_DIR "/join-history", buf, (size_t)n);
    if (persist) disk_write_text("join-history", buf);
}

static void lobby_load_history(void)
{
    char buf[PAL_HISTORY_MAX * (PAL_ADDR_MAX + 8) + 1] = {0};
    net.history_count = 0;
    if (disk_read_text("join-history", buf, sizeof buf)) {
        char *p = buf;
        while (*p && net.history_count < PAL_HISTORY_MAX) {
            char *nl = strchr(p, '\n');
            if (nl) *nl = '\0';
            char *cr = strchr(p, '\r');
            if (cr) *cr = '\0';
            if ((p[0] == '0' || p[0] == '1') && p[1] == '\t' && p[2]) {
                net.history[net.history_count].pinned = (p[0] == '1');
                snprintf(net.history[net.history_count].label, PAL_ADDR_MAX, "%s", p + 2);
                net.history_count++;
            }
            if (!nl) break;
            p = nl + 1;
        }
    }
    lobby_write_history(false);
}

static void history_record(const char *host, uint16_t port)
{
    char label[PAL_ADDR_MAX];
    if (port == PAL_NET_DEFAULT_PORT) snprintf(label, sizeof label, "%s", host);
    else snprintf(label, sizeof label, "%s:%u", host, port);
    bool pinned = false;
    for (int i = 0; i < net.history_count; ++i) {
        if (strcmp(net.history[i].label, label) == 0) {
            pinned = net.history[i].pinned;
            memmove(&net.history[i], &net.history[i + 1],
                    (size_t)(net.history_count - 1 - i) * sizeof net.history[0]);
            net.history_count--;
            break;
        }
    }
    if (net.history_count >= PAL_HISTORY_MAX) {
        int drop = net.history_count - 1;
        for (int i = net.history_count - 1; i >= 0; --i) {
            if (!net.history[i].pinned) { drop = i; break; }
        }
        memmove(&net.history[drop], &net.history[drop + 1],
                (size_t)(net.history_count - 1 - drop) * sizeof net.history[0]);
        net.history_count--;
    }
    memmove(&net.history[1], &net.history[0], (size_t)net.history_count * sizeof net.history[0]);
    net.history[0].pinned = pinned;
    snprintf(net.history[0].label, PAL_ADDR_MAX, "%s", label);
    net.history_count++;
    lobby_write_history(true);
}

static void lobby_write_profile(bool picker, unsigned mask, unsigned active, unsigned preferred)
{
    char buf[64];
    snprintf(buf, sizeof buf, "%u %u %u %u\n", picker ? 1u : 0u, mask, active, preferred);
    if (strcmp(buf, net.last_profile_line) != 0) {
        snprintf(net.last_profile_line, sizeof net.last_profile_line, "%s", buf);
        pal_store_put_no_notify(LOBBY_DIR "/profile-colors", buf, strlen(buf));
    }
}

static void lobby_write_idle_profile(void)
{
    unsigned pref = net.menu_color ? net.menu_color : 1u;
    lobby_write_profile(false, (1u << PAL_COLOR_COUNT) - 1u, 0, pref);
}

static bool parse_address_port(const char *input, char host_out[PAL_ADDR_MAX], uint16_t *port_out)
{
    if (!input) return false;
    while (*input == ' ') input++;
    size_t len = strlen(input);
    while (len > 0 && (input[len - 1] == ' ' || input[len - 1] == '\r' || input[len - 1] == '\n')) len--;
    if (len == 0 || len >= PAL_ADDR_MAX) return false;
    char tmp[PAL_ADDR_MAX];
    memcpy(tmp, input, len);
    tmp[len] = '\0';
    char *colon = strrchr(tmp, ':');
    uint16_t port = PAL_NET_DEFAULT_PORT;
    if (colon) {
        *colon = '\0';
        char *end = NULL;
        unsigned long p = strtoul(colon + 1, &end, 10);
        if (!colon[1] || !end || *end || p < 1 || p > 65535) return false;
        port = (uint16_t)p;
    }
    if (!tmp[0]) return false;
    for (const char *c = tmp; *c; ++c) {
        unsigned char uc = (unsigned char)*c;
        if (!(isalnum(uc) || uc == '.' || uc == '-')) return false;
    }
    snprintf(host_out, PAL_ADDR_MAX, "%s", tmp);
    *port_out = port;
    return true;
}

/* ---- Color Roster Logic (Host) ---------------------------------------------------------- */

static void host_colors_sync(void)
{
    /* Release departed seats */
    for (int i = 0; i < PAL_CAPACITY; ++i) {
        if (net.color_lease_gen[i] != net.seat_gen[i] || net.seat_gen[i] == 0) {
            net.color_lease_gen[i] = 0;
            net.color_lease_id[i] = 0;
        }
    }
    /* Assign next free color for new occupants */
    for (int i = 0; i < PAL_CAPACITY; ++i) {
        if (net.seat_gen[i] && net.color_lease_id[i] == 0) {
            uint8_t chosen = 1;
            for (uint8_t c = 1; c <= PAL_COLOR_COUNT; ++c) {
                bool used = false;
                for (int j = 0; j < PAL_CAPACITY; ++j)
                    if (net.color_lease_id[j] == c) { used = true; break; }
                if (!used) { chosen = c; break; }
            }
            net.color_lease_gen[i] = net.seat_gen[i];
            net.color_lease_id[i] = chosen;
        }
    }
}

static unsigned colors_available_mask(const uint8_t colors[PAL_CAPACITY], int my_seat)
{
    unsigned mask = 0;
    for (uint8_t c = 1; c <= PAL_COLOR_COUNT; ++c) {
        bool taken_by_other = false;
        for (int i = 0; i < PAL_CAPACITY; ++i) {
            if (i + 1 != my_seat && colors[i] == c) { taken_by_other = true; break; }
        }
        if (!taken_by_other) mask |= (1u << (c - 1));
    }
    return mask;
}

static uint8_t host_colors_select(int seat, uint64_t gen, uint8_t preferred)
{
    if (seat < 1 || seat > PAL_CAPACITY) return 0;
    int idx = seat - 1;
    if (net.color_lease_gen[idx] != gen || gen == 0) return 0;
    if (preferred >= 1 && preferred <= PAL_COLOR_COUNT) {
        unsigned mask = colors_available_mask(net.color_lease_id, seat);
        if (mask & (1u << (preferred - 1))) {
            net.color_lease_id[idx] = preferred;
            return preferred;
        }
    }
    return net.color_lease_id[idx];
}

/* ---- coop-forwarder Helpers ------------------------------------------------------------- */

static void cn_sanitize_room_text(const char *src, char *out, size_t max_len, const char *fallback)
{
    size_t n = 0;
    if (src) {
        for (const unsigned char *p = (const unsigned char *)src; *p && n < max_len; ++p) {
            unsigned char c = *p;
            bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                      c == ' ' || c == '_' || c == '-' || c == '#' || c == '?' || c == '=';
            if (ok) out[n++] = (char)c;
        }
    }
    while (n > 0 && out[n - 1] == ' ') --n;
    out[n] = '\0';
    if (n == 0 && fallback) {
        snprintf(out, max_len + 1, "%s", fallback);
    }
}

static bool cn_is_room_code(const char *s)
{
    if (!s) return false;
    while (*s == ' ' || *s == '\t') ++s;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n'))
        --len;
    if (len != COOPNET_ROOM_CODE_LEN) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')))
            return false;
    }
    return true;
}

static bool cn_resolve_endpoint_cached(char out_host[256], uint16_t *out_port)
{
    /* Hard privacy gate: NEVER contact forwarder/discovery/DHT without explicit opt-in. */
    if (!net.online_coop_accepted)
        return false;

    uint64_t now = pal_monotonic_ms();
    if (net.cn_endpoint_checked && net.cn_host[0] != '\0') {
        snprintf(out_host, 256, "%s", net.cn_host);
        *out_port = net.cn_port;
        return true;
    }
    if (net.cn_endpoint_checked && now < net.cn_next_resolve_ms)
        return false;

    char host[256] = COOPNET_MOD_FALLBACK_HOST;
    uint16_t port = COOPNET_MOD_FALLBACK_PORT;
    uint8_t dht_pk[32];
    const uint8_t *dht_ptr = coopnet_parse_hex_pubkey(COOPNET_MOD_DHT_PUBKEY_HEX, dht_pk) ? dht_pk : NULL;
    const char *url = COOPNET_MOD_DISCOVERY_URL[0] ? COOPNET_MOD_DISCOVERY_URL : NULL;

    bool resolved = coopnet_resolve_endpoint("coopnet_endpoint.txt", url, dht_ptr, 4500,
                                             host, sizeof host, &port);
    if (!resolved && net.config_dir[0]) {
        char cfg_override[PATH_MAX];
        if (snprintf(cfg_override, sizeof cfg_override, "%s/coopnet_endpoint.txt", net.config_dir) < (int)sizeof cfg_override)
            resolved = coopnet_read_override_file(cfg_override, host, sizeof host, &port);
    }
    net.cn_endpoint_checked = true;
    if (host[0] != '\0' && port > 0) {
        snprintf(net.cn_host, sizeof net.cn_host, "%s", host);
        net.cn_port = port;
        snprintf(out_host, 256, "%s", host);
        *out_port = port;
        (void)resolved;
        return true;
    }
    net.cn_host[0] = '\0';
    net.cn_port = 0;
    net.cn_next_resolve_ms = now + 30000;
    return false;
}

static coopnet_client_t *cn_create_client_for_endpoint(const char *host, uint16_t port)
{
    coopnet_config_t cfg;
    coopnet_config_init(&cfg);
    cfg.server_host = host;
    cfg.server_port = port;
    cfg.game_id = COOPNET_MOD_GAME_ID;
    return coopnet_create(&cfg);
}

typedef struct {
    coopnet_client_t *client;
    uint16_t peer_id;
} CnSendCtx;

static bool cn_send_cb(void *ctx, const void *buf, size_t len)
{
    CnSendCtx *c = (CnSendCtx *)ctx;
    if (!c || !c->client) return false;
    return coopnet_send_packet(c->client, c->peer_id, buf, len);
}

static void cn_format_room_desc_from_location(const uint8_t *data, size_t len, char out[COOPNET_MAX_DESC_LEN + 1])
{
    char rec[64];
    size_t n = len < sizeof rec - 1 ? len : sizeof rec - 1;
    memcpy(rec, data, n);
    rec[n] = '\0';
    unsigned seq = 0, level = 0, room = 0;
    if (sscanf(rec, "CITHXLOC1 %u %u %u", &seq, &level, &room) == 3) {
        if (level == 1) {
            snprintf(out, COOPNET_MAX_DESC_LEN + 1, "House");
        } else if (room > 0) {
            snprintf(out, COOPNET_MAX_DESC_LEN + 1, "In-Game - Level %u Room %u", level, room);
        } else {
            snprintf(out, COOPNET_MAX_DESC_LEN + 1, "In-Game - Level %u", level);
        }
    } else {
        snprintf(out, COOPNET_MAX_DESC_LEN + 1, "In-Game");
    }
}

static void cn_build_room_desc(const char *base_desc, bool has_pw, char out[COOPNET_MAX_DESC_LEN + 1])
{
    char clean[COOPNET_MAX_DESC_LEN + 1];
    cn_sanitize_room_text((base_desc && base_desc[0]) ? base_desc : "House", clean, COOPNET_MAX_DESC_LEN, "House");
    if (has_pw) {
        const size_t suffix_len = 6; /* " #pw=1" */
        size_t max_base = (COOPNET_MAX_DESC_LEN > suffix_len) ? (COOPNET_MAX_DESC_LEN - suffix_len) : 0;
        size_t clen = strlen(clean);
        if (clen > max_base) { clean[max_base] = '\0'; clen = max_base; }
        while (clen > 0 && clean[clen - 1] == ' ')
            clean[--clen] = '\0';
        size_t pos = clen;
        if (pos > 0 && pos < COOPNET_MAX_DESC_LEN) out[pos] = '\0';
        memcpy(out, clean, pos);
        if (pos > 0 && pos + 1 <= COOPNET_MAX_DESC_LEN) out[pos++] = ' ';
        memcpy(out + pos, "#pw=1", 6);
    } else {
        memcpy(out, clean, strlen(clean) + 1);
    }
}

static bool cn_parse_room_desc_pw(const char *raw, char out_desc[64])
{
    bool has_pw = false;
    if (!raw) raw = "";
    char tmp[COOPNET_MAX_DESC_LEN + 1];
    snprintf(tmp, sizeof tmp, "%s", raw);
    char *tag = strstr(tmp, "#pw=1");
    if (tag) {
        has_pw = true;
        memmove(tag, tag + 5, strlen(tag + 5) + 1);
    }
    /* Trim whitespace */
    char *s = tmp;
    while (*s == ' ' || *s == '\t') ++s;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '-')) s[--n] = '\0';
    while (n > 0 && s[n - 1] == ' ') s[--n] = '\0';
    if (n >= 64) n = 63;
    memcpy(out_desc, s, n);
    out_desc[n] = '\0';
    return has_pw;
}

static void format_host_status(char *out, size_t cap)
{
    if (net.room_code[0])
        snprintf(out, cap, "Hosting %s", net.room_code);
    else
        snprintf(out, cap, "Hosting");
}

/* ---- Wire Framing & Socket I/O ---------------------------------------------------------- */

static bool send_all(PalSocket sock, const uint8_t *buf, size_t len)
{
    size_t off = 0;
    uint64_t deadline = pal_monotonic_ms() + 2000;
    while (off < len) {
#ifdef MSG_NOSIGNAL
        int n = (int)send(sock, (const char *)(buf + off), (int)(len - off), MSG_NOSIGNAL);
#else
        int n = (int)send(sock, (const char *)(buf + off), (int)(len - off), 0);
#endif
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n == 0) return false;
        int err = pal_sock_errno();
        if (err == PAL_EINTR) continue;
        if (err == PAL_EWOULDBLOCK || err == PAL_EINPROGRESS) {
            if (pal_monotonic_ms() >= deadline) return false;
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(sock, &wfds);
            struct timeval tv = {0, 50000};
            if (select((int)(sock + 1), NULL, &wfds, NULL, &tv) <= 0) continue;
            continue;
        }
        return false;
    }
    return true;
}

static bool send_frame(PalSocket sock, uint8_t opcode, const uint8_t *payload, size_t len)
{
    bool small_hdr = (opcode == OP_HELLO || opcode == OP_WELCOME || opcode == OP_REJECT);
    uint8_t hdr[5];
    size_t hdr_len;
    if (small_hdr) {
        put_be16(hdr, (uint16_t)(1 + len));
        hdr[2] = opcode;
        hdr_len = 3;
    } else {
        put_be32(hdr, (uint32_t)(1 + len));
        hdr[4] = opcode;
        hdr_len = 5;
    }
    if (!send_all(sock, hdr, hdr_len)) return false;
    if (len && payload && !send_all(sock, payload, len)) return false;
    return true;
}

static bool send_host_channel_frame(PalSocket sock, uint8_t opcode, uint8_t sender_seat,
                                    const uint8_t *payload, size_t len)
{
    uint8_t hdr[6];
    put_be32(hdr, (uint32_t)(2 + len));
    hdr[4] = opcode;
    hdr[5] = sender_seat;
    if (!send_all(sock, hdr, 6)) return false;
    if (len && payload && !send_all(sock, payload, len)) return false;
    return true;
}

static bool send_frame_stream(PalCoopnetStream *st, uint8_t opcode, const uint8_t *payload, size_t len)
{
    bool small_hdr = (opcode == OP_HELLO || opcode == OP_WELCOME || opcode == OP_REJECT);
    uint8_t hdr[5];
    size_t hdr_len;
    if (small_hdr) {
        put_be16(hdr, (uint16_t)(1 + len));
        hdr[2] = opcode;
        hdr_len = 3;
    } else {
        put_be32(hdr, (uint32_t)(1 + len));
        hdr[4] = opcode;
        hdr_len = 5;
    }
    if (!pal_cn_stream_write(st, hdr, hdr_len)) return false;
    if (len && payload && !pal_cn_stream_write(st, payload, len)) return false;
    return true;
}

static bool send_frame_peer(PeerConn *p, uint8_t opcode, const uint8_t *payload, size_t len)
{
    if (p->via_coopnet)
        return send_frame_stream(&p->cn_stream, opcode, payload, len);
    return send_frame(p->sock, opcode, payload, len);
}

static bool send_host_channel_frame_peer(PeerConn *p, uint8_t opcode, uint8_t sender_seat,
                                         const uint8_t *payload, size_t len)
{
    if (p->via_coopnet) {
        uint8_t hdr[6];
        put_be32(hdr, (uint32_t)(2 + len));
        hdr[4] = opcode;
        hdr[5] = sender_seat;
        if (!pal_cn_stream_write(&p->cn_stream, hdr, 6)) return false;
        if (len && payload && !pal_cn_stream_write(&p->cn_stream, payload, len)) return false;
        return true;
    }
    return send_host_channel_frame(p->sock, opcode, sender_seat, payload, len);
}

static bool send_frame_guest(uint8_t opcode, const uint8_t *payload, size_t len)
{
    if (net.guest_via_coopnet)
        return send_frame_stream(&net.guest_cn_stream, opcode, payload, len);
    return send_frame(net.guest_sock, opcode, payload, len);
}

static int rx_append(uint8_t **buf, size_t *len, size_t *cap, PalSocket sock)
{
    uint8_t tmp[16384];
    int n = (int)recv(sock, (char *)tmp, sizeof tmp, 0);
    if (n == 0) return -1; /* peer closed */
    if (n < 0) {
        int err = pal_sock_errno();
        if (err == PAL_EWOULDBLOCK || err == PAL_EINTR) return 0;
        return -1;
    }
    if (*len + (size_t)n > MAX_FRAME_BODY + 64) return -1;
    if (*len + (size_t)n > *cap) {
        size_t ncap = *cap ? *cap : 4096;
        while (ncap < *len + (size_t)n) ncap *= 2;
        uint8_t *g = (uint8_t *)realloc(*buf, ncap);
        if (!g) return -1;
        *buf = g;
        *cap = ncap;
    }
    memcpy(*buf + *len, tmp, (size_t)n);
    *len += (size_t)n;
    return n;
}

/* Returns 1 if a frame was popped, 0 if need more bytes, -1 on protocol error. */
static int rx_pop_frame(uint8_t *buf, size_t *len, bool hello_hdr, uint8_t *out_op,
                        const uint8_t **out_payload, size_t *out_plen, size_t *out_consumed)
{
    size_t hsz = hello_hdr ? 2 : 4;
    if (*len < hsz) return 0;
    uint32_t fsz = hello_hdr ? (uint32_t)get_be16(buf) : get_be32(buf);
    if (fsz < 1 || fsz > MAX_FRAME_BODY) return -1;
    if (*len < hsz + fsz) return 0;
    *out_op = buf[hsz];
    *out_payload = buf + hsz + 1;
    *out_plen = fsz - 1;
    *out_consumed = hsz + fsz;
    return 1;
}

static void rx_consume(uint8_t *buf, size_t *len, size_t consumed)
{
    if (consumed < *len) memmove(buf, buf + consumed, *len - consumed);
    *len -= consumed;
}

/* ---- Roster & Colors Mirroring to mem://session/ ---------------------------------------- */

static void publish_roster_and_colors_locked(void)
{
    const uint8_t *colors = (net.role == 1) ? net.color_lease_id :
                            (net.guest_colors_received ? net.guest_colors : NULL);
    if (colors) {
        bool diff = false;
        for (int i = 0; i < PAL_CAPACITY; ++i)
            if (colors[i] != net.published_colors[i]) { diff = true; break; }
        if (diff) {
            char line[64];
            int n = snprintf(line, sizeof line, "%u %u %u %u %u %u %u %u\n",
                             colors[0], colors[1], colors[2], colors[3],
                             colors[4], colors[5], colors[6], colors[7]);
            pal_store_put_no_notify(SESSION_DIR "/xbox.colors", line, (size_t)n);
            memcpy(net.published_colors, colors, PAL_CAPACITY);
        }
    }
    for (int seat = 1; seat <= PAL_CAPACITY; ++seat) {
        if (seat == net.seat) continue;
        int idx = seat - 1;
        uint64_t gen = (net.role == 1 && net.seat_pending[idx]) ? 0 : net.seat_gen[idx];
        const char *name = gen ? net.seat_names[idx] : "";
        bool changed_owner = (gen != net.published_seat_gen[idx]);
        bool changed_name = (strcmp(name, net.published_seat_name[idx]) != 0);
        if (changed_owner) {
            clear_seat_store_files(net.role, (uint8_t)seat);
        }
        if (gen && (changed_owner || changed_name)) {
            char marker[256], body[64];
            snprintf(marker, sizeof marker, "%s/xbox.seat.%d", SESSION_DIR, seat);
            int n = name[0] ? snprintf(body, sizeof body, "%" PRIu64 "\n%s\n", gen, name)
                            : snprintf(body, sizeof body, "%" PRIu64 "\n", gen);
            pal_store_put_no_notify(marker, body, (size_t)n);
        }
        net.published_seat_gen[idx] = gen;
        snprintf(net.published_seat_name[idx], PAL_NAME_LIMIT + 1, "%s", name);
    }
}

/* ---- Host Session Handlers -------------------------------------------------------------- */

static void host_drop_peer_locked(PeerConn *p)
{
    if (!p->used) return;
    if (p->via_coopnet) pal_cn_stream_free(&p->cn_stream);
    if (p->sock != PAL_INVALID_SOCK) pal_close_sock(p->sock);
    free(p->rx);
    if (p->seat >= 2 && p->seat <= PAL_CAPACITY) {
        int idx = p->seat - 1;
        if (net.seat_gen[idx] == p->generation) {
            net.seat_gen[idx] = 0;
            net.seat_pending[idx] = false;
            net.seat_names[idx][0] = '\0';
            for (int c = 0; c < CHANNEL_COUNT; ++c) channel_slot_clear(&net.slots[idx][c]);
            host_colors_sync();
            publish_roster_and_colors_locked();
        }
    }
    memset(p, 0, sizeof *p);
    p->sock = PAL_INVALID_SOCK;
}

static void host_handle_peer_frame_locked(PeerConn *p, uint8_t op, const uint8_t *pl, size_t plen)
{
    if (!p->handshake_done) {
        if (op != OP_HELLO || plen < 1 || plen > 33) {
            host_drop_peer_locked(p);
            return;
        }
        if (pl[0] != PAL_WIRE_VERSION) {
            uint8_t r = REJECT_VERSION;
            send_frame_peer(p, OP_REJECT, &r, 1);
            if (p->via_coopnet && net.cn_client) {
                CnSendCtx sctx = {net.cn_client, p->cn_peer_id};
                pal_cn_stream_tick(&p->cn_stream, cn_send_cb, &sctx, pal_monotonic_ms());
            }
            host_drop_peer_locked(p);
            return;
        }
        if (net.lobby_password[0] != '\0') {
            size_t want_len = strlen(net.lobby_password);
            if (plen - 1 != want_len || memcmp(pl + 1, net.lobby_password, want_len) != 0) {
                uint8_t r = REJECT_PASSWORD;
                send_frame_peer(p, OP_REJECT, &r, 1);
                if (p->via_coopnet && net.cn_client) {
                    CnSendCtx sctx = {net.cn_client, p->cn_peer_id};
                    pal_cn_stream_tick(&p->cn_stream, cn_send_cb, &sctx, pal_monotonic_ms());
                }
                host_drop_peer_locked(p);
                return;
            }
        }
        uint8_t cap = net.max_players;
        if (cap < 2) cap = 2;
        if (cap > PAL_CAPACITY) cap = PAL_CAPACITY;
        uint8_t free_seat = 0;
        for (uint8_t s = 2; s <= cap; ++s) {
            if (net.seat_gen[s - 1] == 0) { free_seat = s; break; }
        }
        if (!free_seat) {
            uint8_t r = REJECT_FULL;
            send_frame_peer(p, OP_REJECT, &r, 1);
            if (p->via_coopnet && net.cn_client) {
                CnSendCtx sctx = {net.cn_client, p->cn_peer_id};
                pal_cn_stream_tick(&p->cn_stream, cn_send_cb, &sctx, pal_monotonic_ms());
            }
            host_drop_peer_locked(p);
            return;
        }
        net.join_serial++;
        p->seat = free_seat;
        p->generation = net.join_serial;
        p->handshake_done = true;
        p->pending_first_frame = true;
        p->holding_profile = false;
        net.seat_gen[free_seat - 1] = p->generation;
        net.seat_pending[free_seat - 1] = false;
        net.seat_names[free_seat - 1][0] = '\0';
        for (int c = 0; c < CHANNEL_COUNT; ++c) channel_slot_clear(&net.slots[free_seat - 1][c]);
        host_colors_sync();

        /* Send WELCOME: [version:1][seat:1][gen:8][lobby_name] */
        uint8_t wbuf[1 + 1 + 8 + PAL_LOBBY_NAME_LIMIT];
        size_t nlen = strlen(net.lobby_name);
        wbuf[0] = PAL_WIRE_VERSION;
        wbuf[1] = p->seat;
        put_be64(wbuf + 2, p->generation);
        memcpy(wbuf + 10, net.lobby_name, nlen);
        if (!send_frame_peer(p, OP_WELCOME, wbuf, 10 + nlen)) {
            host_drop_peer_locked(p);
            return;
        }
        publish_roster_and_colors_locked();
        return;
    }

    int idx = p->seat - 1;
    if (p->pending_first_frame) {
        p->pending_first_frame = false;
        if (op == OP_SEAT_READY && plen == 1 && pl[0] == 0) {
            p->holding_profile = true;
            net.seat_pending[idx] = true;
            publish_roster_and_colors_locked();
            return;
        }
    }
    if (op == OP_SEAT_READY) {
        if (plen == 1 && pl[0] == 1) {
            p->holding_profile = false;
            net.seat_pending[idx] = false;
            publish_roster_and_colors_locked();
        }
        return;
    }
    if (op == OP_PING) return;
    if (op == OP_COLOR_WANT && plen == 1) {
        uint8_t chosen = host_colors_select(p->seat, p->generation, pl[0]);
        if (chosen) {
            uint8_t reply[2] = {pl[0], chosen};
            (void)send_frame_peer(p, OP_COLOR_WANT, reply, 2);
            publish_roster_and_colors_locked();
        }
        return;
    }
    if (op == OP_PLAYER_NAME && plen <= PAL_NAME_LIMIT) {
        char raw[PAL_NAME_LIMIT + 1];
        memcpy(raw, pl, plen);
        raw[plen] = '\0';
        normalize_name(raw, net.seat_names[idx]);
        publish_roster_and_colors_locked();
        return;
    }
    if (net.seat_pending[idx]) return;
    int ci = find_channel_by_opcode(op);
    if (ci >= 0 && CHANNELS[ci].owner == 2 && plen <= CHANNELS[ci].limit) {
        channel_slot_set(&net.slots[idx][ci], plen ? pl : NULL, plen);
        mirror_received_to_store(&CHANNELS[ci], 1, p->seat, plen ? pl : NULL, plen);
    }
}

static void host_flush_peer_locked(PeerConn *p, uint64_t now_ms)
{
    if (!p->used || !p->handshake_done) return;
    uint64_t roster[PAL_CAPACITY];
    for (int i = 0; i < PAL_CAPACITY; ++i) {
        bool visible = (i + 1 == p->seat) || !net.seat_pending[i];
        roster[i] = visible ? net.seat_gen[i] : 0;
    }
    bool roster_diff = memcmp(roster, p->sent_roster, sizeof roster) != 0;
    bool sent_any = false;

    if (roster_diff) {
        uint8_t rbuf[PAL_CAPACITY * 8];
        for (int i = 0; i < PAL_CAPACITY; ++i) put_be64(rbuf + i * 8, roster[i]);
        if (!send_frame_peer(p, OP_ROSTER, rbuf, sizeof rbuf)) {
            host_drop_peer_locked(p);
            return;
        }
        memcpy(p->sent_roster, roster, sizeof roster);
        sent_any = true;
    }

    bool colors_diff = !p->sent_colors_valid ||
                       memcmp(net.color_lease_id, p->sent_colors, PAL_CAPACITY) != 0 || roster_diff;
    if (colors_diff) {
        uint8_t cbuf[16 + PAL_CAPACITY];
        memcpy(cbuf, net.color_world, 16);
        memcpy(cbuf + 16, net.color_lease_id, PAL_CAPACITY);
        if (!send_frame_peer(p, OP_COLOR_ROSTER, cbuf, sizeof cbuf)) {
            host_drop_peer_locked(p);
            return;
        }
        memcpy(p->sent_colors, net.color_lease_id, PAL_CAPACITY);
        p->sent_colors_valid = true;
        sent_any = true;
    }

    bool any_name = false, names_diff = roster_diff;
    for (int i = 0; i < PAL_CAPACITY; ++i) {
        const char *cur = roster[i] ? net.seat_names[i] : "";
        if (cur[0] || p->sent_names[i][0]) any_name = true;
        if (strcmp(cur, p->sent_names[i]) != 0) names_diff = true;
    }
    if (any_name && (names_diff || !p->sent_names_valid)) {
        uint8_t nbuf[PAL_CAPACITY * (PAL_NAME_LIMIT + 1)];
        size_t off = 0;
        for (int i = 0; i < PAL_CAPACITY; ++i) {
            const char *cur = roster[i] ? net.seat_names[i] : "";
            size_t l = strlen(cur);
            if (l) { memcpy(nbuf + off, cur, l); off += l; }
            if (i + 1 < PAL_CAPACITY) nbuf[off++] = '\0';
            snprintf(p->sent_names[i], PAL_NAME_LIMIT + 1, "%s", cur);
        }
        if (!send_frame_peer(p, OP_PLAYER_NAME, nbuf, off)) {
            host_drop_peer_locked(p);
            return;
        }
        p->sent_names_valid = true;
        sent_any = true;
    }

    /* Relay host channels (seat 1) and peer snapshots (seats 2..8 != p->seat) */
    for (int seat = 1; seat <= PAL_CAPACITY; ++seat) {
        int sidx = seat - 1;
        if (seat == p->seat || roster[sidx] == 0) continue;
        for (int c = 0; c < CHANNEL_COUNT; ++c) {
            const PalChannel *ch = &CHANNELS[c];
            if (seat == 1) {
                if (ch->owner != 1) continue;
            } else {
                if (ch->owner != 2 || !ch->peer_snapshot) continue;
            }
            const ChannelSlot *sl = &net.slots[sidx][c];
            if (p->sent_chan_gen[sidx][c] == roster[sidx] && p->sent_chan_ver[sidx][c] == sl->version)
                continue;
            if (sl->len == 0 && p->sent_chan_gen[sidx][c] != roster[sidx]) {
                p->sent_chan_gen[sidx][c] = roster[sidx];
                p->sent_chan_ver[sidx][c] = sl->version;
                continue;
            }
            if (!send_host_channel_frame_peer(p, ch->opcode, (uint8_t)seat,
                                              sl->len ? sl->data : NULL, sl->len)) {
                host_drop_peer_locked(p);
                return;
            }
            p->sent_chan_gen[sidx][c] = roster[sidx];
            p->sent_chan_ver[sidx][c] = sl->version;
            sent_any = true;
        }
    }

    if (!sent_any && now_ms - p->last_sent_ms >= HEARTBEAT_MS) {
        if (!send_frame_peer(p, OP_PING, NULL, 0)) {
            host_drop_peer_locked(p);
            return;
        }
        sent_any = true;
    }
    if (sent_any) p->last_sent_ms = now_ms;
}

static void host_handle_udp_locked(void)
{
    if (net.udp_sock == PAL_INVALID_SOCK) return;
    uint8_t q[32];
    struct sockaddr_in from;
    socklen_t flen = sizeof from;
    int n = (int)recvfrom(net.udp_sock, (char *)q, sizeof q, 0, (struct sockaddr *)&from, &flen);
    if (n != 17) return;
    bool want_ext = (memcmp(q, "CITH-LAN\x02", 9) == 0);
    bool want_loc = (memcmp(q, "CITH-LAN\x01", 9) == 0);
    bool want_leg = (memcmp(q, "CITH-LAN\0", 9) == 0);
    if (!want_ext && !want_loc && !want_leg) return;

    uint8_t players = 1;
    for (int i = 1; i < PAL_CAPACITY; ++i)
        if (net.seat_gen[i]) players++;
    uint8_t cap = net.max_players;
    if (cap < 2) cap = 2;
    if (cap > PAL_CAPACITY) cap = PAL_CAPACITY;

    uint8_t resp[14 + PAL_LOBBY_NAME_LIMIT + 1 + 40];
    memcpy(resp, q + 9, 8);
    resp[8] = PAL_WIRE_VERSION;
    put_be16(resp + 9, net.listen_port);
    resp[11] = players;
    size_t total = 12;
    if (want_ext) {
        resp[12] = cap;
        resp[13] = (net.lobby_password[0] != '\0') ? 1 : 0;
        total = 14;
    }
    size_t nlen = strlen(net.lobby_name);
    memcpy(resp + total, net.lobby_name, nlen);
    total += nlen;
    if (want_loc || want_ext) {
        resp[total++] = '\0';
        int loc_idx = find_channel_by_opcode(16);
        if (loc_idx >= 0 && net.slots[0][loc_idx].len > 0 && net.slots[0][loc_idx].len <= 40) {
            memcpy(resp + total, net.slots[0][loc_idx].data, net.slots[0][loc_idx].len);
            total += net.slots[0][loc_idx].len;
        }
    }
    (void)sendto(net.udp_sock, (const char *)resp, (int)total, 0, (struct sockaddr *)&from, flen);
}

/* ---- Guest Session Handlers ------------------------------------------------------------- */

static void guest_handle_frame_locked(uint8_t op, const uint8_t *pl, size_t plen)
{
    if (op == OP_PING) return;
    if (op == OP_HOST_CLOSED) {
        net.guest_received_host_closed = true;
        net.guest_kicked = (plen >= 1 && pl[0] == 1);
        return;
    }
    if (op == OP_ROSTER && plen == PAL_CAPACITY * 8) {
        uint64_t next[PAL_CAPACITY];
        for (int i = 0; i < PAL_CAPACITY; ++i) next[i] = get_be64(pl + i * 8);
        if (!next[0] || next[net.seat - 1] != net.seat_gen[net.seat - 1]) return;
        for (int i = 0; i < PAL_CAPACITY; ++i) {
            if (next[i] != net.seat_gen[i]) {
                net.seat_names[i][0] = '\0';
                if (net.guest_colors_received) net.guest_colors[i] = 0;
                for (int c = 0; c < CHANNEL_COUNT; ++c) channel_slot_clear(&net.slots[i][c]);
            }
        }
        memcpy(net.seat_gen, next, sizeof next);
        publish_roster_and_colors_locked();
        return;
    }
    if (op == OP_PLAYER_NAME) {
        size_t off = 0;
        for (int i = 0; i < PAL_CAPACITY; ++i) {
            size_t start = off;
            while (off < plen && pl[off] != '\0') off++;
            size_t l = off - start;
            if (net.seat_gen[i] && l <= PAL_NAME_LIMIT) {
                char raw[PAL_NAME_LIMIT + 1];
                memcpy(raw, pl + start, l);
                raw[l] = '\0';
                normalize_name(raw, net.seat_names[i]);
            } else {
                net.seat_names[i][0] = '\0';
            }
            if (off < plen) off++;
        }
        publish_roster_and_colors_locked();
        return;
    }
    if (op == OP_COLOR_WANT && plen == 2) {
        net.guest_color_result_valid = true;
        net.guest_color_req = pl[0];
        net.guest_color_got = pl[1];
        return;
    }
    if (op == OP_COLOR_ROSTER && plen == 16 + PAL_CAPACITY) {
        const uint8_t *cols = pl + 16;
        if (cols[0] >= 1 && cols[0] <= PAL_COLOR_COUNT) {
            bool ok = true;
            for (int i = 1; i < PAL_CAPACITY; ++i)
                if (cols[i] > PAL_COLOR_COUNT) { ok = false; break; }
            if (ok) {
                memcpy(net.color_world, pl, 16);
                uuid_to_hex(net.color_world, net.world_hex);
                memcpy(net.guest_colors, cols, PAL_CAPACITY);
                net.guest_colors_received = true;
                publish_roster_and_colors_locked();
            }
        }
        return;
    }
    if (plen >= 1) {
        int ci = find_channel_by_opcode(op);
        if (ci < 0) return;
        uint8_t sender = pl[0];
        const uint8_t *body = pl + 1;
        size_t blen = plen - 1;
        if (sender < 1 || sender > PAL_CAPACITY || sender == net.seat || !net.seat_gen[sender - 1])
            return;
        const PalChannel *ch = &CHANNELS[ci];
        bool allowed = (sender == 1) ? (ch->owner == 1) : (ch->owner == 2 && ch->peer_snapshot);
        if (!allowed || blen > ch->limit) return;
        channel_slot_set(&net.slots[sender - 1][ci], blen ? body : NULL, blen);
        mirror_received_to_store(ch, 2, sender, blen ? body : NULL, blen);
    }
}

static bool guest_flush_locked(uint64_t now_ms)
{
    bool sent_any = false;
    if (net.guest_send_ready) {
        uint8_t one = 1;
        if (!send_frame_guest(OP_SEAT_READY, &one, 1)) return false;
        net.guest_send_ready = false;
        sent_any = true;
    }
    if (!net.guest_holding_profile) {
        int my_idx = net.seat - 1;
        for (int c = 0; c < CHANNEL_COUNT; ++c) {
            if (CHANNELS[c].owner != 2) continue;
            const ChannelSlot *sl = &net.slots[my_idx][c];
            if (net.guest_sent_ver[c] == sl->version) continue;
            if (!send_frame_guest(CHANNELS[c].opcode,
                                  sl->len ? sl->data : NULL, sl->len))
                return false;
            net.guest_sent_ver[c] = sl->version;
            sent_any = true;
        }
    }
    if (net.guest_color_want) {
        uint8_t c = net.guest_color_want;
        net.guest_color_want = 0;
        if (!send_frame_guest(OP_COLOR_WANT, &c, 1)) return false;
        sent_any = true;
    }
    if (net.guest_name_dirty) {
        net.guest_name_dirty = false;
        size_t l = strlen(net.nickname);
        if (!send_frame_guest(OP_PLAYER_NAME, (const uint8_t *)net.nickname, l))
            return false;
        sent_any = true;
    }
    if (!sent_any && now_ms - net.guest_last_sent_ms >= HEARTBEAT_MS) {
        if (!send_frame_guest(OP_PING, NULL, 0)) return false;
        sent_any = true;
    }
    if (sent_any) net.guest_last_sent_ms = now_ms;
    return true;
}

/* ---- Main Socket Event Loop Thread (1 thread for everything!) --------------------------- */

static void cn_drain_peer_rx_locked(PeerConn *p, uint64_t now_ms)
{
    while (p->used) {
        uint8_t op;
        const uint8_t *pl;
        size_t plen, cons;
        int got = rx_pop_frame(p->rx, &p->rx_len, !p->handshake_done, &op, &pl, &plen, &cons);
        if (got < 0) { host_drop_peer_locked(p); break; }
        if (got == 0) break;
        p->last_heard_ms = now_ms;
        host_handle_peer_frame_locked(p, op, pl, plen);
        if (p->used) rx_consume(p->rx, &p->rx_len, cons);
    }
}

static void cn_pump_host_locked(uint64_t now_ms)
{
    coopnet_client_t *cn = net.cn_client;
    if (!cn) return;

    coopnet_tick(cn);

    if (net.room_code[0] && (net.room_desc_dirty || net.room_name_dirty || net.room_settings_dirty)) {
        coopnet_room_update_t upd;
        memset(&upd, 0, sizeof upd);
        char clean_name[COOPNET_MAX_ROOM_NAME_LEN + 1];
        char clean_desc[COOPNET_MAX_DESC_LEN + 1];
        if (net.room_name_dirty || net.room_settings_dirty) {
            cn_sanitize_room_text(net.lobby_name, clean_name, COOPNET_MAX_ROOM_NAME_LEN, "Cat in the Hat");
            upd.mask |= COOPNET_UPDATE_ROOM_NAME;
            upd.room_name = clean_name;
            net.room_name_dirty = false;
        }
        if (net.room_settings_dirty) {
            uint8_t mp = net.max_players;
            if (mp < 2) mp = 2;
            if (mp > PAL_CAPACITY) mp = PAL_CAPACITY;
            upd.mask |= COOPNET_UPDATE_MAX_PLAYERS | COOPNET_UPDATE_IS_PUBLIC;
            upd.max_players = mp;
            upd.is_public = net.public_lobby;
            net.room_settings_dirty = false;
            net.room_desc_dirty = true;
        }
        if (net.room_desc_dirty) {
            const char *base = net.room_base_desc[0] ? net.room_base_desc : "House";
            cn_build_room_desc(base, net.lobby_password[0] != '\0', clean_desc);
            if (strcmp(clean_desc, net.last_room_desc) != 0) {
                upd.mask |= COOPNET_UPDATE_DESCRIPTION;
                upd.description = clean_desc;
                snprintf(net.last_room_desc, sizeof net.last_room_desc, "%s", clean_desc);
            }
            net.room_desc_dirty = false;
        }
        if (upd.mask != 0)
            (void)coopnet_update_room(cn, &upd);
    }

    coopnet_event_t ev;
    while (coopnet_poll_event(cn, &ev)) {
        switch (ev.type) {
        case COOPNET_EVENT_ROOM_CREATED:
            snprintf(net.room_code, sizeof net.room_code, "%s", ev.room_code);
            net.room_code_dirty = true;
            fprintf(stderr, "CITH Co-op: online room ready (code=%s, public=%d)\n",
                    net.room_code, net.public_lobby ? 1 : 0);
            break;
        case COOPNET_EVENT_PEER_JOINED: {
            int slot = -1;
            for (int i = 0; i < PAL_CAPACITY; ++i) {
                if (net.peers[i].used && net.peers[i].via_coopnet &&
                    net.peers[i].cn_peer_id == ev.peer_id) {
                    slot = -2;
                    break;
                }
                if (slot < 0 && !net.peers[i].used) slot = i;
            }
            if (slot >= 0) {
                PeerConn *p = &net.peers[slot];
                memset(p, 0, sizeof *p);
                p->used = true;
                p->via_coopnet = true;
                p->cn_peer_id = ev.peer_id;
                p->sock = PAL_INVALID_SOCK;
                pal_cn_stream_init(&p->cn_stream);
                p->connected_ms = p->last_heard_ms = p->last_sent_ms = now_ms;
            }
            break;
        }
        case COOPNET_EVENT_PEER_LEFT:
            for (int i = 0; i < PAL_CAPACITY; ++i) {
                if (net.peers[i].used && net.peers[i].via_coopnet &&
                    net.peers[i].cn_peer_id == ev.peer_id) {
                    host_drop_peer_locked(&net.peers[i]);
                    break;
                }
            }
            break;
        case COOPNET_EVENT_ERROR:
            fprintf(stderr, "CITH Co-op: forwarder error=%d\n", (int)ev.error);
            break;
        default:
            break;
        }
    }

    uint8_t pkt[COOPNET_MAX_PAYLOAD_SIZE];
    uint16_t from_id = 0;
    size_t n;
    while ((n = coopnet_poll_packet(cn, &from_id, pkt, sizeof pkt)) > 0) {
        PeerConn *p = NULL;
        for (int i = 0; i < PAL_CAPACITY; ++i) {
            if (net.peers[i].used && net.peers[i].via_coopnet && net.peers[i].cn_peer_id == from_id) {
                p = &net.peers[i];
                break;
            }
        }
        if (!p) continue;
        int rc = pal_cn_stream_on_packet(&p->cn_stream, pkt, n, &p->rx, &p->rx_len, &p->rx_cap,
                                         MAX_FRAME_BODY + 64, now_ms);
        if (rc < 0) {
            host_drop_peer_locked(p);
            continue;
        }
        p->last_heard_ms = now_ms;
        if (p->cn_stream.got_fin) {
            host_drop_peer_locked(p);
            continue;
        }
        cn_drain_peer_rx_locked(p, now_ms);
    }

    for (int i = 0; i < PAL_CAPACITY; ++i) {
        PeerConn *p = &net.peers[i];
        if (!p->used || !p->via_coopnet) continue;
        CnSendCtx sctx = {cn, p->cn_peer_id};
        pal_cn_stream_tick(&p->cn_stream, cn_send_cb, &sctx, now_ms);
    }
}

static void cn_flush_host_close_locked(void)
{
    coopnet_client_t *cn = net.cn_client;
    if (!cn) return;
    for (int iter = 0; iter < 3; ++iter) {
        uint64_t now = pal_monotonic_ms();
        for (int i = 0; i < PAL_CAPACITY; ++i) {
            if (net.peers[i].used && net.peers[i].via_coopnet) {
                CnSendCtx sctx = {cn, net.peers[i].cn_peer_id};
                pal_cn_stream_tick(&net.peers[i].cn_stream, cn_send_cb, &sctx, now);
            }
        }
        coopnet_tick(cn);
        net_sleep_ms(12);
    }
}

static void cn_pump_guest_locked(uint64_t now_ms, bool *alive)
{
    coopnet_client_t *cn = net.cn_client;
    if (!cn) return;

    coopnet_tick(cn);

    coopnet_event_t ev;
    while (coopnet_poll_event(cn, &ev)) {
        if (ev.type == COOPNET_EVENT_PEER_LEFT && ev.peer_id == COOPNET_HOST_PEER_ID) {
            if (ev.leave_reason == COOPNET_LEAVE_HOST_CLOSED) {
                net.guest_received_host_closed = true;
                snprintf(net.status_detail, sizeof net.status_detail, "Host closed the session");
            } else {
                snprintf(net.status_detail, sizeof net.status_detail, "Connection to host lost");
            }
            *alive = false;
            return;
        }
        if (ev.type == COOPNET_EVENT_ERROR) {
            fprintf(stderr, "CITH Co-op: guest forwarder error=%d\n", (int)ev.error);
        }
    }

    uint8_t pkt[COOPNET_MAX_PAYLOAD_SIZE];
    uint16_t from_id = 0;
    size_t n;
    while (*alive && (n = coopnet_poll_packet(cn, &from_id, pkt, sizeof pkt)) > 0) {
        if (from_id != COOPNET_HOST_PEER_ID) continue;
        int rc = pal_cn_stream_on_packet(&net.guest_cn_stream, pkt, n,
                                         &net.guest_rx, &net.guest_rx_len, &net.guest_rx_cap,
                                         MAX_FRAME_BODY + 64, now_ms);
        if (rc < 0) {
            snprintf(net.status_detail, sizeof net.status_detail, "Invalid online frame.");
            *alive = false;
            return;
        }
        net.guest_last_heard_ms = now_ms;
        if (net.guest_cn_stream.got_fin) {
            net.guest_received_host_closed = true;
            snprintf(net.status_detail, sizeof net.status_detail, "Host closed the session");
            *alive = false;
            return;
        }
        while (*alive) {
            uint8_t op;
            const uint8_t *pl;
            size_t plen, cons;
            int got = rx_pop_frame(net.guest_rx, &net.guest_rx_len, false, &op, &pl, &plen, &cons);
            if (got < 0) {
                snprintf(net.status_detail, sizeof net.status_detail, "Invalid LAN frame.");
                *alive = false;
                break;
            }
            if (got == 0) break;
            guest_handle_frame_locked(op, pl, plen);
            rx_consume(net.guest_rx, &net.guest_rx_len, cons);
            if (net.guest_received_host_closed) {
                snprintf(net.status_detail, sizeof net.status_detail, "%s",
                         net.guest_kicked ? "Kicked by host" : "Host closed the session");
                *alive = false;
                break;
            }
        }
    }
}

static void net_loop_body(void)
{
    while (true) {
        fd_set rfds;
        FD_ZERO(&rfds);
        PalSocket max_fd = PAL_INVALID_SOCK;
        int role_snap;
        bool has_cn = false;

        net_lock();
        if (net.stop_requested || !net.running) {
            net_unlock();
            break;
        }
        role_snap = net.role;
        has_cn = (net.cn_client != NULL);
        if (net.wake_rx != PAL_INVALID_SOCK) {
            FD_SET(net.wake_rx, &rfds);
            if (max_fd == PAL_INVALID_SOCK || net.wake_rx > max_fd) max_fd = net.wake_rx;
        }
        if (role_snap == 1) {
            if (net.server_sock != PAL_INVALID_SOCK) {
                FD_SET(net.server_sock, &rfds);
                if (max_fd == PAL_INVALID_SOCK || net.server_sock > max_fd) max_fd = net.server_sock;
            }
            if (net.udp_sock != PAL_INVALID_SOCK) {
                FD_SET(net.udp_sock, &rfds);
                if (max_fd == PAL_INVALID_SOCK || net.udp_sock > max_fd) max_fd = net.udp_sock;
            }
            for (int i = 0; i < PAL_CAPACITY; ++i) {
                if (net.peers[i].used && !net.peers[i].via_coopnet && net.peers[i].sock != PAL_INVALID_SOCK) {
                    FD_SET(net.peers[i].sock, &rfds);
                    if (max_fd == PAL_INVALID_SOCK || net.peers[i].sock > max_fd)
                        max_fd = net.peers[i].sock;
                }
            }
        } else if (role_snap == 2) {
            if (!net.guest_via_coopnet && net.guest_sock != PAL_INVALID_SOCK) {
                FD_SET(net.guest_sock, &rfds);
                if (max_fd == PAL_INVALID_SOCK || net.guest_sock > max_fd) max_fd = net.guest_sock;
            }
        }
        net_unlock();

        struct timeval tv = {0, has_cn ? 5000 : 20000};
        int ready = (max_fd != PAL_INVALID_SOCK) ? select((int)(max_fd + 1), &rfds, NULL, NULL, &tv) : 0;
        if (ready < 0 && pal_sock_errno() == PAL_EINTR) continue;

        uint64_t now_ms = pal_monotonic_ms();
        net_lock();
        if (net.stop_requested || !net.running) {
            net_unlock();
            break;
        }
        if (ready > 0 && net.wake_rx != PAL_INVALID_SOCK && FD_ISSET(net.wake_rx, &rfds))
            wake_drain();

        if (net.role == 1) {
            if (pal_store_exists(SESSION_DIR "/xbox.leave")) {
                for (int i = 0; i < PAL_CAPACITY; ++i) {
                    if (net.peers[i].used && net.peers[i].handshake_done) {
                        (void)send_frame_peer(&net.peers[i], OP_HOST_CLOSED, NULL, 0);
                    }
                }
                cn_flush_host_close_locked();
                for (int i = 0; i < PAL_CAPACITY; ++i) host_drop_peer_locked(&net.peers[i]);
                if (net.server_sock != PAL_INVALID_SOCK) { pal_close_sock(net.server_sock); net.server_sock = PAL_INVALID_SOCK; }
                if (net.udp_sock != PAL_INVALID_SOCK) { pal_close_sock(net.udp_sock); net.udp_sock = PAL_INVALID_SOCK; }
                if (net.cn_client) {
                    coopnet_leave_room(net.cn_client);
                    coopnet_destroy(net.cn_client);
                    net.cn_client = NULL;
                }
                snprintf(net.status_detail, sizeof net.status_detail, "Left session");
                net.running = false;
                net.session_ended = true;
                net_unlock();
                break;
            }
            if (net.cn_client)
                cn_pump_host_locked(now_ms);
            if (ready > 0 && net.udp_sock != PAL_INVALID_SOCK && FD_ISSET(net.udp_sock, &rfds))
                host_handle_udp_locked();
            if (ready > 0 && net.server_sock != PAL_INVALID_SOCK && FD_ISSET(net.server_sock, &rfds)) {
                for (;;) {
                    PalSocket cs = accept(net.server_sock, NULL, NULL);
                    if (cs == PAL_INVALID_SOCK) break;
                    int slot = -1;
                    for (int i = 0; i < PAL_CAPACITY; ++i)
                        if (!net.peers[i].used) { slot = i; break; }
                    if (slot < 0) {
                        pal_close_sock(cs);
                        continue;
                    }
                    sock_set_nonblock(cs, true);
                    sock_set_nodelay(cs);
                    PeerConn *p = &net.peers[slot];
                    memset(p, 0, sizeof *p);
                    p->used = true;
                    p->sock = cs;
                    p->connected_ms = p->last_heard_ms = p->last_sent_ms = now_ms;
                }
            }
            for (int i = 0; i < PAL_CAPACITY; ++i) {
                PeerConn *p = &net.peers[i];
                if (!p->used) continue;
                if (!p->via_coopnet && ready > 0 && FD_ISSET(p->sock, &rfds)) {
                    int r = rx_append(&p->rx, &p->rx_len, &p->rx_cap, p->sock);
                    if (r < 0) {
                        host_drop_peer_locked(p);
                        continue;
                    }
                    cn_drain_peer_rx_locked(p, now_ms);
                }
                if (!p->used) continue;
                uint64_t timeout = p->handshake_done ? PEER_TIMEOUT_MS : HELLO_TIMEOUT_MS;
                if (now_ms - p->last_heard_ms >= timeout) {
                    host_drop_peer_locked(p);
                    continue;
                }
                host_flush_peer_locked(p, now_ms);
                if (p->used && p->via_coopnet && net.cn_client) {
                    CnSendCtx sctx = {net.cn_client, p->cn_peer_id};
                    pal_cn_stream_tick(&p->cn_stream, cn_send_cb, &sctx, now_ms);
                }
            }
        } else if (net.role == 2) {
            bool alive = true;
            if (pal_store_exists(SESSION_DIR "/xbox.leave")) {
                snprintf(net.status_detail, sizeof net.status_detail, "Left session");
                alive = false;
            }
            if (alive && net.guest_via_coopnet) {
                cn_pump_guest_locked(now_ms, &alive);
            } else if (alive && ready > 0 && net.guest_sock != PAL_INVALID_SOCK && FD_ISSET(net.guest_sock, &rfds)) {
                int r = rx_append(&net.guest_rx, &net.guest_rx_len, &net.guest_rx_cap, net.guest_sock);
                if (r < 0) {
                    snprintf(net.status_detail, sizeof net.status_detail, "The peer disconnected.");
                    alive = false;
                } else {
                    while (alive) {
                        uint8_t op;
                        const uint8_t *pl;
                        size_t plen, cons;
                        int got = rx_pop_frame(net.guest_rx, &net.guest_rx_len, false,
                                               &op, &pl, &plen, &cons);
                        if (got < 0) {
                            snprintf(net.status_detail, sizeof net.status_detail, "Invalid LAN frame.");
                            alive = false;
                            break;
                        }
                        if (got == 0) break;
                        net.guest_last_heard_ms = now_ms;
                        guest_handle_frame_locked(op, pl, plen);
                        rx_consume(net.guest_rx, &net.guest_rx_len, cons);
                        if (net.guest_received_host_closed) {
                            snprintf(net.status_detail, sizeof net.status_detail, "%s",
                                     net.guest_kicked ? "Kicked by host" : "Host closed the session");
                            alive = false;
                            break;
                        }
                    }
                }
            }
            if (alive && now_ms - net.guest_last_heard_ms >= PEER_TIMEOUT_MS) {
                snprintf(net.status_detail, sizeof net.status_detail, "The peer timed out.");
                alive = false;
            }
            if (alive && !guest_flush_locked(now_ms)) {
                snprintf(net.status_detail, sizeof net.status_detail, "The peer disconnected.");
                alive = false;
            }
            if (alive && net.guest_via_coopnet && net.cn_client) {
                CnSendCtx sctx = {net.cn_client, COOPNET_HOST_PEER_ID};
                pal_cn_stream_tick(&net.guest_cn_stream, cn_send_cb, &sctx, now_ms);
            }
            if (!alive) {
                if (net.attached && strcmp(net.status_detail, "Left session") != 0) {
                    net.host_disconnect_pending = true;
                    snprintf(net.host_disconnect_reason, sizeof net.host_disconnect_reason, "%s",
                             net.guest_received_host_closed
                                 ? (net.guest_kicked ? "Kicked by host" : "Host closed the session")
                                 : "Connection to host lost");
                }
                pal_store_delete_no_notify(SESSION_DIR "/peer-connected");
                if (net.guest_sock != PAL_INVALID_SOCK) {
                    pal_close_sock(net.guest_sock);
                    net.guest_sock = PAL_INVALID_SOCK;
                }
                if (net.cn_client) {
                    coopnet_leave_room(net.cn_client);
                    coopnet_destroy(net.cn_client);
                    net.cn_client = NULL;
                }
                pal_cn_stream_free(&net.guest_cn_stream);
                net.guest_via_coopnet = false;
                net.running = false;
                net.session_ended = true;
                net_unlock();
                break;
            }
        }
        net_unlock();
    }
}

#ifdef _WIN32
static DWORD WINAPI net_thread_entry(LPVOID unused)
{
    (void)unused;
    net_loop_body();
    return 0;
}
#else
static void *net_thread_entry(void *unused)
{
    (void)unused;
    net_loop_body();
    return NULL;
}
#endif

/* ---- Store Write Hook (Game -> Socket immediate wakeup!) -------------------------------- */

static void on_store_write(const char *path, const uint8_t *data, size_t len)
{
    if (!path) return;
    if (strncmp(path, SESSION_DIR "/", sizeof SESSION_DIR) == 0) {
        const char *name = path + sizeof SESSION_DIR;
        net_lock();
        if (net.running && (net.role == 1 || net.role == 2)) {
            int ci = find_channel_by_local_name(name, (uint8_t)net.role);
            if (ci >= 0 && len <= CHANNELS[ci].limit) {
                channel_slot_set(&net.slots[net.seat - 1][ci], len ? data : NULL, len);
                if (net.role == 1 && net.cn_client && strcmp(name, "p1.location") == 0 && len > 0) {
                    cn_format_room_desc_from_location(data, len, net.room_base_desc);
                    net.room_desc_dirty = true;
                }
                wake_signal();
            } else if (strcmp(name, "xbox.leave") == 0) {
                wake_signal();
            }
        }
        net_unlock();
    } else if (strncmp(path, LOBBY_DIR "/", sizeof LOBBY_DIR) == 0) {
        net.dirty_flag = true;
    }
}

/* ---- Session Start / Stop --------------------------------------------------------------- */

static void clear_session_state_locked(void)
{
    for (int i = 0; i < PAL_CAPACITY; ++i) {
        net.seat_gen[i] = 0;
        net.seat_pending[i] = false;
        net.seat_names[i][0] = '\0';
        net.color_lease_gen[i] = 0;
        net.color_lease_id[i] = 0;
        net.guest_colors[i] = 0;
        net.published_seat_gen[i] = 0;
        net.published_seat_name[i][0] = '\0';
        net.published_colors[i] = 0;
        for (int c = 0; c < CHANNEL_COUNT; ++c) channel_slot_clear(&net.slots[i][c]);
    }
    memset(net.guest_sent_ver, 0, sizeof net.guest_sent_ver);
    net.guest_colors_received = false;
    net.guest_color_want = 0;
    net.guest_color_result_valid = false;
    net.guest_name_dirty = false;
    net.guest_holding_profile = false;
    net.guest_send_ready = false;
    net.world_matched = false;
    net.world_hex[0] = '\0';
    net.profile_required = false;
    net.profile_confirmed = false;
    net.profile_waiting_reply = false;
    net.session_ended = false;
    net.attached = false;
    net.guest_received_host_closed = false;
    net.guest_kicked = false;
    net.room_code[0] = '\0';
    net.room_code_dirty = false;
    net.room_base_desc[0] = '\0';
    net.pending_room_desc[0] = '\0';
    net.last_room_desc[0] = '\0';
    net.room_desc_dirty = false;
    net.room_name_dirty = false;
    net.room_settings_dirty = false;
    pal_store_clear_prefix(SESSION_DIR "/");
    pal_session_bump_epoch();
}

void pal_net_stop_session(void)
{
    net_lock_init();
    net_lock();
    bool was_thread = net.thread_running;
    if (net.role == 1) {
        for (int i = 0; i < PAL_CAPACITY; ++i) {
            if (net.peers[i].used && net.peers[i].handshake_done) {
                (void)send_frame_peer(&net.peers[i], OP_HOST_CLOSED, NULL, 0);
            }
        }
        if (!was_thread) cn_flush_host_close_locked();
    }
    net.stop_requested = true;
    net.running = false;
    wake_signal();
    net_unlock();

    if (was_thread) {
#ifdef _WIN32
        WaitForSingleObject(net.thread, 5000);
        CloseHandle(net.thread);
        net.thread = NULL;
#else
        pthread_join(net.thread, NULL);
#endif
        net.thread_running = false;
    }

    net_lock();
    if (net.server_sock != PAL_INVALID_SOCK) { pal_close_sock(net.server_sock); net.server_sock = PAL_INVALID_SOCK; }
    if (net.udp_sock != PAL_INVALID_SOCK) { pal_close_sock(net.udp_sock); net.udp_sock = PAL_INVALID_SOCK; }
    if (net.guest_sock != PAL_INVALID_SOCK) { pal_close_sock(net.guest_sock); net.guest_sock = PAL_INVALID_SOCK; }
    for (int i = 0; i < PAL_CAPACITY; ++i) host_drop_peer_locked(&net.peers[i]);
    if (net.cn_client) {
        coopnet_leave_room(net.cn_client);
        coopnet_destroy(net.cn_client);
        net.cn_client = NULL;
    }
    pal_cn_stream_free(&net.guest_cn_stream);
    net.guest_via_coopnet = false;
    free(net.guest_rx);
    net.guest_rx = NULL;
    net.guest_rx_len = net.guest_rx_cap = 0;
    clear_session_state_locked();
    pal_store_delete_no_notify(SESSION_DIR "/peer-connected");
    pal_store_delete_no_notify(SESSION_DIR "/p1.location");
    pal_store_delete_no_notify(SESSION_DIR "/xbox.pause");
    pal_store_delete_no_notify(SESSION_DIR "/xbox.start");
    pal_store_delete_no_notify(SESSION_DIR "/xbox.leave");
    net.role = 0;
    net.seat = 0;
    net.stop_requested = false;
    net_unlock();
}

static bool start_net_thread_locked(void)
{
    net.stop_requested = false;
    net.running = true;
#ifdef _WIN32
    net.thread = CreateThread(NULL, 0, net_thread_entry, NULL, 0, NULL);
    if (!net.thread) { net.running = false; return false; }
#else
    if (pthread_create(&net.thread, NULL, net_thread_entry, NULL) != 0) {
        net.running = false;
        return false;
    }
#endif
    net.thread_running = true;
    return true;
}

bool pal_net_start_host(const char *lobby_name, uint16_t port, uint16_t discovery_port,
                        const char *player_name, uint8_t preferred_color, uint16_t *bound_port,
                        uint16_t *bound_discovery_port)
{
    net_winsock_init();
    net_lock_init();
    init_config_dir();
    pal_net_stop_session();
    pal_store_set_on_write(on_store_write);
    (void)wake_pair_create();

    PalSocket srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv == PAL_INVALID_SOCK) return false;
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof sin);
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_ANY);
    sin.sin_port = htons(port);
    if (bind(srv, (struct sockaddr *)&sin, sizeof sin) != 0 || listen(srv, 8) != 0) {
        pal_close_sock(srv);
        return false;
    }
    socklen_t slen = sizeof sin;
    if (getsockname(srv, (struct sockaddr *)&sin, &slen) != 0) {
        pal_close_sock(srv);
        return false;
    }
    uint16_t actual_port = ntohs(sin.sin_port);
    sock_set_nonblock(srv, true);

    PalSocket udp = PAL_INVALID_SOCK;
    uint16_t actual_disc = 0;
    if (discovery_port != 0xFFFF) {
        udp = socket(AF_INET, SOCK_DGRAM, 0);
        if (udp != PAL_INVALID_SOCK) {
            setsockopt(udp, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
            struct sockaddr_in usin;
            memset(&usin, 0, sizeof usin);
            usin.sin_family = AF_INET;
            usin.sin_addr.s_addr = htonl(INADDR_ANY);
            usin.sin_port = htons(discovery_port);
            if (bind(udp, (struct sockaddr *)&usin, sizeof usin) == 0) {
                socklen_t ulen = sizeof usin;
                if (getsockname(udp, (struct sockaddr *)&usin, &ulen) == 0)
                    actual_disc = ntohs(usin.sin_port);
                sock_set_nonblock(udp, true);
            } else {
                pal_close_sock(udp);
                udp = PAL_INVALID_SOCK;
            }
        }
    }

    net_lock();
    clear_session_state_locked();
    net.role = 1;
    net.seat = 1;
    net.server_sock = srv;
    net.udp_sock = udp;
    net.listen_port = actual_port;
    net.discovery_port = actual_disc;
    net.join_serial = 1;
    net.seat_gen[0] = 1;
    snprintf(net.lobby_name, sizeof net.lobby_name, "%s",
             (lobby_name && *lobby_name) ? lobby_name : "Cat in the Hat");
    if (player_name) normalize_name(player_name, net.nickname);
    snprintf(net.seat_names[0], PAL_NAME_LIMIT + 1, "%s", net.nickname);
    load_or_create_world_id(net.color_world);
    uuid_to_hex(net.color_world, net.world_hex);
    host_colors_sync();
    if (preferred_color >= 1 && preferred_color <= PAL_COLOR_COUNT)
        host_colors_select(1, 1, preferred_color);

    pal_store_put_no_notify(SESSION_DIR "/house", "", 0);
    pal_store_put_no_notify(SESSION_DIR "/session", "", 0);
    publish_roster_and_colors_locked();
    net.session_started_ms = pal_monotonic_ms();

    snprintf(net.room_base_desc, sizeof net.room_base_desc, "House");
    if (net.online_coop_accepted && net.host_online_enabled) {
        char cn_host[256];
        uint16_t cn_port = 0;
        if (cn_resolve_endpoint_cached(cn_host, &cn_port)) {
            coopnet_client_t *cn = cn_create_client_for_endpoint(cn_host, cn_port);
            if (cn) {
                char clean_name[COOPNET_MAX_ROOM_NAME_LEN + 1];
                char clean_desc[COOPNET_MAX_DESC_LEN + 1];
                uint8_t mp = net.max_players;
                if (mp < 2) mp = 2;
                if (mp > PAL_CAPACITY) mp = PAL_CAPACITY;
                cn_sanitize_room_text(net.lobby_name, clean_name, COOPNET_MAX_ROOM_NAME_LEN, "Cat in the Hat");
                cn_build_room_desc("House", net.lobby_password[0] != '\0', clean_desc);
                if (coopnet_create_room(cn, mp, net.public_lobby, clean_name, clean_desc) > 0) {
                    net.cn_client = cn;
                    snprintf(net.last_room_desc, sizeof net.last_room_desc, "%s", clean_desc);
                    fprintf(stderr, "CITH Co-op: creating online room via %s:%u (public=%d, max=%u, pw=%d)\n",
                            cn_host, cn_port, net.public_lobby ? 1 : 0, (unsigned)mp,
                            net.lobby_password[0] ? 1 : 0);
                } else {
                    coopnet_destroy(cn);
                }
            }
        }
    }

    bool ok = start_net_thread_locked();
    net_unlock();

    if (!ok) {
        pal_net_stop_session();
        return false;
    }
    if (bound_port) *bound_port = actual_port;
    if (bound_discovery_port) *bound_discovery_port = actual_disc;
    fprintf(stderr, "CITH Co-op: native C host listening on TCP %u (UDP discovery %u)\n",
            actual_port, actual_disc);
    return true;
}

static bool tcp_connect_timeout(const char *address, uint16_t port, PalSocket *out_sock)
{
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char port_s[16];
    snprintf(port_s, sizeof port_s, "%u", port);
    if (getaddrinfo(address, port_s, &hints, &res) != 0 || !res) return false;

    PalSocket s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == PAL_INVALID_SOCK) { freeaddrinfo(res); return false; }
    sock_set_nonblock(s, true);
    int rc = connect(s, res->ai_addr, (int)res->ai_addrlen);
    freeaddrinfo(res);
    if (rc != 0) {
        int err = pal_sock_errno();
        if (err != PAL_EWOULDBLOCK && err != PAL_EINPROGRESS) {
            pal_close_sock(s);
            return false;
        }
        fd_set wfds, efds;
        FD_ZERO(&wfds);
        FD_ZERO(&efds);
        FD_SET(s, &wfds);
        FD_SET(s, &efds);
        struct timeval tv = {CONNECT_TIMEOUT_MS / 1000, (CONNECT_TIMEOUT_MS % 1000) * 1000};
        int sel = select((int)(s + 1), NULL, &wfds, &efds, &tv);
        if (sel <= 0 || FD_ISSET(s, &efds)) {
            pal_close_sock(s);
            return false;
        }
        int so_err = 0;
        socklen_t slen = sizeof so_err;
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&so_err, &slen) != 0 || so_err != 0) {
            pal_close_sock(s);
            return false;
        }
    }
    sock_set_nodelay(s);
    *out_sock = s;
    return true;
}

static int map_reject_code(uint8_t code, bool sent_pw)
{
    if (code == REJECT_VERSION) return PAL_JOIN_ERR_VERSION;
    if (code == REJECT_FULL) return PAL_JOIN_ERR_FULL;
    if (code == REJECT_PASSWORD) return sent_pw ? PAL_JOIN_ERR_WRONG_PASSWORD : PAL_JOIN_ERR_PASSWORD_REQUIRED;
    return PAL_JOIN_ERR_FAILED;
}

bool pal_net_start_guest_ex(const char *address, uint16_t port, const char *player_name,
                            bool hold_for_profile, const char *password)
{
    net_winsock_init();
    net_lock_init();
    init_config_dir();
    pal_net_stop_session();
    net.last_join_error = PAL_JOIN_ERR_NONE;
    pal_store_set_on_write(on_store_write);
    (void)wake_pair_create();

    PalSocket s = PAL_INVALID_SOCK;
    if (!tcp_connect_timeout(address, port, &s)) {
        net.last_join_error = PAL_JOIN_ERR_FAILED;
        return false;
    }

    /* Send HELLO([version:1][password?]) + (SEAT_READY(0) if hold_for_profile else PING) */
    uint8_t hello[1 + 32];
    hello[0] = PAL_WIRE_VERSION;
    size_t pw_len = password ? strlen(password) : 0;
    if (pw_len > 32) pw_len = 32;
    if (pw_len > 0) memcpy(hello + 1, password, pw_len);
    if (!send_frame(s, OP_HELLO, hello, 1 + pw_len)) {
        pal_close_sock(s);
        net.last_join_error = PAL_JOIN_ERR_FAILED;
        return false;
    }
    if (hold_for_profile) {
        uint8_t zero = 0;
        if (!send_frame(s, OP_SEAT_READY, &zero, 1)) {
            pal_close_sock(s);
            net.last_join_error = PAL_JOIN_ERR_FAILED;
            return false;
        }
    } else {
        if (!send_frame(s, OP_PING, NULL, 0)) {
            pal_close_sock(s);
            net.last_join_error = PAL_JOIN_ERR_FAILED;
            return false;
        }
    }

    /* Wait for WELCOME or REJECT */
    uint8_t *rx = NULL;
    size_t rx_len = 0, rx_cap = 0;
    uint64_t deadline = pal_monotonic_ms() + HELLO_TIMEOUT_MS;
    uint8_t op = 0;
    const uint8_t *pl = NULL;
    size_t plen = 0, cons = 0;
    bool got_answer = false;
    while (pal_monotonic_ms() < deadline) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(s, &rfds);
        struct timeval tv = {0, 50000};
        int sel = select((int)(s + 1), &rfds, NULL, NULL, &tv);
        if (sel > 0) {
            if (rx_append(&rx, &rx_len, &rx_cap, s) < 0) break;
            int got = rx_pop_frame(rx, &rx_len, true, &op, &pl, &plen, &cons);
            if (got < 0) break;
            if (got == 1) { got_answer = true; break; }
        }
    }
    if (!got_answer || op != OP_WELCOME || plen <= 10 || pl[0] != PAL_WIRE_VERSION) {
        if (got_answer && op == OP_REJECT && plen >= 1)
            net.last_join_error = map_reject_code(pl[0], pw_len > 0);
        else
            net.last_join_error = PAL_JOIN_ERR_FAILED;
        free(rx);
        pal_close_sock(s);
        return false;
    }
    uint8_t assigned_seat = pl[1];
    uint64_t assigned_gen = get_be64(pl + 2);
    if (assigned_seat < 2 || assigned_seat > PAL_CAPACITY || assigned_gen == 0) {
        free(rx);
        pal_close_sock(s);
        return false;
    }
    size_t nlen = plen - 10;
    if (nlen > PAL_LOBBY_NAME_LIMIT) nlen = PAL_LOBBY_NAME_LIMIT;
    char host_name[PAL_LOBBY_NAME_LIMIT + 1];
    memcpy(host_name, pl + 10, nlen);
    host_name[nlen] = '\0';
    rx_consume(rx, &rx_len, cons);

    char norm_nick[PAL_NAME_LIMIT + 1];
    normalize_name(player_name ? player_name : net.nickname, norm_nick);
    if (norm_nick[0])
        (void)send_frame(s, OP_PLAYER_NAME, (const uint8_t *)norm_nick, strlen(norm_nick));

    net_lock();
    clear_session_state_locked();
    net.role = 2;
    net.seat = assigned_seat;
    net.guest_sock = s;
    net.guest_rx = rx;
    net.guest_rx_len = rx_len;
    net.guest_rx_cap = rx_cap;
    net.seat_gen[0] = 1;
    net.seat_gen[assigned_seat - 1] = assigned_gen;
    snprintf(net.lobby_name, sizeof net.lobby_name, "%s", host_name);
    snprintf(net.nickname, sizeof net.nickname, "%s", norm_nick);
    snprintf(net.join_host, sizeof net.join_host, "%s", address);
    net.join_port = port;
    net.guest_holding_profile = hold_for_profile;
    net.guest_last_heard_ms = net.guest_last_sent_ms = net.session_started_ms = pal_monotonic_ms();

    pal_store_put_no_notify(SESSION_DIR "/house", "", 0);
    pal_store_put_no_notify(SESSION_DIR "/session", "", 0);
    pal_store_put_no_notify(SESSION_DIR "/peer-connected", "", 0);

    /* Process any trailing frames already buffered right after WELCOME */
    while (net.guest_rx_len > 0) {
        uint8_t fop;
        const uint8_t *fpl;
        size_t fplen, fcons;
        int got = rx_pop_frame(net.guest_rx, &net.guest_rx_len, false, &fop, &fpl, &fplen, &fcons);
        if (got != 1) break;
        guest_handle_frame_locked(fop, fpl, fplen);
        rx_consume(net.guest_rx, &net.guest_rx_len, fcons);
    }

    bool ok = start_net_thread_locked();
    net_unlock();
    if (!ok) {
        pal_net_stop_session();
        return false;
    }
    fprintf(stderr, "CITH Co-op: native C guest connected to %s:%u as seat %u\n",
            address, port, assigned_seat);
    return true;
}

bool pal_net_start_guest(const char *address, uint16_t port, const char *player_name,
                         bool hold_for_profile)
{
    return pal_net_start_guest_ex(address, port, player_name, hold_for_profile, NULL);
}

bool pal_net_start_guest_room_ex(const char *room_code, const char *player_name,
                                 bool hold_for_profile, const char *password)
{
    net_winsock_init();
    net_lock_init();
    init_config_dir();
    net.last_join_error = PAL_JOIN_ERR_FAILED;
    if (!net.online_coop_accepted || !cn_is_room_code(room_code))
        return false;

    char code[COOPNET_ROOM_CODE_LEN + 1];
    while (*room_code == ' ' || *room_code == '\t') ++room_code;
    for (int i = 0; i < COOPNET_ROOM_CODE_LEN; ++i)
        code[i] = (char)toupper((unsigned char)room_code[i]);
    code[COOPNET_ROOM_CODE_LEN] = '\0';

    char cn_host[256];
    uint16_t cn_port = 0;
    if (!cn_resolve_endpoint_cached(cn_host, &cn_port))
        return false;

    pal_net_stop_session();
    pal_store_set_on_write(on_store_write);
    (void)wake_pair_create();

    coopnet_client_t *cn = cn_create_client_for_endpoint(cn_host, cn_port);
    if (!cn) return false;
    if (coopnet_join_room(cn, code) == 0) {
        coopnet_destroy(cn);
        return false;
    }

    /* Wait for ROOM_JOINED and connected state (DIRECT_P2P or RELAYED). */
    bool joined = false;
    bool failed = false;
    uint64_t join_deadline = pal_monotonic_ms() + 7000;
    while (pal_monotonic_ms() < join_deadline) {
        coopnet_tick(cn);
        coopnet_event_t ev;
        while (coopnet_poll_event(cn, &ev)) {
            if (ev.type == COOPNET_EVENT_ROOM_JOINED) {
                joined = true;
            } else if (ev.type == COOPNET_EVENT_ERROR) {
                fprintf(stderr, "CITH Co-op: room join error=%d\n", (int)ev.error);
                failed = true;
                break;
            } else if (ev.type == COOPNET_EVENT_PEER_LEFT && ev.peer_id == COOPNET_HOST_PEER_ID) {
                failed = true;
                break;
            }
        }
        if (failed) break;
        if (joined) {
            coopnet_conn_state_t st = coopnet_get_peer_state(cn, COOPNET_HOST_PEER_ID);
            if (st == COOPNET_STATE_DIRECT_P2P || st == COOPNET_STATE_RELAYED)
                break;
        }
        net_sleep_ms(10);
    }
    if (!joined || failed) {
        coopnet_leave_room(cn);
        coopnet_destroy(cn);
        return false;
    }

    PalCoopnetStream stream;
    pal_cn_stream_init(&stream);
    CnSendCtx sctx = {cn, COOPNET_HOST_PEER_ID};

    uint8_t hello[1 + 32];
    hello[0] = PAL_WIRE_VERSION;
    size_t pw_len = password ? strlen(password) : 0;
    if (pw_len > 32) pw_len = 32;
    if (pw_len > 0) memcpy(hello + 1, password, pw_len);
    (void)send_frame_stream(&stream, OP_HELLO, hello, 1 + pw_len);
    if (hold_for_profile) {
        uint8_t zero = 0;
        (void)send_frame_stream(&stream, OP_SEAT_READY, &zero, 1);
    } else {
        (void)send_frame_stream(&stream, OP_PING, NULL, 0);
    }

    uint8_t *rx = NULL;
    size_t rx_len = 0, rx_cap = 0;
    uint64_t deadline = pal_monotonic_ms() + 4500;
    uint8_t op = 0;
    const uint8_t *pl = NULL;
    size_t plen = 0, cons = 0;
    bool got_answer = false;
    while (pal_monotonic_ms() < deadline) {
        uint64_t now = pal_monotonic_ms();
        coopnet_tick(cn);
        pal_cn_stream_tick(&stream, cn_send_cb, &sctx, now);
        coopnet_event_t ev;
        while (coopnet_poll_event(cn, &ev)) {
            if (ev.type == COOPNET_EVENT_PEER_LEFT && ev.peer_id == COOPNET_HOST_PEER_ID) {
                failed = true;
                break;
            }
        }
        if (failed) break;
        uint8_t pkt[COOPNET_MAX_PAYLOAD_SIZE];
        uint16_t from_id = 0;
        size_t n;
        while ((n = coopnet_poll_packet(cn, &from_id, pkt, sizeof pkt)) > 0) {
            if (from_id != COOPNET_HOST_PEER_ID) continue;
            if (pal_cn_stream_on_packet(&stream, pkt, n, &rx, &rx_len, &rx_cap,
                                        MAX_FRAME_BODY + 64, now) < 0) {
                failed = true;
                break;
            }
            int got = rx_pop_frame(rx, &rx_len, true, &op, &pl, &plen, &cons);
            if (got < 0) { failed = true; break; }
            if (got == 1) { got_answer = true; break; }
        }
        if (got_answer || failed) break;
        net_sleep_ms(5);
    }
    if (!got_answer || failed || op != OP_WELCOME || plen <= 10 || pl[0] != PAL_WIRE_VERSION) {
        if (got_answer && op == OP_REJECT && plen >= 1)
            net.last_join_error = map_reject_code(pl[0], pw_len > 0);
        else
            net.last_join_error = PAL_JOIN_ERR_FAILED;
        free(rx);
        pal_cn_stream_free(&stream);
        coopnet_leave_room(cn);
        coopnet_destroy(cn);
        return false;
    }
    uint8_t assigned_seat = pl[1];
    uint64_t assigned_gen = get_be64(pl + 2);
    if (assigned_seat < 2 || assigned_seat > PAL_CAPACITY || assigned_gen == 0) {
        free(rx);
        pal_cn_stream_free(&stream);
        coopnet_leave_room(cn);
        coopnet_destroy(cn);
        return false;
    }
    size_t nlen = plen - 10;
    if (nlen > PAL_LOBBY_NAME_LIMIT) nlen = PAL_LOBBY_NAME_LIMIT;
    char host_name[PAL_LOBBY_NAME_LIMIT + 1];
    memcpy(host_name, pl + 10, nlen);
    host_name[nlen] = '\0';
    rx_consume(rx, &rx_len, cons);

    char norm_nick[PAL_NAME_LIMIT + 1];
    normalize_name(player_name ? player_name : net.nickname, norm_nick);
    if (norm_nick[0])
        (void)send_frame_stream(&stream, OP_PLAYER_NAME, (const uint8_t *)norm_nick, strlen(norm_nick));

    net_lock();
    clear_session_state_locked();
    net.role = 2;
    net.seat = assigned_seat;
    net.cn_client = cn;
    net.guest_via_coopnet = true;
    net.guest_cn_stream = stream;
    net.guest_sock = PAL_INVALID_SOCK;
    net.guest_rx = rx;
    net.guest_rx_len = rx_len;
    net.guest_rx_cap = rx_cap;
    net.seat_gen[0] = 1;
    net.seat_gen[assigned_seat - 1] = assigned_gen;
    snprintf(net.lobby_name, sizeof net.lobby_name, "%s", host_name);
    snprintf(net.nickname, sizeof net.nickname, "%s", norm_nick);
    snprintf(net.room_code, sizeof net.room_code, "%s", code);
    snprintf(net.join_host, sizeof net.join_host, "%s", code);
    net.join_port = 0;
    net.guest_holding_profile = hold_for_profile;
    net.guest_last_heard_ms = net.guest_last_sent_ms = net.session_started_ms = pal_monotonic_ms();

    pal_store_put_no_notify(SESSION_DIR "/house", "", 0);
    pal_store_put_no_notify(SESSION_DIR "/session", "", 0);
    pal_store_put_no_notify(SESSION_DIR "/peer-connected", "", 0);

    while (net.guest_rx_len > 0) {
        uint8_t fop;
        const uint8_t *fpl;
        size_t fplen, fcons;
        int got = rx_pop_frame(net.guest_rx, &net.guest_rx_len, false, &fop, &fpl, &fplen, &fcons);
        if (got != 1) break;
        guest_handle_frame_locked(fop, fpl, fplen);
        rx_consume(net.guest_rx, &net.guest_rx_len, fcons);
    }

    bool ok = start_net_thread_locked();
    net_unlock();
    if (!ok) {
        pal_net_stop_session();
        return false;
    }
    net.last_join_error = PAL_JOIN_ERR_NONE;
    fprintf(stderr, "CITH Co-op: online guest joined room %s as seat %u\n", code, assigned_seat);
    return true;
}

bool pal_net_start_guest_room(const char *room_code, const char *player_name,
                              bool hold_for_profile)
{
    return pal_net_start_guest_room_ex(room_code, player_name, hold_for_profile, NULL);
}

bool pal_net_get_room_code(char *out, size_t cap)
{
    if (!out || cap == 0) return false;
    out[0] = '\0';
    net_lock_init();
    net_lock();
    bool has = (net.room_code[0] != '\0');
    if (has) snprintf(out, cap, "%s", net.room_code);
    net_unlock();
    return has;
}

bool pal_net_online_accepted(void)
{
    net_lock_init();
    init_config_dir();
    return net.online_coop_accepted;
}

void pal_net_set_online_accepted(bool accepted)
{
    net_lock_init();
    net_lock();
    init_config_dir();
    net.online_coop_accepted = accepted;
    if (!accepted) {
        net.cn_endpoint_checked = false;
        net.cn_host[0] = '\0';
        net.cn_port = 0;
        net.cn_next_resolve_ms = 0;
        /* Drop online entries from browser list immediately on opt-out. */
        int keep = 0;
        for (int i = 0; i < net.server_count; ++i) {
            if (!net.servers[i].is_coopnet) {
                if (keep != i) net.servers[keep] = net.servers[i];
                ++keep;
            }
        }
        net.server_count = keep;
        snprintf(net.browser_status, sizeof net.browser_status, "%s",
                 keep > 0 ? "LAN games" : "Online Co-op disabled");
        if (net.role == 0 && net.lobby_enabled)
            lobby_write_view(net.browser_status, keep > 0);
    }
    save_online_config();
    net_unlock();
}

bool pal_net_public_lobby(void)
{
    net_lock_init();
    init_config_dir();
    return net.public_lobby;
}

void pal_net_set_public_lobby(bool is_public)
{
    net_lock_init();
    net_lock();
    init_config_dir();
    net.public_lobby = is_public;
    save_online_config();
    net_unlock();
}

bool pal_net_censor_code(void)
{
    net_lock_init();
    init_config_dir();
    return net.censor_code;
}

void pal_net_set_censor_code(bool censor)
{
    net_lock_init();
    net_lock();
    init_config_dir();
    net.censor_code = censor;
    save_online_config();
    net_unlock();
}

bool pal_net_host_online_enabled(void)
{
    net_lock_init();
    return net.host_online_enabled;
}

void pal_net_set_host_online_enabled(bool enabled)
{
    net_lock_init();
    net_lock();
    net.host_online_enabled = enabled;
    net_unlock();
}

bool pal_net_is_room_code_text(const char *s)
{
    return cn_is_room_code(s);
}

bool pal_net_copy_to_clipboard(const char *text)
{
    if (!text || !text[0]) return false;
#ifdef CITH_TARGET_PS2
    return cith_ps2_set_clipboard(text);
#elif defined(_WIN32)
    size_t len = strlen(text) + 1;
    if (!OpenClipboard(NULL)) return false;
    EmptyClipboard();
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, len);
    if (!mem) { CloseClipboard(); return false; }
    void *dst = GlobalLock(mem);
    if (dst) { memcpy(dst, text, len); GlobalUnlock(mem); }
    SetClipboardData(CF_TEXT, mem);
    CloseClipboard();
    return true;
#elif defined(CITH_PAL_NET_HAS_SDL)
    return SDL_SetClipboardText(text);
#else
    return false;
#endif
}

/* ---- UDP LAN Discovery Client ----------------------------------------------------------- */

static void lobby_run_discovery(void)
{
    net_winsock_init();
    init_config_dir();
    net.server_count = 0;
    net.browser_busy = true;
    snprintf(net.browser_status, sizeof net.browser_status, "Searching...");
    lobby_write_view("Searching...", false);

    PalSocket s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s != PAL_INVALID_SOCK) {
        int one = 1;
        setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&one, sizeof one);
        sock_set_nonblock(s, true);

        uint8_t ext_nonce[8], loc_nonce[8], leg_nonce[8];
        random_bytes(ext_nonce, 8);
        random_bytes(loc_nonce, 8);
        random_bytes(leg_nonce, 8);

        uint8_t q0[17], q1[17], q2[17];
        memcpy(q0, "CITH-LAN\x02", 9); memcpy(q0 + 9, ext_nonce, 8);
        memcpy(q1, "CITH-LAN\x01", 9); memcpy(q1 + 9, loc_nonce, 8);
        memcpy(q2, "CITH-LAN\0", 9);  memcpy(q2 + 9, leg_nonce, 8);

        struct sockaddr_in bcast;
        memset(&bcast, 0, sizeof bcast);
        bcast.sin_family = AF_INET;
        bcast.sin_addr.s_addr = htonl(INADDR_BROADCAST);
        bcast.sin_port = htons(PAL_NET_DISCOVERY_PORT);

        (void)sendto(s, (const char *)q0, sizeof q0, 0, (struct sockaddr *)&bcast, sizeof bcast);
        (void)sendto(s, (const char *)q1, sizeof q1, 0, (struct sockaddr *)&bcast, sizeof bcast);
        (void)sendto(s, (const char *)q2, sizeof q2, 0, (struct sockaddr *)&bcast, sizeof bcast);

        uint64_t deadline = pal_monotonic_ms() + 500;
        while (net.server_count < PAL_DISCOVERY_MAX) {
            uint64_t now = pal_monotonic_ms();
            if (now >= deadline) break;
            uint64_t rem = deadline - now;
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(s, &rfds);
            struct timeval tv = {(long)(rem / 1000), (long)((rem % 1000) * 1000)};
            if (select((int)(s + 1), &rfds, NULL, NULL, &tv) <= 0) break;

            uint8_t resp[256];
            struct sockaddr_in from;
            socklen_t flen = sizeof from;
            int n = (int)recvfrom(s, (char *)resp, sizeof resp, 0, (struct sockaddr *)&from, &flen);
            if (n <= 12 || ntohs(from.sin_port) != PAL_NET_DISCOVERY_PORT) continue;
            bool is_ext = memcmp(resp, ext_nonce, 8) == 0;
            bool is_loc = memcmp(resp, loc_nonce, 8) == 0;
            bool is_leg = memcmp(resp, leg_nonce, 8) == 0;
            if (!is_ext && !is_loc && !is_leg) continue;
            if (is_ext && n <= 14) continue;
            uint8_t build = resp[8];
            uint16_t tcp_port = get_be16(resp + 9);
            uint8_t players = resp[11];
            uint8_t cap = is_ext ? resp[12] : PAL_CAPACITY;
            bool has_pw = is_ext ? ((resp[13] & 1) != 0) : false;
            if (cap < 2 || cap > PAL_CAPACITY) cap = PAL_CAPACITY;
            if (build != PAL_WIRE_VERSION || !tcp_port || players < 1 || players > PAL_CAPACITY)
                continue;

            char ip[64] = {0};
            inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
            int dup_idx = -1;
            for (int i = 0; i < net.server_count; ++i)
                if (!net.servers[i].is_coopnet && strcmp(net.servers[i].address, ip) == 0 &&
                    net.servers[i].port == tcp_port) { dup_idx = i; break; }
            if (dup_idx >= 0 && !is_ext) continue;

            size_t off = is_ext ? 14 : 12;
            size_t rem_len = (size_t)n - off;
            size_t name_len = rem_len;
            char desc[COOPNET_MAX_DESC_LEN + 1] = {0};
            if (is_loc || is_ext) {
                const uint8_t *nul = (const uint8_t *)memchr(resp + off, '\0', rem_len);
                if (!nul) continue;
                name_len = (size_t)(nul - (resp + off));
                size_t loc_len = rem_len - name_len - 1;
                if (loc_len > 0)
                    cn_format_room_desc_from_location(nul + 1, loc_len, desc);
            }
            if (name_len == 0 || name_len > PAL_LOBBY_NAME_LIMIT) continue;

            DiscoveredServer *ds = (dup_idx >= 0) ? &net.servers[dup_idx] : &net.servers[net.server_count++];
            memset(ds, 0, sizeof *ds);
            memcpy(ds->name, resp + off, name_len);
            ds->name[name_len] = '\0';
            snprintf(ds->address, sizeof ds->address, "%s", ip);
            snprintf(ds->description, sizeof ds->description, "%.63s", desc);
            ds->port = tcp_port;
            ds->players = players;
            ds->capacity = cap;
            ds->has_password = has_pw;
        }
        pal_close_sock(s);
    }

    /* Online server browser: ONLY when user explicitly opted in! */
    if (net.online_coop_accepted && net.server_count < PAL_DISCOVERY_MAX) {
        char cn_host[256];
        uint16_t cn_port = 0;
        if (cn_resolve_endpoint_cached(cn_host, &cn_port)) {
            coopnet_client_t *cn = cn_create_client_for_endpoint(cn_host, cn_port);
            if (cn) {
                if (coopnet_list_rooms(cn, 0) > 0) {
                    uint64_t deadline = pal_monotonic_ms() + 1200;
                    bool done = false;
                    while (!done && pal_monotonic_ms() < deadline) {
                        coopnet_tick(cn);
                        coopnet_event_t ev;
                        while (coopnet_poll_event(cn, &ev)) {
                            if (ev.type == COOPNET_EVENT_ROOM_LIST_ENTRY) {
                                if (net.server_count < PAL_DISCOVERY_MAX) {
                                    DiscoveredServer *ds = &net.servers[net.server_count++];
                                    memset(ds, 0, sizeof *ds);
                                    ds->is_coopnet = true;
                                    snprintf(ds->room_code, sizeof ds->room_code, "%s", ev.room_info.room_code);
                                    snprintf(ds->name, sizeof ds->name, "%s", ev.room_info.room_name);
                                    ds->has_password = cn_parse_room_desc_pw(ev.room_info.description, ds->description);
                                    ds->players = ev.room_info.current_players;
                                    ds->capacity = ev.room_info.max_players;
                                }
                            } else if (ev.type == COOPNET_EVENT_ROOM_LIST_DONE ||
                                       ev.type == COOPNET_EVENT_ERROR) {
                                done = true;
                                break;
                            }
                        }
                        if (!done) net_sleep_ms(10);
                    }
                }
                coopnet_destroy(cn);
            }
        }
    }

    net.browser_busy = false;
    const char *msg = net.server_count > 0
        ? (net.online_coop_accepted ? "Online / LAN Games" : "LAN games")
        : (net.online_coop_accepted ? "No games found" : "No LAN games found");
    snprintf(net.browser_status, sizeof net.browser_status, "%s", msg);
    lobby_write_view(msg, net.server_count > 0);
}

/* ---- Built-In Native Lobby Controller --------------------------------------------------- */

static bool take_lobby_string(const char *rel, char *out, size_t cap)
{
    char path[128];
    snprintf(path, sizeof path, "%s/%s", LOBBY_DIR, rel);
    size_t len = 0;
    if (!pal_store_get(path, out, cap - 1, &len, NULL, NULL)) return false;
    pal_store_delete_no_notify(path);
    if (len >= cap) len = cap - 1;
    out[len] = '\0';
    while (len > 0 && (out[len - 1] == '\n' || out[len - 1] == '\r' || out[len - 1] == ' '))
        out[--len] = '\0';
    return true;
}

static void lobby_poll_nickname(void)
{
    char buf[PAL_NAME_LIMIT + 16];
    size_t len = 0;
    if (!pal_store_get(LOBBY_DIR "/nickname", buf, sizeof buf - 1, &len, NULL, NULL)) return;
    buf[len] = '\0';
    char *nl = strpbrk(buf, "\r\n");
    if (nl) *nl = '\0';
    char norm[PAL_NAME_LIMIT + 1];
    normalize_name(buf, norm);
    if (strcmp(norm, net.nickname) == 0) return;
    snprintf(net.nickname, sizeof net.nickname, "%s", norm);
    char saved[PAL_NAME_LIMIT + 4];
    snprintf(saved, sizeof saved, "%s\n", net.nickname);
    disk_write_text("nickname", saved);
    pal_net_set_player_name(net.nickname);
}

static uint8_t lobby_take_color_choice(void)
{
    char buf[32];
    if (!take_lobby_string("profile-choice", buf, sizeof buf)) return 0;
    unsigned v = (unsigned)strtoul(buf, NULL, 10);
    return (v >= 1 && v <= PAL_COLOR_COUNT) ? (uint8_t)v : 0;
}

static bool lobby_poll_profile(uint64_t now_ms)
{
    net_lock();
    bool has_colors = (net.role == 1) || net.guest_colors_received;
    if (!has_colors || net.seat < 1 || net.seat > PAL_CAPACITY) {
        bool grace = (!net.attached && net.role == 2 && (now_ms - net.session_started_ms) < COLOR_OFFER_GRACE_MS);
        net_unlock();
        return grace;
    }
    const uint8_t *cols = (net.role == 1) ? net.color_lease_id : net.guest_colors;
    uint8_t active = cols[net.seat - 1];
    unsigned avail_mask = colors_available_mask(cols, net.seat);
    char world[33];
    snprintf(world, sizeof world, "%s", net.world_hex);
    bool reply_valid = net.guest_color_result_valid;
    uint8_t reply_req = net.guest_color_req, reply_got = net.guest_color_got;
    net_unlock();

    if (!net.world_matched && world[0]) {
        net.world_matched = true;
        net.preferred_color = load_color_pref(world);
        net.profile_required = (net.role == 2 && !net.attached &&
                                (net.preferred_color == 0 || !net.nickname[0]));
        uint8_t pref = (net.role == 1 && net.menu_color && (avail_mask & (1u << (net.menu_color - 1))))
                       ? net.menu_color : net.preferred_color;
        if (!net.profile_required && pref && (avail_mask & (1u << (pref - 1)))) {
            if (pref != active && pal_net_select_color(pref)) {
                net.profile_waiting_reply = true;
                net.profile_pending_color = pref;
                net.profile_reply_deadline_ms = now_ms + COLOR_REPLY_TIMEOUT_MS;
            } else if (pref == active) {
                net.preferred_color = pref;
                net.profile_confirmed = true;
                save_color_pref(world, pref);
            }
        }
    }

    if (net.profile_waiting_reply) {
        if (active == net.profile_pending_color ||
            (reply_valid && reply_req == net.profile_pending_color) ||
            now_ms >= net.profile_reply_deadline_ms) {
            if (active == net.profile_pending_color ||
                (reply_valid && reply_req == net.profile_pending_color && reply_got == net.profile_pending_color)) {
                net.preferred_color = net.profile_pending_color;
                net.profile_confirmed = true;
                save_color_pref(world, net.preferred_color);
            }
            net.profile_waiting_reply = false;
        }
    }

    if (!net.profile_waiting_reply) {
        uint8_t choice = lobby_take_color_choice();
        if (choice) {
            if (choice == active) {
                net.preferred_color = choice;
                net.profile_confirmed = true;
                save_color_pref(world, choice);
            } else if ((avail_mask & (1u << (choice - 1))) && pal_net_select_color(choice)) {
                net.profile_waiting_reply = true;
                net.profile_pending_color = choice;
                net.profile_reply_deadline_ms = now_ms + COLOR_REPLY_TIMEOUT_MS;
            }
        }
    }

    bool picker = net.profile_required && !(net.profile_confirmed && net.nickname[0]);
    uint8_t pref = net.preferred_color;
    if (picker && !pref) pref = net.menu_color;
    if (!pref || !(avail_mask & (1u << (pref - 1)))) pref = active;
    lobby_write_profile(picker, avail_mask, active, pref);
    return picker || net.profile_waiting_reply;
}

bool pal_net_lobby_ensure(void)
{
    if (net.initialized) return net.lobby_enabled;
    net.initialized = true;
    net_lock_init();

    const char *ext_lobby = PAL_ENV(LOBBY_DIR);
    const char *ext_session = getenv("CITH_SESSION_DIR");
    const char *disable = getenv("CITH_PAL_DISABLE_NATIVE_NET");
    /* Ignore our own in-memory lobby/session env vars if inherited across a
     * self-relaunch (e.g. Display Settings -> Apply restart via execv or
     * CreateProcess). Only external disk-backed lobby/session launchers
     * disable the embedded native C socket lobby. */
    const bool inherited_mem_lobby = ext_lobby && strcmp(ext_lobby, LOBBY_DIR) == 0;
    const bool inherited_mem_session = ext_session && strcmp(ext_session, SESSION_DIR) == 0;
    if ((disable && *disable && strcmp(disable, "0") != 0) ||
        (ext_lobby && *ext_lobby && !inherited_mem_lobby) ||
        (ext_session && *ext_session && !inherited_mem_session)) {
        net.lobby_enabled = false;
        return false;
    }
    if (inherited_mem_session) {
        (void)pal_setenv("CITH_SESSION_DIR", "");
        (void)pal_setenv("CITH_SESSION_SLOT", "");
        (void)pal_setenv("CITH_PAL_SEAT", "");
    }

    init_config_dir();
    pal_store_set_on_write(on_store_write);
    atexit(pal_net_shutdown);

    char nick_buf[PAL_NAME_LIMIT + 16] = {0};
    if (disk_read_text("nickname", nick_buf, sizeof nick_buf)) {
        char *nl = strpbrk(nick_buf, "\r\n");
        if (nl) *nl = '\0';
        normalize_name(nick_buf, net.nickname);
    }
    net.menu_color = load_color_pref("default");
    if (!net.menu_color) net.menu_color = 1;

    lobby_write_view("Co-op", false);
    lobby_write_nickname();
    lobby_write_join_address("");
    lobby_load_history();
    lobby_write_idle_profile();

    (void)pal_setenv("CITH_PAL_LOBBY_DIR", LOBBY_DIR);
    (void)pal_setenv("CITH_XBOX_LOBBY_DIR", LOBBY_DIR);
    net.lobby_enabled = true;
    fprintf(stderr, "CITH Co-op: native C socket lobby enabled (zero disk IPC)\n");
    return true;
}

void pal_net_lobby_tick(void)
{
    if (!net.lobby_enabled) return;
    lobby_poll_nickname();

    if (net.role != 0) {
        if (net.session_ended || !net.running) {
            bool was_attached = net.attached;
            int was_role = net.role;
            char detail[sizeof net.status_detail];
            net_lock();
            memcpy(detail, net.status_detail, sizeof detail);
            detail[sizeof detail - 1] = '\0';
            net_unlock();
            pal_store_delete_no_notify(LOBBY_DIR "/accept");
            pal_net_stop_session();
            lobby_write_idle_profile();
            const char *msg = was_attached
                ? (detail[0] && strcmp(detail, "Left session") != 0 ? detail : "Session ended")
                : (was_role == 1 ? "Could not host" : "Could not join");
            lobby_write_view(msg, false);
            return;
        }
        char req[64];
        if (!net.attached && take_lobby_string("request", req, sizeof req) && strcmp(req, "cancel") == 0) {
            pal_store_delete_no_notify(LOBBY_DIR "/accept");
            pal_net_stop_session();
            lobby_write_idle_profile();
            lobby_write_view("Co-op", false);
            return;
        }
        bool choosing = lobby_poll_profile(pal_monotonic_ms());
        if (!net.attached && !choosing) {
            char acc[128];
            int n = snprintf(acc, sizeof acc, "CITHXATT1 %d %d\n%s\n", net.role, net.seat, SESSION_DIR);
            pal_store_put_no_notify(LOBBY_DIR "/accept", acc, (size_t)n);
            if (net.role == 2) {
                pal_net_admit_guest();
                if (net.record_join_history) {
                    history_record(net.join_host, net.join_port);
                    net.record_join_history = false;
                }
            }
            net.attached = true;
            char st[64];
            if (net.role == 1) format_host_status(st, sizeof st);
            else snprintf(st, sizeof st, "Connected");
            lobby_write_view(st, false);
        } else if (net.attached && net.role == 1 && net.room_code_dirty) {
            net_lock();
            net.room_code_dirty = false;
            char st[64];
            format_host_status(st, sizeof st);
            net_unlock();
            lobby_write_view(st, false);
        }
        return;
    }

    uint8_t idle_choice = lobby_take_color_choice();
    if (idle_choice) {
        net.menu_color = idle_choice;
        save_color_pref("default", idle_choice);
        lobby_write_idle_profile();
    }

    char req[300];
    if (!take_lobby_string("request", req, sizeof req) || !req[0]) return;

    if (strcmp(req, "show direct") == 0) {
        lobby_write_join_address(net.history_count > 0 ? net.history[0].label : "");
        lobby_write_view("Join via IP", false);
        return;
    }
    if (strcmp(req, "cancel") == 0) {
        lobby_write_view("Co-op", false);
        return;
    }
    if (strncmp(req, "pin ", 4) == 0 || strncmp(req, "forget ", 7) == 0) {
        bool is_pin = (req[0] == 'p');
        const char *label = req + (is_pin ? 4 : 7);
        for (int i = 0; i < net.history_count; ++i) {
            if (strcmp(net.history[i].label, label) == 0) {
                if (is_pin) {
                    net.history[i].pinned = !net.history[i].pinned;
                } else {
                    memmove(&net.history[i], &net.history[i + 1],
                            (size_t)(net.history_count - 1 - i) * sizeof net.history[0]);
                    net.history_count--;
                }
                lobby_write_history(true);
                break;
            }
        }
        return;
    }
    if (strcmp(req, "refresh") == 0) {
        lobby_run_discovery();
        return;
    }
    if (strcmp(req, "host") == 0) {
        lobby_write_view("Starting host...", false);
        const char *lobby_name = net.configured_lobby_name[0] ? net.configured_lobby_name
                               : (net.nickname[0] ? net.nickname : "Cat in the Hat");
        if (!pal_net_start_host(lobby_name, PAL_NET_DEFAULT_PORT, PAL_NET_DISCOVERY_PORT,
                                net.nickname, net.menu_color, NULL, NULL)) {
            lobby_write_view("Could not host", false);
        }
        return;
    }
    if (strncmp(req, "connect ", 8) == 0 || strncmp(req, "join ", 5) == 0) {
        if (strncmp(req, "connect ", 8) == 0) {
            const char *arg = req + 8;
            if (cn_is_room_code(arg)) {
                if (!net.online_coop_accepted) {
                    lobby_write_view("Enable Online Co-op first", false);
                    return;
                }
                lobby_write_view("Joining room...", false);
                net.record_join_history = false;
                if (!pal_net_start_guest_room(arg, net.nickname, true)) {
                    lobby_write_view("Could not join room", false);
                }
                return;
            }
            char host[PAL_ADDR_MAX];
            uint16_t port = PAL_NET_DEFAULT_PORT;
            if (!parse_address_port(arg, host, &port)) {
                lobby_write_view("Use room code or IP[:port]", false);
                return;
            }
            lobby_write_view("Joining...", false);
            net.record_join_history = true;
            if (!pal_net_start_guest(host, port, net.nickname, true)) {
                net.record_join_history = false;
                lobby_write_view("Could not join", false);
            }
            return;
        } else {
            int idx = req[5] - '0';
            if (req[6] != '\0' || idx < 0 || idx >= net.server_count) {
                lobby_write_view("No such game", false);
                return;
            }
            if (net.servers[idx].is_coopnet) {
                lobby_write_view("Joining room...", false);
                net.record_join_history = false;
                if (!pal_net_start_guest_room(net.servers[idx].room_code, net.nickname, true)) {
                    lobby_write_view("Could not join room", false);
                }
                return;
            }
            char host[PAL_ADDR_MAX];
            uint16_t port = net.servers[idx].port;
            snprintf(host, sizeof host, "%s", net.servers[idx].address);
            lobby_write_view("Joining...", false);
            net.record_join_history = true;
            if (!pal_net_start_guest(host, port, net.nickname, true)) {
                net.record_join_history = false;
                lobby_write_view("Could not join", false);
            }
            return;
        }
    }
}

void pal_net_shutdown(void)
{
    pal_net_stop_session();
    if (net.wake_rx != PAL_INVALID_SOCK) { pal_close_sock(net.wake_rx); net.wake_rx = PAL_INVALID_SOCK; }
    if (net.wake_tx != PAL_INVALID_SOCK) { pal_close_sock(net.wake_tx); net.wake_tx = PAL_INVALID_SOCK; }
}

void pal_net_leave_to_menu(void)
{
    if (!net.lobby_enabled) return;
    net_lock_init();
    net_lock();
    const bool active = (net.role != 0 || net.running || net.attached || net.thread_running);
    if (net.role == 1 && net.running) {
        for (int i = 0; i < PAL_CAPACITY; ++i) {
            if (net.peers[i].used && net.peers[i].handshake_done) {
                (void)send_frame_peer(&net.peers[i], OP_HOST_CLOSED, NULL, 0);
            }
        }
        cn_flush_host_close_locked();
    }
    net_unlock();
    if (active) {
        pal_store_delete_no_notify(LOBBY_DIR "/accept");
        pal_net_stop_session();
        pal_store_delete_no_notify(SESSION_DIR "/peer-connected");
        pal_store_delete_no_notify(SESSION_DIR "/p1.location");
        pal_store_delete_no_notify(SESSION_DIR "/xbox.pause");
        pal_store_delete_no_notify(SESSION_DIR "/xbox.start");
        pal_store_delete_no_notify(SESSION_DIR "/xbox.leave");
        lobby_write_idle_profile();
        lobby_write_view("Co-op", false);
    }
}

bool pal_net_is_active(void) { return net.running; }
int pal_net_role(void) { return net.role; }
int pal_net_seat(void) { return net.seat; }

void pal_net_admit_guest(void)
{
    net_lock();
    if (net.role == 2 && net.guest_holding_profile) {
        net.guest_holding_profile = false;
        net.guest_send_ready = true;
        wake_signal();
    }
    net_unlock();
}

bool pal_net_kick_player(uint8_t seat)
{
    if (seat < 2 || seat > PAL_CAPACITY) return false;
    net_lock_init();
    net_lock();
    bool kicked = false;
    if (net.running && net.role == 1) {
        for (int i = 0; i < PAL_CAPACITY; ++i) {
            PeerConn *p = &net.peers[i];
            if (!p->used || p->seat != seat) continue;
            uint8_t code = 1; /* 1 = kicked by host */
            (void)send_frame_peer(p, OP_HOST_CLOSED, &code, 1);
            if (p->via_coopnet && net.cn_client) {
                CnSendCtx sctx = {net.cn_client, p->cn_peer_id};
                pal_cn_stream_tick(&p->cn_stream, cn_send_cb, &sctx, pal_monotonic_ms());
            }
            host_drop_peer_locked(p);
            if (net.cn_client) net.room_desc_dirty = true;
            wake_signal();
            kicked = true;
            break;
        }
    }
    net_unlock();
    return kicked;
}

bool pal_net_select_color(uint8_t color)
{
    if (color < 1 || color > PAL_COLOR_COUNT) return false;
    net_lock();
    bool ok = false;
    if (net.running && net.role == 1) {
        unsigned mask = colors_available_mask(net.color_lease_id, 1);
        if (mask & (1u << (color - 1))) {
            host_colors_select(1, 1, color);
            publish_roster_and_colors_locked();
            wake_signal();
            ok = true;
        }
    } else if (net.running && net.role == 2 && net.guest_colors_received) {
        unsigned mask = colors_available_mask(net.guest_colors, net.seat);
        if (mask & (1u << (color - 1))) {
            net.guest_color_result_valid = false;
            net.guest_color_want = color;
            wake_signal();
            ok = true;
        }
    }
    net_unlock();
    return ok;
}

void pal_net_set_player_name(const char *name)
{
    net_lock();
    normalize_name(name, net.nickname);
    if (net.running && net.role == 1) {
        snprintf(net.seat_names[0], PAL_NAME_LIMIT + 1, "%s", net.nickname);
        if (!net.configured_lobby_name[0]) {
            snprintf(net.lobby_name, sizeof net.lobby_name, "%s",
                     net.nickname[0] ? net.nickname : "Cat in the Hat");
            if (net.cn_client) net.room_name_dirty = true;
        }
        publish_roster_and_colors_locked();
        wake_signal();
    } else if (net.running && net.role == 2) {
        net.guest_name_dirty = true;
        wake_signal();
    }
    net_unlock();
}

uint8_t pal_net_active_player_count(void)
{
    net_lock_init();
    net_lock();
    uint8_t count = 0;
    if (net.role == 1) {
        count = 1;
        for (int i = 1; i < PAL_CAPACITY; ++i)
            if (net.seat_gen[i]) count++;
    }
    net_unlock();
    return count;
}

void pal_net_get_lobby_settings(PalLobbySettings *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    net_lock_init();
    net_lock();
    init_config_dir();
    if (net.configured_lobby_name[0])
        snprintf(out->lobby_name, sizeof out->lobby_name, "%s", net.configured_lobby_name);
    else if (net.role == 1 && net.lobby_name[0])
        snprintf(out->lobby_name, sizeof out->lobby_name, "%.48s", net.lobby_name);
    else if (net.nickname[0])
        snprintf(out->lobby_name, sizeof out->lobby_name, "%s", net.nickname);
    else
        snprintf(out->lobby_name, sizeof out->lobby_name, "Cat in the Hat");
    snprintf(out->password, sizeof out->password, "%s", net.lobby_password);
    uint8_t mp = net.max_players;
    if (mp < 2) mp = 2;
    if (mp > PAL_CAPACITY) mp = PAL_CAPACITY;
    out->max_players = mp;
    out->is_public = net.public_lobby;
    out->online_enabled = net.host_online_enabled;
    net_unlock();
}

void pal_net_apply_lobby_settings(const PalLobbySettings *in)
{
    if (!in) return;
    net_lock_init();
    net_lock();
    init_config_dir();
    char clean_name[49];
    cn_sanitize_room_text(in->lobby_name, clean_name, 48,
                          net.nickname[0] ? net.nickname : "Cat in the Hat");
    snprintf(net.configured_lobby_name, sizeof net.configured_lobby_name, "%s", clean_name);
    snprintf(net.lobby_password, sizeof net.lobby_password, "%s", in->password);
    uint8_t mp = in->max_players;
    if (mp < 2) mp = 2;
    if (mp > PAL_CAPACITY) mp = PAL_CAPACITY;
    if (net.role == 1) {
        uint8_t active = 1;
        for (int i = 1; i < PAL_CAPACITY; ++i)
            if (net.seat_gen[i]) active++;
        if (mp < active) mp = active;
    }
    net.max_players = mp;
    net.public_lobby = in->is_public;
    net.host_online_enabled = in->online_enabled;
    save_online_config();
    if (net.role == 1) {
        snprintf(net.lobby_name, sizeof net.lobby_name, "%s", clean_name);
        if (net.cn_client) {
            net.room_settings_dirty = true;
            net.room_name_dirty = true;
            net.room_desc_dirty = true;
        }
        wake_signal();
    }
    net_unlock();
}

unsigned pal_net_browser_count(void)
{
    net_lock_init();
    net_lock();
    unsigned c = net.server_count > 0 ? (unsigned)net.server_count : 0u;
    net_unlock();
    return c;
}

bool pal_net_browser_get(unsigned index, PalBrowserEntry *out)
{
    if (!out) return false;
    memset(out, 0, sizeof *out);
    net_lock_init();
    net_lock();
    bool ok = ((int)index < net.server_count);
    if (ok) {
        const DiscoveredServer *ds = &net.servers[index];
        snprintf(out->name, sizeof out->name, "%.63s", ds->name);
        snprintf(out->room_code, sizeof out->room_code, "%s", ds->room_code);
        snprintf(out->address, sizeof out->address, "%.63s", ds->address);
        snprintf(out->description, sizeof out->description, "%s", ds->description);
        out->port = ds->port;
        out->players = ds->players;
        out->capacity = ds->capacity ? ds->capacity : PAL_CAPACITY;
        out->is_online = ds->is_coopnet;
        out->has_password = ds->has_password;
    }
    net_unlock();
    return ok;
}

bool pal_net_browser_busy(void)
{
    net_lock_init();
    return net.browser_busy;
}

const char *pal_net_browser_status(void)
{
    net_lock_init();
    return net.browser_status[0] ? net.browser_status : (net.online_coop_accepted ? "Click Refresh to search" : "LAN only (enable Online below)");
}

void pal_net_browser_refresh(void)
{
    net_lock_init();
    lobby_run_discovery();
}

int pal_net_last_join_error(void)
{
    net_lock_init();
    return net.last_join_error;
}

void pal_net_clear_join_error(void)
{
    net_lock_init();
    net.last_join_error = PAL_JOIN_ERR_NONE;
}

bool pal_net_browser_join(unsigned raw_index, const char *password)
{
    net_lock_init();
    init_config_dir();
    net.last_join_error = PAL_JOIN_ERR_FAILED;
    if ((int)raw_index >= net.server_count) return false;
    DiscoveredServer ds = net.servers[raw_index];
    if (ds.is_coopnet) {
        if (!net.online_coop_accepted) {
            snprintf(net.browser_status, sizeof net.browser_status, "Enable Online Co-op first");
            return false;
        }
        lobby_write_view("Joining room...", false);
        net.record_join_history = false;
        if (!pal_net_start_guest_room_ex(ds.room_code, net.nickname, true, password)) {
            lobby_write_view("Could not join room", false);
            return false;
        }
        return true;
    }
    lobby_write_view("Joining...", false);
    net.record_join_history = true;
    if (!pal_net_start_guest_ex(ds.address, ds.port, net.nickname, true, password)) {
        net.record_join_history = false;
        lobby_write_view("Could not join", false);
        return false;
    }
    return true;
}

bool pal_net_connect_direct(const char *code_or_addr, const char *password)
{
    net_lock_init();
    init_config_dir();
    net.last_join_error = PAL_JOIN_ERR_FAILED;
    if (!code_or_addr || !code_or_addr[0]) return false;
    if (cn_is_room_code(code_or_addr)) {
        if (!net.online_coop_accepted) return false;
        lobby_write_view("Joining room...", false);
        net.record_join_history = false;
        if (!pal_net_start_guest_room_ex(code_or_addr, net.nickname, true, password)) {
            lobby_write_view("Could not join room", false);
            return false;
        }
        return true;
    }
    char host[PAL_ADDR_MAX];
    uint16_t port = PAL_NET_DEFAULT_PORT;
    if (!parse_address_port(code_or_addr, host, &port)) return false;
    lobby_write_view("Joining...", false);
    net.record_join_history = true;
    if (!pal_net_start_guest_ex(host, port, net.nickname, true, password)) {
        net.record_join_history = false;
        lobby_write_view("Could not join", false);
        return false;
    }
    return true;
}

bool pal_net_take_host_disconnect(char *reason, size_t cap)
{
    net_lock_init();
    net_lock();
    bool pending = net.host_disconnect_pending;
    if (pending) {
        net.host_disconnect_pending = false;
        if (reason && cap)
            snprintf(reason, cap, "%s", net.host_disconnect_reason);
    }
    net_unlock();
    return pending;
}

void pal_net_local_name(char *out, size_t cap)
{
    if (!out || !cap) return;
    net_lock_init();
    net_lock();
    snprintf(out, cap, "%s", net.nickname);
    net_unlock();
}

unsigned pal_net_list_players(char names[][25], unsigned max_entries)
{
    if (!names || max_entries == 0) return 0;
    net_lock_init();
    net_lock();
    unsigned out = 0;
    if (net.role == 1 || net.role == 2) {
        for (int i = 0; i < PAL_CAPACITY && out < max_entries; ++i) {
            if (!net.seat_gen[i]) continue;
            if (net.seat_names[i][0])
                snprintf(names[out], 25, "%s", net.seat_names[i]);
            else if (i == 0 && net.role == 1 && net.nickname[0])
                snprintf(names[out], 25, "%s", net.nickname);
            else if (i == 0)
                snprintf(names[out], 25, "Host");
            else
                snprintf(names[out], 25, "Player %d", i + 1);
            ++out;
        }
    }
    net_unlock();
    return out;
}

unsigned pal_net_list_lobby_players(PalLobbyPlayer *out, unsigned max_entries)
{
    if (!out || max_entries == 0) return 0;
    net_lock_init();
    net_lock();
    unsigned n = 0;
    if (net.role == 1 || net.role == 2) {
        for (int i = 0; i < PAL_CAPACITY && n < max_entries; ++i) {
            if (!net.seat_gen[i]) continue;
            PalLobbyPlayer *p = &out[n];
            memset(p, 0, sizeof *p);
            p->seat = (uint8_t)(i + 1);
            p->is_host = (i == 0);
            p->is_local = (net.role == 1 && i == 0) || (net.role == 2 && net.seat == i + 1);
            if (net.seat_names[i][0])
                snprintf(p->name, sizeof p->name, "%s", net.seat_names[i]);
            else if (p->is_local && net.nickname[0])
                snprintf(p->name, sizeof p->name, "%s", net.nickname);
            else if (i == 0)
                snprintf(p->name, sizeof p->name, "Host");
            else
                snprintf(p->name, sizeof p->name, "Player %d", i + 1);
            uint8_t col = 0;
            if (net.role == 1)
                col = net.color_lease_id[i];
            else if (net.guest_colors_received)
                col = net.guest_colors[i];
            if (!col && p->is_local)
                col = net.preferred_color ? net.preferred_color : net.menu_color;
            p->color = (col <= PAL_COLOR_COUNT) ? col : 0;
            ++n;
        }
    }
    net_unlock();
    return n;
}

bool pal_net_get_connected_lobby_name(char *out, size_t cap)
{
    if (!out || cap == 0) return false;
    out[0] = '\0';
    net_lock_init();
    net_lock();
    if (net.lobby_name[0])
        snprintf(out, cap, "%s", net.lobby_name);
    bool ok = (out[0] != '\0');
    net_unlock();
    return ok;
}

uint8_t pal_net_local_color(void)
{
    net_lock_init();
    net_lock();
    uint8_t col = 0;
    if (net.role == 1) {
        col = net.color_lease_id[0];
        if (!col) col = net.menu_color ? net.menu_color : 1;
    } else if (net.role == 2) {
        if (net.guest_colors_received && net.seat >= 1 && net.seat <= PAL_CAPACITY)
            col = net.guest_colors[net.seat - 1];
        if (!col) col = net.preferred_color ? net.preferred_color : (net.menu_color ? net.menu_color : 1);
    } else {
        col = net.menu_color ? net.menu_color : 1;
    }
    net_unlock();
    return (col <= PAL_COLOR_COUNT) ? col : 1;
}

#else
bool pal_net_lobby_ensure(void) { return false; }
void pal_net_lobby_tick(void) {}
void pal_net_shutdown(void) {}
bool pal_net_start_host(const char *lobby_name, uint16_t port, uint16_t discovery_port,
                        const char *player_name, uint8_t preferred_color, uint16_t *bound_port,
                        uint16_t *bound_discovery_port)
{
    (void)lobby_name; (void)port; (void)discovery_port; (void)player_name;
    (void)preferred_color; (void)bound_port; (void)bound_discovery_port;
    return false;
}
bool pal_net_start_guest(const char *address, uint16_t port, const char *player_name,
                         bool hold_for_profile)
{
    (void)address; (void)port; (void)player_name; (void)hold_for_profile;
    return false;
}
bool pal_net_start_guest_ex(const char *address, uint16_t port, const char *player_name,
                            bool hold_for_profile, const char *password)
{
    (void)address; (void)port; (void)player_name; (void)hold_for_profile; (void)password;
    return false;
}
bool pal_net_start_guest_room(const char *room_code, const char *player_name,
                              bool hold_for_profile)
{
    (void)room_code; (void)player_name; (void)hold_for_profile;
    return false;
}
bool pal_net_start_guest_room_ex(const char *room_code, const char *player_name,
                                 bool hold_for_profile, const char *password)
{
    (void)room_code; (void)player_name; (void)hold_for_profile; (void)password;
    return false;
}
void pal_net_get_lobby_settings(PalLobbySettings *out) { if (out) memset(out, 0, sizeof *out); }
void pal_net_apply_lobby_settings(const PalLobbySettings *in) { (void)in; }
uint8_t pal_net_active_player_count(void) { return 0; }
unsigned pal_net_list_players(char names[][25], unsigned max_entries) { (void)names; (void)max_entries; return 0; }
unsigned pal_net_list_lobby_players(PalLobbyPlayer *out, unsigned max_entries) { (void)out; (void)max_entries; return 0; }
bool pal_net_get_connected_lobby_name(char *out, size_t cap) { if (out && cap) out[0] = '\0'; return false; }
uint8_t pal_net_local_color(void) { return 1; }
unsigned pal_net_browser_count(void) { return 0; }
bool pal_net_browser_get(unsigned index, PalBrowserEntry *out) { (void)index; (void)out; return false; }
bool pal_net_browser_busy(void) { return false; }
const char *pal_net_browser_status(void) { return ""; }
void pal_net_browser_refresh(void) {}
bool pal_net_browser_join(unsigned raw_index, const char *password) { (void)raw_index; (void)password; return false; }
bool pal_net_connect_direct(const char *code_or_addr, const char *password) { (void)code_or_addr; (void)password; return false; }
int pal_net_last_join_error(void) { return PAL_JOIN_ERR_FAILED; }
void pal_net_clear_join_error(void) {}
bool pal_net_get_room_code(char *out, size_t cap) { if (out && cap) out[0] = '\0'; return false; }
bool pal_net_online_accepted(void) { return false; }
void pal_net_set_online_accepted(bool accepted) { (void)accepted; }
bool pal_net_public_lobby(void) { return true; }
void pal_net_set_public_lobby(bool is_public) { (void)is_public; }
bool pal_net_censor_code(void) { return false; }
void pal_net_set_censor_code(bool censor) { (void)censor; }
bool pal_net_host_online_enabled(void) { return false; }
void pal_net_set_host_online_enabled(bool enabled) { (void)enabled; }
bool pal_net_copy_to_clipboard(const char *text) { (void)text; return false; }
bool pal_net_is_room_code_text(const char *s) { (void)s; return false; }
void pal_net_stop_session(void) {}
bool pal_net_is_active(void) { return false; }
int pal_net_role(void) { return 0; }
int pal_net_seat(void) { return 0; }
void pal_net_admit_guest(void) {}
bool pal_net_kick_player(uint8_t seat) { (void)seat; return false; }
bool pal_net_select_color(uint8_t color) { (void)color; return false; }
void pal_net_set_player_name(const char *name) { (void)name; }
#endif
