#ifndef CITH_PAL_PLAYER_H
#define CITH_PAL_PLAYER_H

#include <stdbool.h>
#include <stdint.h>

enum { PAL_PLAYER_SEATS = 8 };
enum { PAL_MOUNT_HOOK = 0, PAL_MOUNT_ROCKET = 1 };

typedef struct {
    float center[3], half_width, half_height;
} PalTraversalShell;

typedef struct {
    float matrix[16];
    uint16_t clip, frame;
    float fraction;
} PalPlayerPart;

typedef struct {
    char tag[4];
    uint16_t level, room;
    uint32_t sequence, visible;
    PalPlayerPart parts[3];
    uint64_t stamp;
    float camera[16]; /* Optional stock camera-world suffix; a zero matrix is absent. */
    float mount[16]; /* Optional ridden attachment transform; a zero last element is absent. */
    PalTraversalShell traversal; /* Optional normal flight shell; not a rescue bubble. */
    uint32_t mount_kind; /* Legacy attachment transforms are zipline hooks. */
    uint16_t mount_clip, mount_frame;
    float mount_fraction;
} PalPlayerPose;

bool pal_player_sync_enabled(void);
unsigned pal_player_local_seat(void);
unsigned pal_player_legacy_peer_seat(void);
/* A remote seat's name after pose sampling, or the default Player N. */
const char *pal_player_display_name(unsigned seat);
void pal_player_ready(uint32_t level, uint32_t room);
void pal_player_suspend(void);
/* Call after a same-room placement discontinuity, not during ordinary rail movement. */
void pal_player_mark_teleport(void);
uint16_t pal_player_motion_epoch(void);
bool pal_player_sync(const PalPlayerPose *local, PalPlayerPose *remote);
/* Bit and array index are the actual lobby seat; index 0 is unused. */
unsigned pal_player_sync_all(const PalPlayerPose *local, PalPlayerPose remote[PAL_PLAYER_SEATS + 1]);
bool pal_player_remote_camera(unsigned seat, float world[16]);
void pal_player_trace_remote(unsigned seat, const PalPlayerPose *remote);

#endif
