#pragma once

/*
 * Target-neutral Guest Memory & Engine Struct ABI shared by Xbox (PAL/NTSC)
 * and PS2 (PAL/NTSC) CITH recompilations.
 *
 * Both console builds of The Cat in the Hat share identical in-memory layouts
 * for Menu, MenuItem, STRING_Format (DisplayTextStyle), ComboData, and Hub
 * state machines. Isolating guest RAM reads/writes behind CithGuestMem lets
 * shared C modules run identically on top of either DirectXbox or PS2 RDRAM.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CithGuestMem {
    uint8_t *base;      /* Host pointer to guest RAM base (RDRAM on PS2, virtual base on Xbox) */
    uint32_t mask;      /* Address wrap mask (PS2_RAM_MASK = 0x01FFFFFF, or 0xFFFFFFFF if direct) */
    uint32_t valid_min; /* Minimum valid guest VA (e.g. 0x00100000 on PS2, 0x00010000 on Xbox) */
    uint32_t valid_max; /* Exclusive upper bound of guest RAM */
} CithGuestMem;

static inline bool cith_mem_valid(const CithGuestMem *m, uint32_t va, uint32_t size)
{
    if (!m || !m->base || va < m->valid_min)
        return false;
    const uint32_t off = va & m->mask;
    return off <= m->valid_max && size <= (m->valid_max - off);
}

static inline uint8_t *cith_mem_ptr(const CithGuestMem *m, uint32_t va)
{
    return m->base + (va & m->mask);
}

static inline uint8_t cith_mem_r8(const CithGuestMem *m, uint32_t va)
{
    return cith_mem_valid(m, va, 1u) ? *cith_mem_ptr(m, va) : 0u;
}

static inline uint16_t cith_mem_r16(const CithGuestMem *m, uint32_t va)
{
    uint16_t v = 0u;
    if (cith_mem_valid(m, va, 2u))
        memcpy(&v, cith_mem_ptr(m, va), 2u);
    return v;
}

static inline uint32_t cith_mem_r32(const CithGuestMem *m, uint32_t va)
{
    uint32_t v = 0u;
    if (cith_mem_valid(m, va, 4u))
        memcpy(&v, cith_mem_ptr(m, va), 4u);
    return v;
}

static inline float cith_mem_rf32(const CithGuestMem *m, uint32_t va)
{
    float v = 0.0f;
    if (cith_mem_valid(m, va, 4u))
        memcpy(&v, cith_mem_ptr(m, va), 4u);
    return v;
}

static inline void cith_mem_w8(const CithGuestMem *m, uint32_t va, uint8_t v)
{
    if (cith_mem_valid(m, va, 1u))
        *cith_mem_ptr(m, va) = v;
}

static inline void cith_mem_w16(const CithGuestMem *m, uint32_t va, uint16_t v)
{
    if (cith_mem_valid(m, va, 2u))
        memcpy(cith_mem_ptr(m, va), &v, 2u);
}

static inline void cith_mem_w32(const CithGuestMem *m, uint32_t va, uint32_t v)
{
    if (cith_mem_valid(m, va, 4u))
        memcpy(cith_mem_ptr(m, va), &v, 4u);
}

static inline size_t cith_mem_read_cstr(const CithGuestMem *m, uint32_t va, char *out, size_t cap)
{
    if (!out || cap == 0u)
        return 0u;
    out[0] = '\0';
    if (!cith_mem_valid(m, va, 1u))
        return 0u;
    size_t n = 0u;
    while (n + 1u < cap && cith_mem_valid(m, va + (uint32_t)n, 1u)) {
        const char ch = (char)(*cith_mem_ptr(m, va + (uint32_t)n));
        if (ch == '\0')
            break;
        out[n++] = ch;
    }
    out[n] = '\0';
    return n;
}

/* ---- Byte-for-byte identical Xbox & PS2 game engine structs ---- */

enum {
    CITH_MENU_STRUCT_SIZE    = 0x34u,
    CITH_MENU_ITEM_SIZE      = 0x10u,
    CITH_TEXT_STYLE_SIZE     = 0x28u,

    CITH_MENU_ACT_OPEN_CHILD = 0u,
    CITH_MENU_ACT_RETURN     = 1u,
    CITH_MENU_ACT_SLIDER     = 2u,
    CITH_MENU_ACT_COMBO      = 3u,
    CITH_MENU_ACT_CALLBACK   = 4u,

    CITH_MENU_STATE_IDLE     = 1u,
    CITH_MENU_STATE_ACTIVE   = 2u,
    CITH_MENU_STATE_CLOSING  = 3u,

    CITH_FONT_BMPFONT        = 1u,
    CITH_FONT_FLAG_SCALED    = 8u,
    CITH_FONT_FLAG_SHADOW    = 32u,

    /* Shared House (Hub) state machine values (identical on Xbox & PS2) */
    CITH_HOUSE_STATE_CHOOSE_PORTAL   = 0xAu,
    CITH_HOUSE_STATE_OPENING_CONFIRM = 0xCu,
    CITH_HOUSE_STATE_CONFIRM_PORTAL  = 0xDu
};

/* Offsets inside guest Menu (0x34 bytes) */
enum {
    CITH_MENU_OFF_ITEMS    = 0x00u, /* uint32_t ptr to CithMenuRow[] */
    CITH_MENU_OFF_COUNT    = 0x04u, /* uint8_t item count */
    CITH_MENU_OFF_SELECTED = 0x06u, /* uint16_t selected row */
    CITH_MENU_OFF_STATE    = 0x14u, /* uint32_t state (1/2 = interactive) */
    CITH_MENU_OFF_NEXT     = 0x2Cu, /* uint32_t next menu ptr */
    CITH_MENU_OFF_PARENT   = 0x30u  /* uint32_t parent menu ptr */
};

/* Offsets inside guest MenuItem / GuestMenuRow (0x10 bytes) */
enum {
    CITH_ITEM_OFF_ACTION = 0x00u, /* uint32_t action type (0..4) */
    CITH_ITEM_OFF_FLAGS  = 0x04u, /* uint32_t hidden/inaccessible flags (2 or 3 = disabled) */
    CITH_ITEM_OFF_TEXT   = 0x08u, /* uint32_t caption c-string ptr */
    CITH_ITEM_OFF_TARGET = 0x0Cu  /* uint32_t child menu / slider val / combo ptr / callback */
};

/* Offsets inside guest STRING_Format / DisplayTextStyle (0x28 bytes) */
enum {
    CITH_STYLE_OFF_X     = 0x00u, /* int16_t x */
    CITH_STYLE_OFF_Y     = 0x02u, /* int16_t y (TOP edge of rendered glyph!) */
    CITH_STYLE_OFF_FLAGS = 0x04u, /* uint16_t flags (bit 3 = scaled, bit 5 = shadow) */
    CITH_STYLE_OFF_SCALE = 0x08u, /* float scale */
    CITH_STYLE_OFF_FONT  = 0x24u  /* uint8_t font index (1 = BMPFONT) */
};

/* Target-specific BMPFONT glyph table geometry (Xbox=20/16, PS2=10/8) */
typedef struct CithFontMetricsCfg {
    uint32_t font_table_va; /* Base VA of FONT_FontStyle array */
    uint32_t font_stride;   /* Bytes between font styles (0x1408 Xbox, 0x0A08 PS2) */
    uint32_t glyph_stride;  /* Bytes per glyph entry (20 Xbox, 10 PS2) */
    uint32_t advance_off;   /* Offset of advance byte inside glyph entry (16 Xbox, 8 PS2) */
} CithFontMetricsCfg;

#ifdef __cplusplus
}
#endif
