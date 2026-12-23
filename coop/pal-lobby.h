#ifndef CITH_PAL_LOBBY_H
#define CITH_PAL_LOBBY_H

#include <stdbool.h>

enum PalLobbyAction { PAL_LOBBY_HOST, PAL_LOBBY_REFRESH, PAL_LOBBY_DIRECT, PAL_LOBBY_JOIN };

bool pal_lobby_available(void);
bool pal_lobby_has_session(void);
void pal_lobby_on_frontend_menu(void);
/* Returns the new role once; subsequent calls return zero. */
int pal_lobby_poll_session(void);
void pal_session_poll_attachment(void);
void pal_session_publish_start(unsigned mode);
bool pal_session_guest_frontend_entering(void);
unsigned pal_session_guest_start_mode(void);
void pal_lobby_action(enum PalLobbyAction action, unsigned index);
bool pal_lobby_request(const char *command, const char *optimistic_status);
const char *pal_lobby_status(void);
const char *pal_lobby_server(unsigned index);

#endif
