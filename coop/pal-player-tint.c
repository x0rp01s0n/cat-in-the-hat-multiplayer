#include "pal-player-tint.h"
#include "pal-gpu-tint.h"
#include "pal-platform.h"
#include "pal-player.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef RGB
#define RGB(r, g, b) { (r) / 255.0f, (g) / 255.0f, (b) / 255.0f, 1.0f }

enum { BODY = 0, ORIGINAL = 1, RED = 9 };

static const PalPlayerTint palette[] = {
    {{0}, {0}},                             /* Original textures */
    {RGB( 40, 108, 222), RGB( 65, 149, 255)}, /* Blue */
    {RGB( 25, 139,  74), RGB( 68, 207,  96)}, /* Green */
    {RGB(242, 112,  20), RGB(255, 207,  54)}, /* Orange */
    {RGB(135,  72, 204), RGB(182, 119, 244)}, /* Violet */
    {RGB( 69, 190, 228), RGB(135, 244, 255)}, /* Cyan */
    {RGB(242,  58, 158), RGB(255, 117, 214)}, /* Magenta */
    {RGB(168, 180, 192), RGB(225, 233, 240)}, /* Silver white */
    {RGB(178,  28,  40), RGB(255,  70,  72)}, /* Red */
};

#undef RGB

_Static_assert(sizeof palette / sizeof palette[0] == PAL_CAT_COLORS, "PAL Cat palette");

PalPlayerTint pal_player_tint(unsigned color, unsigned part)
{
    if (color == 0 || color > sizeof palette / sizeof palette[0] || part > 2)
        return (PalPlayerTint){0};

    PalPlayerTint tint = palette[color - 1];
    if (part != BODY) {
        for (unsigned i = 0; i < 4; ++i)
            tint.fur[i] = 0;
        if (color == RED)
            tint.accent[0] = tint.accent[1] = tint.accent[2] = 20.f / 255.f;
    }
    return tint;
}

unsigned pal_player_material_mask(unsigned color, unsigned part, unsigned section)
{
    if (color <= ORIGINAL || color > PAL_CAT_COLORS) return 0;
    /* Section 0 of THECAT is the original face atlas, including its dark texels. */
    if (part == BODY)
        return section == 1 || section == 2 ? PAL_MATERIAL_FUR | PAL_MATERIAL_ACCENT : 0;
    if ((part == 1 || part == 2) && section == 0)
        return color == RED ? PAL_MATERIAL_BLACK_ACCENT : PAL_MATERIAL_ACCENT;
    return 0;
}

unsigned pal_player_color(unsigned seat)
{
    static unsigned colors[PAL_PLAYER_SEATS];
    static uint64_t next_read;
    static uint32_t session_epoch;
    if (session_epoch != pal_session_epoch()) {
        session_epoch = pal_session_epoch();
        memset(colors, 0, sizeof colors);
        next_read = 0;
    }
    if (!seat || seat > PAL_PLAYER_SEATS) return 0;
    const uint64_t now = pal_monotonic_ms();
    if (now >= next_read) {
        const char *dir = getenv("CITH_SESSION_DIR");
        if (dir && *dir) {
            next_read = now + 150;
            char path[PATH_MAX];
            const int n = snprintf(path, sizeof path, "%s/xbox.colors", dir);
            PalFile *file = n > 0 && n < (int)sizeof path ? pal_fopen(path, "r") : NULL;
            if (file) {
                for (unsigned i = 0, color; i < PAL_PLAYER_SEATS && pal_fscanf(file, "%u", &color) == 1; ++i)
                    colors[i] = color <= PAL_CAT_COLORS ? color : 0;
                pal_fclose(file);
            }
        }
    }
    return colors[seat - 1] ? colors[seat - 1] : seat;
}
