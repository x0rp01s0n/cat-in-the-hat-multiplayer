#ifndef CITH_PAL_DIALOGUE_H
#define CITH_PAL_DIALOGUE_H

#include <stdbool.h>
#include <stdint.h>

void pal_dialogue_poll(int role, uint32_t level, uint32_t visit, uint32_t attempt, uint64_t now, bool connected);
void pal_dialogue_publish(bool victory_done);
bool pal_dialogue_synced(void);
bool pal_dialogue_host_active(void);
bool pal_dialogue_victory_done(void);
bool pal_dialogue_draw(void (*draw_stock)(void), bool replace_local);
bool pal_dialogue_visible(void);

#ifdef CITH_TARGET_PS2
typedef struct {
    bool visible;
    bool typing;
    bool has_loc_id;
    uint32_t speaker;
    uint32_t page_line;
    uint32_t active_lines;
    uint16_t str_table;
    uint16_t str_index;
    uint16_t text_len;
    uint8_t text[512];
} PalDialogueStockCapture;

typedef struct {
    uint32_t speaker;
    uint16_t str_table;
    uint16_t str_index;
    uint16_t page_index;
    bool has_loc_id;
    const uint8_t *fallback;
    uint16_t fallback_len;
} PalDialogueStockView;

bool pal_dialogue_stock_capture(PalDialogueStockCapture *out);
bool pal_dialogue_stock_local_active(void);
void pal_dialogue_stock_draw(const PalDialogueStockView *view, void (*draw_stock)(void));
#endif

#endif
