#include "pal-join-view.h"
#include "pal-menu-paint.h"

#include <string.h>

typedef struct { float x, y, w, h; } Box;
typedef struct { float x, y; } Point;

/* A row has three frames, a two-layer star and a cross. */
enum { PANEL_VERTICES = 72 + PAL_JOIN_RECENTS * (36 + 60 + 12) };
typedef struct { PalMenuVertex points[PANEL_VERTICES]; unsigned count; } Panel;

enum { ROW_STEP = 26, ROW_ACTIONS = 3 };

static const Box modal = {58, 40, 524, 396};
static const Box controls[] = {
    [PAL_JOIN_FIELD] = {78, 110, 336, 32},
    [PAL_JOIN_COMMIT] = {423, 110, 69, 32},
    [PAL_JOIN_BACK] = {500, 110, 62, 32},
    [PAL_JOIN_OPTIN] = {78, 166, 484, 24},
};
static const Box recent_controls[ROW_ACTIONS] = {
    {78, 209, 412, 24}, {497, 209, 30, 24}, {531, 209, 31, 24},
};

static const uint32_t accent = 0xFFDAB667, focus_fill = 0xFF463A37, line = 0xFF6F6267;
static const uint32_t field_fill = 0xFF28262C, button_fill = 0xFF312B36, panel_fill = 0xFF201D24;
static const uint32_t light = 0xFFEEE5D9, subdued = 0xFFA19291;

static unsigned rows(const PalJoinView *view)
{
    return view->count < PAL_JOIN_RECENTS ? view->count : PAL_JOIN_RECENTS;
}

static Box recent_box(unsigned row, unsigned action)
{
    Box b = recent_controls[action];
    b.y += row * ROW_STEP;
    return b;
}

static unsigned recent_id(unsigned row, unsigned action)
{
    return PAL_JOIN_FIRST_RECENT + row * ROW_ACTIONS + action;
}

static bool contains(Box b, float x, float y)
{
    return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h;
}

int pal_join_view_hit(const PalJoinView *view, float x, float y)
{
    for (unsigned i = PAL_JOIN_FIELD; i <= PAL_JOIN_BACK; ++i)
        if (contains(controls[i], x, y)) return (int)i;
    if (view->needs_optin && contains(controls[PAL_JOIN_OPTIN], x, y))
        return PAL_JOIN_OPTIN;
    for (unsigned row = 0; row < rows(view); ++row)
        for (unsigned action = 0; action < ROW_ACTIONS; ++action)
            if (contains(recent_box(row, action), x, y)) return (int)recent_id(row, action);
    return -1;
}

static void solid(Panel *p, Box b, uint32_t color)
{
    pal_menu_paint_rect(p->points + p->count, b.x, b.y, b.w, b.h, color);
    p->count += 6;
}

static void frame(Panel *p, Box b, uint32_t fill, uint32_t border)
{
    solid(p, b, border);
    solid(p, (Box){b.x + 1, b.y + 1, b.w - 2, b.h - 2}, fill);
}

static void triangle(Panel *p, Point a, Point b, Point c, uint32_t color)
{
    p->points[p->count++] = (PalMenuVertex){a.x, a.y, 0.f, 1.f, color};
    p->points[p->count++] = (PalMenuVertex){b.x, b.y, 0.f, 1.f, color};
    p->points[p->count++] = (PalMenuVertex){c.x, c.y, 0.f, 1.f, color};
}

static void star_face(Panel *p, Point center, float scale, uint32_t color)
{
    const Point star[] = {{0,-8}, {2.35f,-2.8f}, {7.6f,-2.5f}, {3.8f,1.3f}, {4.7f,6.45f},
                          {0,4.1f}, {-4.7f,6.45f}, {-3.8f,1.3f}, {-7.6f,-2.5f}, {-2.35f,-2.8f}};
    for (unsigned i = 0; i < 10; ++i) {
        const Point a = star[i], b = star[(i + 1) % 10];
        triangle(p, center, (Point){center.x + a.x * scale, center.y + a.y * scale},
                 (Point){center.x + b.x * scale, center.y + b.y * scale}, color);
    }
}

static void remove_icon(Panel *p, Point c, uint32_t color)
{
    for (int dir = -1; dir <= 1; dir += 2) {
        const Point a = {c.x - 4.7f, c.y - dir * 4.7f}, b = {c.x + 4.7f, c.y + dir * 4.7f};
        const Point top_a = {a.x + .7f, a.y - dir * .7f}, top_b = {b.x + .7f, b.y - dir * .7f};
        const Point bot_a = {a.x - .7f, a.y + dir * .7f}, bot_b = {b.x - .7f, b.y + dir * .7f};
        triangle(p, top_a, top_b, bot_a, color);
        triangle(p, bot_a, top_b, bot_b, color);
    }
}

static unsigned address_length(const char *text)
{
    unsigned n = 0;
    while (n < PAL_JOIN_ADDRESS_MAX && text[n]) ++n;
    return n;
}

static unsigned glyph_width(const char *s) { return pal_menu_paint_width(s, 1); }

static unsigned field_text(const char *text, char *out, unsigned caret, unsigned pixels)
{
    const unsigned n = address_length(text);
    if (caret > n) caret = n;
    unsigned start = 0, end, caret_width = pal_menu_paint_width(text, caret);
    while (start < caret && caret_width > pixels) caret_width -= glyph_width(text + start++);
    unsigned left = pixels;
    for (end = start; end < n; ++end) {
        const unsigned width = glyph_width(text + end);
        if (width > left) break;
        left -= width;
    }
    memcpy(out, text + start, end - start);
    out[end - start] = '\0';
    return caret_width;
}

static void shorten(const char *text, char *out, unsigned pixels, bool keep_end)
{
    const unsigned n = address_length(text);
    if (pal_menu_paint_width(text, n) <= pixels) {
        memcpy(out, text, n);
        out[n] = '\0';
        return;
    }

    const unsigned dots = pal_menu_paint_width("...", 3);
    unsigned left = pixels > dots ? pixels - dots : 0;
    unsigned end = n, start = 0;
    const unsigned right_budget = keep_end ? left / 3 : 0;
    unsigned right = 0;
    while (keep_end && end > 3 && right + glyph_width(text + end - 1) <= right_budget)
        right += glyph_width(text + --end);
    left -= right;
    while (start < end && glyph_width(text + start) <= left) left -= glyph_width(text + start++);
    const unsigned max_prefix = PAL_JOIN_ADDRESS_MAX - 3 - (n - end);
    if (start > max_prefix) start = max_prefix;
    memcpy(out, text, start);
    memcpy(out + start, "...", 3);
    memcpy(out + start + 3, text + end, n - end);
    out[start + 3 + n - end] = '\0';
}

static void row_text(const char *text, int x, int center_y, float scale, bool dim)
{
    pal_menu_paint_text(text, x, center_y - 6 - (int)(scale * 12), scale, dim);
}

static void button_text(const char *text, unsigned id, bool dim)
{
    const Box b = controls[id];
    const float scale = .69f, width = scale * pal_menu_paint_width(text, PAL_JOIN_ADDRESS_MAX);
    row_text(text, (int)(b.x + (b.w - width) / 2), (int)(b.y + b.h / 2), scale, dim);
}

void pal_join_view_draw(const PalJoinView *view)
{
    Panel p;
    p.count = 0;
    const Box field = controls[PAL_JOIN_FIELD];
    const float field_scale = .76f;
    const bool field_active = view->focus == PAL_JOIN_FIELD && !view->busy;
    const bool join_enabled = view->address[0] && !view->busy && (!view->needs_optin || view->optin_checked);
    const bool marked = field_active && view->selected && view->address[0];
    char field_label[PAL_JOIN_ADDRESS_MAX + 1];
    const unsigned caret_px = field_text(view->address, field_label, view->cursor,
                                         (unsigned)((field.w - 20) / field_scale));

    frame(&p, modal, panel_fill, 0xFF9A8874);
    solid(&p, (Box){78, 79, 484, 1}, line);
    solid(&p, (Box){78, 79, 42, 1}, accent);
    frame(&p, field, marked ? 0xFF465974 : field_fill, field_active ? accent : 0xFF98918A);
    if (field_active && !marked)
        solid(&p, (Box){field.x + 10 + field_scale * caret_px, field.y + 7, 1, 18}, light);

    for (unsigned i = PAL_JOIN_COMMIT; i <= PAL_JOIN_BACK; ++i) {
        const bool enabled = i == PAL_JOIN_BACK || join_enabled;
        const bool active = enabled && view->focus == i;
        frame(&p, controls[i], active ? focus_fill : button_fill, active ? accent : line);
    }
    if (view->needs_optin) {
        const Box cb = {controls[PAL_JOIN_OPTIN].x, controls[PAL_JOIN_OPTIN].y + 4.f, 14.f, 14.f};
        frame(&p, cb, field_fill, view->optin_checked ? accent : line);
        if (view->optin_checked)
            solid(&p, (Box){cb.x + 3.f, cb.y + 3.f, 8.f, 8.f}, accent);
    }
    solid(&p, (Box){78, 199, 484, 1}, line);

    for (unsigned row = 0; row < rows(view); ++row) {
        const PalJoinRecent *recent = &view->recent[row];
        for (unsigned action = 0; action < ROW_ACTIONS; ++action) {
            const Box b = recent_box(row, action);
            const bool active = !view->busy && view->focus == recent_id(row, action);
            const uint32_t fill = active ? focus_fill : action ? button_fill : field_fill;
            frame(&p, b, fill, active ? accent : line);
            const Point center = {b.x + b.w / 2, b.y + b.h / 2};
            const uint32_t icon = view->busy ? subdued : light;
            if (action == 1) {
                star_face(&p, center, 1.f, recent->pinned && !view->busy ? accent : icon);
                if (!recent->pinned) star_face(&p, center, .63f, fill);
            } else if (action == 2) remove_icon(&p, center, icon);
        }
    }
    pal_menu_paint_draw(p.points, p.count);

    row_text("Join Online / IP", 78, 63, .93f, false);
    row_text("Room code or server address", 78, 98, .62f, false);
    const bool empty = !field_label[0];
    const char *placeholder = field_active ? "" : "Room code or IP[:port]";
    row_text(empty ? placeholder : field_label, 88, 126, field_scale, empty || view->busy);
    button_text("Join", PAL_JOIN_COMMIT, !join_enabled);
    button_text("Back", PAL_JOIN_BACK, false);
    char label[PAL_JOIN_ADDRESS_MAX + 1];
    if (view->needs_optin) {
        row_text("Online Co-op uses a relay/P2P server; your IP may be visible.", 78, 154, .49f, false);
        row_text("Accept Online Co-op to join by room code (saved)", 100, 177, .52f, false);
    } else if (view->status && *view->status) {
        shorten(view->status, label, (unsigned)(484 / .65f), false);
        row_text(label, 78, 161, .65f, false);
    } else if (view->busy) row_text("Connecting...", 78, 161, .65f, true);
    row_text("Recent Connections", 78, 184, .72f, false);
    if (!rows(view)) row_text("No recent connections", 88, 221, .65f, true);
    for (unsigned row = 0; row < rows(view); ++row) {
        const Box b = recent_box(row, 0);
        const float scale = .68f;
        shorten(view->recent[row].address, label, (unsigned)((b.w - 20) / scale), true);
        row_text(label, (int)b.x + 10, (int)(b.y + b.h / 2), scale, view->busy);
    }
}
