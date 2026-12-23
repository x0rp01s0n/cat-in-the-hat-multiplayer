#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#endif
#include "pal-dialogue.h"
#include "pal-boss.h"
#include "pal-env.h"
#ifndef CITH_TARGET_PS2
#include "hle.h"
#endif
#include "pal-platform.h"
#ifndef CITH_TARGET_PS2
#include "recomp_types_simd.h"
#endif

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

enum {
    HOST = 1, GUEST = 2, VISIBLE = 2, TYPING = 1, LAST_SPEAKER = 6,
    PAGE_LIMIT = 512, XDL2_TEXT_LIMIT = 504,
    VICTORY_DONE = 1, HAS_LOC_ID = 2,
    STR_TABLE_MAX = 8, STR_ENTRY_MAX = 8192, LOC_TEXT_MAX = 4096,
#ifndef CITH_TARGET_PS2
    STR_TABLE_COUNT = CITH_VA_00262BC0, STR_TABLES = CITH_VA_0030DE00, STR_TABLE_STRIDE = 0xC,
    COMMS_STATE = CITH_VA_002C4C00, ACTIVE_TEXT = CITH_VA_002C4C30, ACTIVE_LENGTH = CITH_VA_002C4C34,
    ACTIVE_LINES = CITH_VA_002C4C38, SPEAKER = CITH_VA_002C4C3C,
    PAGE_STYLE = CITH_VA_002C4AC0, PAGE_CHOICE = CITH_VA_002C4AC4, PAGE_OFFSET = CITH_VA_002C4AC8, PAGE_LINE = CITH_VA_002C4ACC,
    PAGE_REVEAL = CITH_VA_002C4AD0, PAGE_TEXT = CITH_VA_002C4AE4,
    PANEL = CITH_VA_002C4B80, PANEL_SIZE = 0x7C, PANEL_Y = CITH_VA_002C4BF0, PANEL_SETUP_RETURN = CITH_VA_000790AA,
    FONT_STYLE = CITH_VA_0024DC6C, FONT_STYLE_SIZE = 40,
    DIALOGUE_FONT_SCALE = CITH_VA_00214F10, DIALOGUE_MARGIN = CITH_VA_002172C8, SPEAKER_LEFT = CITH_VA_0022282C,
#endif
};

typedef struct {
    char tag[4];
    uint32_t visit, attempt;
    uint16_t level;
    uint8_t speaker, flags;
    uint16_t length;
    union {
        struct {
            uint8_t text[PAGE_LIMIT];
            uint8_t padding[2];
        } v1;
        struct {
            uint8_t text[XDL2_TEXT_LIMIT];
            uint16_t str_table, str_index, page_index, host_pages;
            uint8_t padding[2];
        } v2;
    } body;
} DialoguePage;

_Static_assert(sizeof(DialoguePage) == 532, "PAL dialogue wire format");

static DialoguePage sent, received, drawn;
static uint32_t level, visit, attempt;
static int role;
static uint64_t next_read;
static bool visible;
static char path[PATH_MAX], temporary[PATH_MAX];
static uint32_t cached_loc_ptr;
#ifndef CITH_TARGET_PS2
static uint16_t cached_loc_table, cached_loc_index;

void CITH_SUB_0007A900(void);
void CITH_SUB_0007A0F0(void);
void CITH_SUB_0007A180(void);
void CITH_SUB_00136CB0(void);
#endif

static bool dialogue_paths(void)
{
    static uint32_t session_epoch;
    if (session_epoch != pal_session_epoch()) {
        session_epoch = pal_session_epoch();
        path[0] = 0;
        cached_loc_ptr = 0;
    }
    if (path[0]) return true;
    const char *dir = getenv("CITH_SESSION_DIR");
    if (!dir || !*dir || strlen(dir) + sizeof "/xbox.dialogue.tmp" > sizeof path) return false;
    snprintf(path, sizeof path, "%s/xbox.dialogue", dir);
    snprintf(temporary, sizeof temporary, "%s/xbox.dialogue.tmp", dir);
    return true;
}

static bool text_byte(uint8_t c)
{
    return c == '\n' || (c >= ' ' && c != 127);
}

static bool is_v2(const DialoguePage *page)
{
    return !memcmp(page->tag, "XDL2", 4);
}

static bool valid_page(const DialoguePage *page)
{
    const bool v1 = !memcmp(page->tag, "XDL1", 4);
    const bool v2 = !v1 && is_v2(page);
    if ((!v1 && !v2) || page->visit != visit || page->level != level || page->attempt != attempt ||
        page->speaker > LAST_SPEAKER || (!page->length && page->speaker)) return false;
    const uint8_t allowed_flags = (pal_boss_level(level) ? VICTORY_DONE : 0) | (v2 ? HAS_LOC_ID : 0);
    if (page->flags & ~allowed_flags) return false;
    if (v1) {
        if (page->length > PAGE_LIMIT || page->body.v1.padding[0] || page->body.v1.padding[1]) return false;
        for (unsigned i = 0; i < PAGE_LIMIT; ++i)
            if (i < page->length ? !text_byte(page->body.v1.text[i]) : page->body.v1.text[i] != 0) return false;
        return true;
    }
    if (page->length > XDL2_TEXT_LIMIT || page->body.v2.padding[0] || page->body.v2.padding[1]) return false;
    if (page->flags & HAS_LOC_ID) {
        if (!page->length || page->body.v2.str_table >= STR_TABLE_MAX ||
            page->body.v2.str_index >= STR_ENTRY_MAX) return false;
    } else if (page->body.v2.str_table || page->body.v2.str_index ||
               page->body.v2.page_index || page->body.v2.host_pages) {
        return false;
    }
    for (unsigned i = 0; i < XDL2_TEXT_LIMIT; ++i)
        if (i < page->length ? !text_byte(page->body.v2.text[i]) : page->body.v2.text[i] != 0) return false;
    return true;
}

#ifndef CITH_TARGET_PS2
static uint16_t global_dialogue_base(uint32_t entries, uint16_t count)
{
    if (count == 191u) return 178u; /* Xbox PAL (canonical) */
    if (count == 174u) return 161u; /* PS2 PAL */
    if (count == 164u) return 153u; /* Xbox NTSC */
    for (uint16_t i = 0; i < count; ++i) {
        const uint32_t desc = HLE_MEM32(entries + (uint32_t)i * 4u);
        if (desc && HLE_MEM32(desc + 4u) != 0u) return i;
    }
    return 0;
}

static bool to_wire_index(uint16_t table, uint32_t entries, uint16_t count,
                          uint16_t local_index, uint16_t *out_wire_index)
{
    if (local_index >= count || !out_wire_index) return false;
    if (table == 0u) {
        if (count == 191u) {
            *out_wire_index = local_index;
            return true;
        }
        const uint16_t base = global_dialogue_base(entries, count);
        if (base > 0u && local_index >= base && local_index <= base + 10u) {
            *out_wire_index = (uint16_t)(178u + (local_index - base));
            return true;
        }
        return false;
    }
    if (table == 1u && count == 228u) {
        if (local_index < 215u) {
            *out_wire_index = local_index;
            return true;
        }
        *out_wire_index = (uint16_t)(local_index + 41u);
        return true;
    }
    *out_wire_index = local_index;
    return true;
}

static bool from_wire_index(uint16_t table, uint32_t entries, uint16_t count,
                            uint16_t wire_index, uint16_t *out_local_index)
{
    if (!out_local_index) return false;
    if (table == 0u) {
        if (count == 191u) {
            if (wire_index >= count) return false;
            *out_local_index = wire_index;
            return true;
        }
        const uint16_t base = global_dialogue_base(entries, count);
        if (base > 0u && wire_index >= 178u && wire_index <= 188u) {
            const uint16_t mapped = (uint16_t)(base + (wire_index - 178u));
            if (mapped >= count) return false;
            *out_local_index = mapped;
            return true;
        }
        return false;
    }
    if (table == 1u && count == 228u) {
        if (wire_index < 215u) {
            *out_local_index = wire_index;
            return true;
        }
        if (wire_index >= 256u && wire_index < 269u) {
            *out_local_index = (uint16_t)(wire_index - 41u);
            return true;
        }
        return false;
    }
    if (wire_index >= count) return false;
    *out_local_index = wire_index;
    return true;
}

static bool entry_string_va(uint16_t table, uint16_t index, uint32_t *out_va)
{
    const uint32_t table_count = HLE_MEM32(STR_TABLE_COUNT);
    if (!table_count || table_count > STR_TABLE_MAX || table >= table_count) return false;
    const uint32_t base = HLE_MEM32(STR_TABLES + (uint32_t)table * STR_TABLE_STRIDE);
    const uint32_t entries = HLE_MEM32(STR_TABLES + (uint32_t)table * STR_TABLE_STRIDE + 4u);
    if (!base || !entries) return false;
    uint16_t count = 0;
    memcpy(&count, HLE_PTR(base + 0xAu), sizeof count);
    if (count > STR_ENTRY_MAX) return false;
    uint16_t local_index = 0;
    if (!from_wire_index(table, entries, count, index, &local_index)) return false;
    const uint32_t desc = HLE_MEM32(entries + (uint32_t)local_index * 4u);
    if (!desc) return false;
    const uint32_t va = base + HLE_MEM32(desc);
    if (!va) return false;
    *out_va = va;
    return true;
}

static bool find_loc_id(uint32_t active_va, uint16_t *out_table, uint16_t *out_index)
{
    if (!active_va) return false;
    const uint32_t table_count = HLE_MEM32(STR_TABLE_COUNT);
    if (!table_count || table_count > STR_TABLE_MAX) return false;
    uint32_t probe = 0;
    if (cached_loc_ptr == active_va && entry_string_va(cached_loc_table, cached_loc_index, &probe) &&
        probe == active_va) {
        *out_table = cached_loc_table;
        *out_index = cached_loc_index;
        return true;
    }
    for (uint16_t t = 0; t < table_count; ++t) {
        const uint32_t base = HLE_MEM32(STR_TABLES + (uint32_t)t * STR_TABLE_STRIDE);
        const uint32_t entries = HLE_MEM32(STR_TABLES + (uint32_t)t * STR_TABLE_STRIDE + 4u);
        if (!base || !entries) continue;
        uint16_t count = 0;
        memcpy(&count, HLE_PTR(base + 0xAu), sizeof count);
        if (count > STR_ENTRY_MAX) continue;
        for (uint16_t i = 0; i < count; ++i) {
            const uint32_t desc = HLE_MEM32(entries + (uint32_t)i * 4u);
            if (!desc) continue;
            if (base + HLE_MEM32(desc) == active_va) {
                uint16_t wire_index = 0;
                if (!to_wire_index(t, entries, count, i, &wire_index)) return false;
                cached_loc_ptr = active_va;
                cached_loc_table = t;
                cached_loc_index = wire_index;
                *out_table = t;
                *out_index = wire_index;
                return true;
            }
        }
    }
    return false;
}
#endif

void pal_dialogue_poll(int seat, uint32_t current_level, uint32_t current_visit, uint32_t current_attempt,
                       uint64_t now, bool connected)
{
    visible = false;
    if (!seat || (seat == GUEST && !connected) || pal_boss_level(current_level) != (current_attempt != 0) ||
        !dialogue_paths()) current_visit = 0;
    if (role != seat || visit != current_visit || level != current_level || attempt != current_attempt) {
        received = drawn = (DialoguePage){0};
        cached_loc_ptr = 0;
        next_read = 0;
    }
    role = seat;
    visit = current_visit;
    level = current_level;
    attempt = current_attempt;
    if (role != GUEST || !visit || now < next_read) return;
    next_read = now + 25;
    PalFile *file = pal_fopen(path, "rb");
    if (!file) {
        if (errno == ENOENT) received = drawn = (DialoguePage){0};
        return;
    }
    DialoguePage page;
    const bool read = pal_fread(&page, sizeof page, 1, file) == 1 && pal_fgetc(file) == EOF;
    pal_fclose(file);
    if (read && valid_page(&page)) received = page;
}

void pal_dialogue_publish(bool victory_done)
{
    if (role != HOST || !visit) return;
    DialoguePage page = {.tag = {'X','D','L','1'}, .visit = visit, .attempt = attempt, .level = (uint16_t)level,
                         .flags = victory_done ? VICTORY_DONE : 0};
#ifndef CITH_TARGET_PS2
    if (HLE_MEM32(COMMS_STATE) == VISIBLE) {
        const uint32_t speaker = HLE_MEM32(SPEAKER), offset = HLE_MEM32(PAGE_OFFSET);
        const uint32_t start = HLE_MEM32(PAGE_TEXT), size = HLE_MEM32(ACTIVE_LENGTH);
        uint32_t count = HLE_MEM32(PAGE_REVEAL);
        if (count && HLE_MEM32(PAGE_STYLE) == TYPING) --count; /* Stock draws the last glyph separately. */
        uint16_t loc_table = 0, loc_index = 0;
        const bool have_loc = find_loc_id(HLE_MEM32(ACTIVE_TEXT), &loc_table, &loc_index);
        if (start && offset < size && speaker <= LAST_SPEAKER) {
            const uint32_t cap = have_loc ? XDL2_TEXT_LIMIT : PAGE_LIMIT;
            if (count > size - offset) count = size - offset;
            if (count > cap) count = cap;
            const uint8_t *text = HLE_PTR(start);
            uint8_t *dst = have_loc ? page.body.v2.text : page.body.v1.text;
            for (unsigned i = 0; i < count && text[i]; ++i)
                dst[page.length++] = text_byte(text[i]) ? text[i] : ' ';
            if (page.length) {
                page.speaker = speaker;
                if (have_loc) {
                    memcpy(page.tag, "XDL2", 4);
                    page.flags |= HAS_LOC_ID;
                    page.body.v2.str_table = loc_table;
                    page.body.v2.str_index = loc_index;
                    const uint32_t line = HLE_MEM32(PAGE_LINE);
                    const uint32_t lines = HLE_MEM32(ACTIVE_LINES);
                    page.body.v2.page_index = (uint16_t)(line / 3u);
                    page.body.v2.host_pages = (uint16_t)(lines ? (lines + 2u) / 3u : 1u);
                }
            }
        }
        /* Don't flash an empty overlay while the first glyph of the next page is being typed. */
        if (!page.length && sent.visit == visit && sent.level == level && sent.attempt == attempt &&
            (sent.flags & VICTORY_DONE) == (page.flags & VICTORY_DONE)) return;
    }
#else
    PalDialogueStockCapture cap = {0};
    if (pal_dialogue_stock_capture(&cap) && cap.visible) {
        uint32_t count = cap.text_len;
        if (count && cap.typing) --count; /* Stock draws the last glyph separately. */
        const uint32_t limit = cap.has_loc_id ? XDL2_TEXT_LIMIT : PAGE_LIMIT;
        if (count > limit) count = limit;
        if (cap.speaker <= LAST_SPEAKER) {
            uint8_t *dst = cap.has_loc_id ? page.body.v2.text : page.body.v1.text;
            for (unsigned i = 0; i < count && cap.text[i]; ++i)
                dst[page.length++] = text_byte(cap.text[i]) ? cap.text[i] : ' ';
            if (page.length) {
                page.speaker = (uint8_t)cap.speaker;
                if (cap.has_loc_id) {
                    memcpy(page.tag, "XDL2", 4);
                    page.flags |= HAS_LOC_ID;
                    page.body.v2.str_table = cap.str_table;
                    page.body.v2.str_index = cap.str_index;
                    page.body.v2.page_index = (uint16_t)(cap.page_line / 3u);
                    page.body.v2.host_pages = (uint16_t)(cap.active_lines ? (cap.active_lines + 2u) / 3u : 1u);
                }
            }
        }
        /* Don't flash an empty overlay while the first glyph of the next page is being typed. */
        if (!page.length && sent.visit == visit && sent.level == level && sent.attempt == attempt &&
            (sent.flags & VICTORY_DONE) == (page.flags & VICTORY_DONE)) return;
    }
#endif
    if (!memcmp(&page, &sent, sizeof page)) return;
    PalFile *file = pal_fopen(temporary, "wb");
    if (!file) return;
    const bool written = pal_fwrite(&page, sizeof page, 1, file) == 1;
    if (pal_fclose(file) == 0 && written && pal_replace_file(temporary, path)) sent = page;
}

bool pal_dialogue_synced(void)
{
    return role == GUEST && received.visit != 0;
}

bool pal_dialogue_host_active(void)
{
    return role == GUEST && received.visit != 0 && received.length != 0;
}

bool pal_dialogue_victory_done(void)
{
    return pal_dialogue_synced() && (received.flags & VICTORY_DONE);
}

bool pal_dialogue_visible(void)
{
    return visible;
}

#ifndef CITH_TARGET_PS2
static bool resolve_local_page(uint32_t scratch_va, uint32_t *out_active_text, uint32_t *out_active_len,
                               uint32_t *out_active_lines, uint32_t *out_page_text, uint32_t *out_page_offset,
                               uint32_t *out_page_line, uint32_t *out_page_reveal)
{
    if (!is_v2(&received) || !(received.flags & HAS_LOC_ID)) return false;
    uint32_t local_va = 0;
    if (!entry_string_va(received.body.v2.str_table, received.body.v2.str_index, &local_va)) return false;
    const uint8_t *s = HLE_PTR(local_va);
    uint32_t local_len = 0;
    while (local_len < LOC_TEXT_MAX && s[local_len]) ++local_len;
    if (!local_len) return false;

    /* Match stock sub_00079EB0 font style setup so line wrapping uses the guest's exact metrics. */
    *(uint8_t *)HLE_PTR(CITH_VA_0024DC90) = 1;
    uint16_t fflags = 0;
    memcpy(&fflags, HLE_PTR(CITH_VA_0024DC70), sizeof fflags);
    fflags |= 0x1Au;
    memcpy(HLE_PTR(CITH_VA_0024DC70), &fflags, sizeof fflags);
    HLE_MEM32(CITH_VA_0024DC74) = HLE_MEM32(DIALOGUE_FONT_SCALE);
    HLE_MEM32(CITH_VA_0024DC84) = 1;

    const struct recomp_cpu saved = g_cpu;
    const uint32_t w_va = scratch_va, h_va = scratch_va + 4u;
    const uint32_t ptr_va = scratch_va + 8u, len_va = scratch_va + 12u;
    HLE_MEM32(w_va) = 640u;
    HLE_MEM32(h_va) = 480u;
    g_esp -= 12u;
    HLE_MEM32(g_esp) = 0;
    HLE_MEM32(g_esp + 4u) = w_va;
    HLE_MEM32(g_esp + 8u) = h_va;
    CITH_SUB_00136CB0();
    g_cpu = saved;

    const uint32_t screen_w = HLE_MEM32(w_va), screen_h = HLE_MEM32(h_va);
    const uint32_t margin = HLE_MEM32(DIALOGUE_MARGIN);
    uint16_t left = (uint16_t)margin;
    if (received.speaker > 0) memcpy(&left, HLE_PTR(SPEAKER_LEFT), sizeof left);
    const uint16_t top = 0;
    const uint16_t right = (uint16_t)(screen_w > margin ? screen_w - margin : screen_w);
    const uint16_t bottom = (uint16_t)screen_h;
    memcpy(HLE_PTR(CITH_VA_0024DC7C), &left, sizeof left);
    memcpy(HLE_PTR(CITH_VA_0024DC7E), &top, sizeof top);
    memcpy(HLE_PTR(CITH_VA_0024DC80), &right, sizeof right);
    memcpy(HLE_PTR(CITH_VA_0024DC82), &bottom, sizeof bottom);

    HLE_MEM32(ACTIVE_TEXT) = local_va;
    HLE_MEM32(ACTIVE_LENGTH) = local_len;

    g_esp -= 16u;
    HLE_MEM32(g_esp) = 0;
    HLE_MEM32(g_esp + 4u) = local_va;
    HLE_MEM32(g_esp + 8u) = local_len;
    HLE_MEM32(g_esp + 12u) = local_len;
    CITH_SUB_0007A0F0();
    const uint32_t local_lines = g_eax;
    g_cpu = saved;

    if (!local_lines) {
        *out_active_text = local_va;
        *out_active_len = local_len;
        *out_active_lines = 0;
        *out_page_text = local_va;
        *out_page_offset = 0;
        *out_page_line = 0;
        *out_page_reveal = local_len;
        return true;
    }

    HLE_MEM32(ACTIVE_LINES) = local_lines;
    const uint32_t local_pages = (local_lines + 2u) / 3u;
    const uint32_t target_page = received.body.v2.page_index < local_pages
                                     ? received.body.v2.page_index : (local_pages - 1u);
    const uint32_t start_line = target_page * 3u;

    HLE_MEM32(ptr_va) = 0;
    HLE_MEM32(len_va) = 0;
    g_esp -= 16u;
    HLE_MEM32(g_esp) = 0;
    HLE_MEM32(g_esp + 4u) = ptr_va;
    HLE_MEM32(g_esp + 8u) = len_va;
    HLE_MEM32(g_esp + 12u) = start_line;
    CITH_SUB_0007A180();
    const uint32_t start_off = g_eax;
    const uint32_t page_ptr = HLE_MEM32(ptr_va);
    g_cpu = saved;

    uint32_t end_off = local_len;
    if (start_line + 3u < local_lines) {
        HLE_MEM32(ptr_va) = 0;
        HLE_MEM32(len_va) = 0;
        g_esp -= 16u;
        HLE_MEM32(g_esp) = 0;
        HLE_MEM32(g_esp + 4u) = ptr_va;
        HLE_MEM32(g_esp + 8u) = len_va;
        HLE_MEM32(g_esp + 12u) = start_line + 3u;
        CITH_SUB_0007A180();
        const uint32_t next_off = g_eax;
        g_cpu = saved;
        if (next_off > start_off && next_off <= local_len) end_off = next_off;
    }

    if (!page_ptr || end_off <= start_off || end_off > local_len) {
        *out_active_text = local_va;
        *out_active_len = local_len;
        *out_active_lines = local_lines;
        *out_page_text = local_va;
        *out_page_offset = 0;
        *out_page_line = 0;
        *out_page_reveal = local_len;
        return true;
    }

    *out_active_text = local_va;
    *out_active_len = local_len;
    *out_active_lines = local_lines;
    *out_page_text = page_ptr;
    *out_page_offset = start_off;
    *out_page_line = start_line;
    *out_page_reveal = end_off - start_off;
    return true;
}
#endif

bool pal_dialogue_draw(void (*draw_stock)(void), bool replace_local)
{
#ifndef CITH_TARGET_PS2
    const bool local_active = HLE_MEM32(COMMS_STATE) != 0;
#else
    const bool local_active = pal_dialogue_stock_local_active();
#endif
    if (!pal_dialogue_synced() || (local_active && !replace_local)) return false;
    if (!received.length) {
        drawn = (DialoguePage){0};
        return replace_local;
    }
    const uint8_t *fallback = is_v2(&received) ? received.body.v2.text : received.body.v1.text;
#ifndef CITH_TARGET_PS2
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    const uint32_t caller = HLE_MEM32(g_esp);
    const uint32_t text_bytes = (received.length + 4u) & ~3u;
    g_esp -= 4u + text_bytes + 16u;
    const uint32_t text = g_esp + 4u;
    const uint32_t scratch = text + text_bytes;
    HLE_MEM32(g_esp) = caller;
    memset(HLE_PTR(text), 0, text_bytes + 16u);
    memcpy(HLE_PTR(text), fallback, received.length);

    uint32_t fields_addr[] = {
        COMMS_STATE, ACTIVE_TEXT, ACTIVE_LENGTH, ACTIVE_LINES,
        SPEAKER, PAGE_STYLE, PAGE_CHOICE, PAGE_OFFSET, PAGE_LINE,
        PAGE_REVEAL, PAGE_TEXT,
    };
    uint32_t old[sizeof fields_addr / sizeof fields_addr[0]];
    uint8_t style[FONT_STYLE_SIZE], panel[PANEL_SIZE];
    memcpy(style, HLE_PTR(FONT_STYLE), sizeof style);
    memcpy(panel, HLE_PTR(PANEL), sizeof panel);
    for (unsigned i = 0; i < sizeof fields_addr / sizeof fields_addr[0]; ++i)
        old[i] = HLE_MEM32(fields_addr[i]);

    uint32_t active_text = text, active_len = received.length, active_lines = 0;
    uint32_t page_text = text, page_offset = 0, page_line = 0, page_reveal = received.length;
    resolve_local_page(scratch, &active_text, &active_len, &active_lines,
                       &page_text, &page_offset, &page_line, &page_reveal);

    /* Scope the replica to stock's drawing routine. Do not queue a message, run COMMS, or copy a host pointer. */
    const uint32_t values[] = {
        VISIBLE, active_text, active_len, active_lines,
        received.speaker, 0, 0, page_offset, page_line,
        page_reveal, page_text,
    };
    for (unsigned i = 0; i < sizeof fields_addr / sizeof fields_addr[0]; ++i)
        HLE_MEM32(fields_addr[i]) = values[i];

    /* A guest who hasn't opened any COMMS still needs panel geometry for its own viewport. */
    const struct recomp_cpu draw_cpu = g_cpu;
    HLE_MEM32(PANEL_Y) = 0;
    g_esp -= 8;
    HLE_MEM32(g_esp) = PANEL_SETUP_RETURN;
    HLE_ARG(0) = 0x3f800000; /* 1.0f opacity */
    CITH_SUB_0007A900();
    g_cpu = draw_cpu;
    draw_stock();
    for (unsigned i = 0; i < sizeof fields_addr / sizeof fields_addr[0]; ++i)
        HLE_MEM32(fields_addr[i]) = old[i];
    memcpy(HLE_PTR(FONT_STYLE), style, sizeof style);
    memcpy(HLE_PTR(PANEL), panel, sizeof panel);
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
#else
    const PalDialogueStockView view = {
        .speaker = received.speaker,
        .str_table = is_v2(&received) ? received.body.v2.str_table : 0,
        .str_index = is_v2(&received) ? received.body.v2.str_index : 0,
        .page_index = is_v2(&received) ? received.body.v2.page_index : 0,
        .has_loc_id = is_v2(&received) && (received.flags & HAS_LOC_ID) != 0,
        .fallback = fallback,
        .fallback_len = received.length,
    };
    pal_dialogue_stock_draw(&view, draw_stock);
#endif
    visible = true;
    if (memcmp(&received, &drawn, sizeof drawn)) {
        drawn = received;
        const char *trace = PAL_ENV(DIALOGUE_TRACE);
        if (trace && !strcmp(trace, "1")) {
            uint32_t hash = 2166136261u;
            for (unsigned i = 0; i < received.length; ++i) hash = (hash ^ fallback[i]) * 16777619u;
            fprintf(stderr, "coop dialogue: render level=%u visit=%u speaker=%u bytes=%u hash=%08x\n",
                    received.level, received.visit, received.speaker, received.length, hash);
        }
    }
    return true;
}
