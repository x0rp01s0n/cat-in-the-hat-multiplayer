#include "hle.h"
#include "input_bindings.h"
#include "../dialogue_input.h"
#include "../hud_layout.h"
#include "../sound_menu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

HLE_EXPORT(CITH_MenuQueueText);
HLE_EXPORT(CITH_MenuMeasureText);

enum { STACK = 0x3008, RETURN_PC = 0x47d88, STRING = 0x800, FONT = 0x400,
       FRONT_TABLE_VAR = 0x500, PAUSE_TABLE_VAR = 0x504, FONT_METRICS = 0x272f88,
       TEXT_X = 0x24dc6c, TEXT_Y = 0x24dc6e, TEXT_SCALE = 0x24dc74 };
const uint32_t hle_var_CITH_MenuFontIndex = FONT;
const uint32_t hle_var_CITH_FrontendMenuTable = FRONT_TABLE_VAR;
const uint32_t hle_var_CITH_PauseMenuTable = PAUSE_TABLE_VAR;
ptrdiff_t g_xbox_mem_offset;
RECOMP_TLS struct recomp_cpu g_cpu;
RECOMP_TLS int g_hle_original_depth;
RECOMP_TLS uint32_t g_hle_ltcg_nargs, g_hle_ltcg_esp, g_hle_ltcg_regs[6];

static uint32_t guest[0x280000 / sizeof(uint32_t)];
static int keyboard = 1;
static const char *a_key = "Home";
static const char *expected;
static uint32_t expected_clip;
static uint32_t return_pc = RETURN_PC;
static int title_fish, house_fish, hud_side;
static unsigned continue_captions;
static uint32_t master_pct = 100;
static unsigned master_slider_draws;
static struct {
    uint32_t menu;
    unsigned row, count;
    float y, height, arrows[4];
} sound_layout;

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(1); } } while (0)

int cith_level_fish_dialogue(void) { return title_fish; }
int cith_house_fish_dialogue(void) { return house_fish; }
void cith_hud_tag_text(int side) { hud_side = side; }
uint32_t cith_sound_master_percent(void) { return master_pct; }
int cith_display_menu_intercept_text(uint32_t text_addr) { (void)text_addr; return 0; }
void cith_sound_slider_draw_master(float x0, float x1, float y, float height, int selected)
{
    CHECK(x1 > x0 && height > 0.0f && y == 161.0f);
    (void)selected;
    ++master_slider_draws;
}

void cith_house_dialogue_continue_caption(float x, float y, float width)
{
    CHECK(x == 105.0f && y == 375.0f && width == 91.0f);
    ++continue_captions;
}

void cith_sound_slider_layout(uint32_t menu, unsigned row, float y, float height, const float x[4])
{
    sound_layout.menu = menu;
    sound_layout.row = row;
    sound_layout.y = y;
    sound_layout.height = height;
    memcpy(sound_layout.arrows, x, sizeof(sound_layout.arrows));
    ++sound_layout.count;
}

int recomp_bindings_uses_keyboard(unsigned port)
{
    CHECK(port == 0);
    return keyboard;
}

int recomp_bindings_keyboard_label(unsigned port, const char *control, char *out, size_t size)
{
    CHECK(port == 0);
    const char *key = NULL;
    if (!strcmp(control, "a")) key = a_key;
    if (!strcmp(control, "b")) key = "G";
    if (!strcmp(control, "x")) key = "S";
    if (!strcmp(control, "y")) key = "D";
    if (!strcmp(control, "start")) key = "Enter";
    if (!key || strlen(key) >= size) return 0;
    memcpy(out, key, strlen(key) + 1);
    return 1;
}

static void check_original(int queue)
{
    CHECK((g_esp & 15u) == (STACK & 15u));
    CHECK(HLE_MEM32(g_esp) == return_pc);
    CHECK(g_hle_original_depth == 1);
    CHECK(HLE_ARG(1) == strlen(expected));
    CHECK(memcmp(HLE_PTR(HLE_ARG(0)), expected, HLE_ARG(1)) == 0);
    if (queue) {
        CHECK(HLE_ARG(2) == expected_clip);
        /* Real sub_000D5EF0 publishes its own frame in g_ebp and does not restore g_ebp on ret. */
        g_ebp = 0x1ff0;
        g_eax = 0x1234;
    } else {
        g_fp_top = (g_fp_top + 7) & 7;
        g_fp_stack[g_fp_top] = 42.5;
    }
    g_esp += 4;
}

static void queue_original(void) { check_original(1); }
static void measure_original(void) { check_original(0); }
void (*const hle_original_CITH_MenuQueueText)(void) = queue_original;
void (*const hle_original_CITH_MenuMeasureText)(void) = measure_original;

static void check_prompt(const char *text, const char *want, int queue, uint32_t clip, uint32_t want_clip)
{
    expected = want;
    expected_clip = want_clip;
    memcpy(HLE_PTR(STRING), text, strlen(text) + 1);
    g_esp = STACK;
    g_fp_top = 1;
    HLE_MEM32(g_esp) = return_pc;
    HLE_MEM32(g_esp + 4) = STRING;
    HLE_MEM32(g_esp + 8) = (uint32_t)strlen(text);
    HLE_MEM32(g_esp + 12) = clip;
    if (queue) hle_CITH_MenuQueueText(); else hle_CITH_MenuMeasureText();
    CHECK(g_esp == STACK && g_hle_original_depth == 0);
    CHECK(HLE_ARG(0) == STRING && HLE_ARG(1) == strlen(text));
    CHECK(strcmp(HLE_PTR(STRING), text) == 0);
    if (queue) CHECK(g_eax == 0x1234);
    else CHECK(g_fp_top == 0 && g_fp_stack[g_fp_top] == 42.5);
}

static void run(const char *text, const char *want, int queue, uint32_t clip)
{
    check_prompt(text, want, queue, clip ? clip : (uint32_t)strlen(text),
                 clip ? clip : (uint32_t)strlen(want));
}

static void check_storage(int queue)
{
    static const uint32_t callers[][2] = {
        {0x0012730A, 0x00127314}, /* Save device */
        {0x0012C645, 0x0012C64F}, /* Save slot */
        {0x00103C38, 0x00103C42}, /* Load device */
        {0x00104A96, 0x00104AA0}, /* Load slot */
    };
    const uint32_t old_return = return_pc, old_ebp = g_ebp;
    return_pc = queue ? 0x000D5EE6 : 0x00047CA1;
    g_ebp = queue ? 0x2000 : 0x2080;
    HLE_MEM32(0x2000) = 0x2040;
    HLE_MEM32(0x2004) = 0x000D5FF2;
    HLE_MEM32(0x2040) = 0x2080;
    HLE_MEM32(0x2044) = 0x00047D88;
    HLE_MEM32(0x2080) = 0x20c0;

    for (size_t i = 0; i < sizeof(callers) / sizeof(callers[0]); ++i) {
        HLE_MEM32(0x2084) = 0x00047D9E;
        HLE_MEM32(0x20c4) = callers[i][0];
        run("\212 : Continue", "Select", queue, 0);
        run("\212: Weiter", "W\344hlen", queue, 0);
        run("\212 : Continuer", "S\351lectionner", queue, 0);
        run("\212 : Continua", "Seleziona", queue, 0);
        run("\212 : Continuar", "Seleccionar", queue, 0);
        keyboard = 0;
        run("\212: Weiter", "\212: W\344hlen", queue, 0);
        keyboard = 1;

        HLE_MEM32(0x2084) = 0x00047E1E;
        HLE_MEM32(0x20c4) = callers[i][1];
        run("\210 : Cancel", "Back", queue, 0);
        run("\210: Abbrechen", "Zur\374ck", queue, 0);
        run("\210 : Annuler", "Retour", queue, 0);
        run("\210 : Annulla", "Indietro", queue, 0);
        run("\210 : Cancelar", "Atr\341s", queue, 0);
        keyboard = 0;
        run("\210 : Cancel", "\210 : Back", queue, 0);
        keyboard = 1;
    }

    /* A different storage state reuses the same footer wrappers; Delete has
     * its own wrapper on the actual slot screen. Neither receives a new label. */
    HLE_MEM32(0x20c4) = 0x001050DE;
    run("\210 : Cancel", "G : Cancel", queue, 0);
    HLE_MEM32(0x2084) = 0x00047D9E;
    HLE_MEM32(0x20c4) = 0x001050D4;
    run("\212 : Continue", "Home : Continue", queue, 0);
    HLE_MEM32(0x2084) = 0x00126B9E;
    HLE_MEM32(0x20c4) = 0x00104A8C;
    run("\211 : Delete", "S : Delete", queue, 0);
    run("\212 : Yes", "Home : Yes", queue, 0);
    run("\210 : No", "G : No", queue, 0);

    HLE_MEM32(0x2044) = old_return;
    g_ebp = old_ebp;
    return_pc = old_return;
}

static void check_pause_resume(int queue)
{
    const uint32_t old_return = return_pc, old_ebp = g_ebp;
    const uint32_t old_queue_caller = HLE_MEM32(0x2044);
    enum { PAUSE = 0x900, ROWS = 0xa00, RESUME = 0x880 };
    return_pc = queue ? 0x000D5EE6 : 0x000BADB7;
    g_ebp = queue ? 0x2000 : 0x2080;
    HLE_MEM32(0x2000) = 0x2040;
    HLE_MEM32(0x2004) = 0x000D5FF2;
    HLE_MEM32(0x2040) = 0x2080;
    HLE_MEM32(0x2044) = 0x000BAE1C;
    HLE_MEM32(PAUSE_TABLE_VAR) = PAUSE;
    HLE_MEM32(PAUSE) = ROWS;
    HLE_MEM32(ROWS + 8) = RESUME;
    memcpy(HLE_PTR(RESUME), "Continue", sizeof("Continue"));
    HLE_MEM32(0x2088) = PAUSE;
    run("\210 : Exit", "G : Continue", queue, 0);
    keyboard = 0;
    run("\210 : Exit", "\210 : Continue", queue, 0);
    keyboard = 1;
    HLE_MEM32(0x2088) = PAUSE + 0x9c;
    run("\210 : Cancel", "G : Cancel", queue, 0);

    HLE_MEM32(0x2044) = old_queue_caller;
    g_ebp = old_ebp;
    return_pc = old_return;
}

static void check_sound_slider(int queue)
{
    static const char stock[] = "SFX Volume  [^^^^^^||||]";
    static const char fixed[] = "SFX Volume  ]^^^^^^||||[";
    const uint32_t old_return = return_pc, old_ebp = g_ebp;
    const uint32_t old_queue_caller = HLE_MEM32(0x2044);
    unsigned recorded = sound_layout.count;
    uint8_t *metrics = HLE_PTR(FONT_METRICS);
    for (unsigned i = 0; i < 256; ++i)
        metrics[i * 20 + 16] = 8;
    metrics[17] = 20;
    metrics[']' * 20 + 16] = 7;
    metrics['[' * 20 + 16] = 10;
    metrics['^' * 20 + 16] = 4;
    metrics['|' * 20 + 16] = 3;
    const float scale = 1.25f;
    memcpy(HLE_PTR(TEXT_SCALE), &scale, sizeof(scale));
    *(int16_t *)HLE_PTR(TEXT_X) = 300;
    *(int16_t *)HLE_PTR(TEXT_Y) = 161;
    g_ebp = queue ? 0x2000 : 0x2080;
    HLE_MEM32(0x2000) = 0x2040;
    HLE_MEM32(0x2004) = 0x000D5FF2;
    HLE_MEM32(0x2040) = 0x2080;
    HLE_MEM32(FRONT_TABLE_VAR) = 0x1000;
    HLE_MEM32(PAUSE_TABLE_VAR) = 0x1400;

    return_pc = queue ? 0x000D5EE6 : 0x0014AC1D;
    HLE_MEM32(0x2044) = 0x0014AC78;
    HLE_MEM32(0x2088) = 0x10d0;
    HLE_MEM32(0x2080 - 0x78) = 2;
    run(stock, fixed, queue, 0);
    if (queue) {
        CHECK(sound_layout.count == ++recorded && sound_layout.menu == 0x10d0 && sound_layout.row == 2);
        CHECK(sound_layout.y == 161.0f && sound_layout.height == 25.0f);
        CHECK(sound_layout.arrows[0] == 420.0f && sound_layout.arrows[1] == 428.75f);
        CHECK(sound_layout.arrows[2] == 473.75f && sound_layout.arrows[3] == 486.25f);
    }
    *(int16_t *)HLE_PTR(TEXT_X) = 250;
    run("Volume de la musique  [^^^^^^^^^^]", "Volume de la musique  ]^^^^^^^^^^[", queue, 0);
    if (queue) {
        CHECK(sound_layout.count == ++recorded);
        CHECK(sound_layout.arrows[0] == 470.0f && sound_layout.arrows[1] == 478.75f);
        CHECK(sound_layout.arrows[2] == 528.75f && sound_layout.arrows[3] == 541.25f);
    }
    run("Volume  [||||||||||]", "Volume  ]||||||||||[", queue, 0);
    recorded += queue;
    run("Volume  [^^^^^^|||]", "Volume  [^^^^^^|||]", queue, 0);
    run("Volume  [^^^^^^|||x]", "Volume  [^^^^^^|||x]", queue, 0);
    if (queue) run(stock, stock, queue, 5);
    HLE_MEM32(0x2088) = 0x1104;
    run(stock, stock, queue, 0);
    CHECK(sound_layout.count == recorded);

    return_pc = queue ? 0x000D5EE6 : 0x000BA7DD;
    HLE_MEM32(0x2044) = 0x000BA83C;
    HLE_MEM32(0x2088) = 0x14d0;
    HLE_MEM32(0x2080 - 0x90) = 3;
    keyboard = 0;
    run(stock, fixed, queue, 0);
    if (queue)
        CHECK(sound_layout.count == ++recorded && sound_layout.menu == 0x14d0 && sound_layout.row == 3);
    HLE_MEM32(0x2080 - 0x90) = 4;
    unsigned draws_before = master_slider_draws;
    master_pct = 1;
    check_prompt("Master  [^^^^^|||||]", "Master  ]              [   1%", queue, 20, 29);
    if (queue) {
        CHECK(sound_layout.count == ++recorded && sound_layout.menu == 0x14d0 && sound_layout.row == 4);
        CHECK(master_slider_draws == ++draws_before);
        CHECK(sound_layout.arrows[1] > sound_layout.arrows[0] && sound_layout.arrows[2] > sound_layout.arrows[1] &&
              sound_layout.arrows[3] > sound_layout.arrows[2]);
    }
    master_pct = 0;
    check_prompt("Gesamt  [||||||||||]", "Gesamt  ]              [   0%", queue, 20, 29);
    recorded += queue;
    master_pct = 100;
    check_prompt("Gesamt  [^^^^^^^^^^]", "Gesamt  ]              [ 100%", queue, 20, 29);
    recorded += queue;
    keyboard = 1;

    return_pc = queue ? 0x000D5EE6 : 0x0014BF30;
    HLE_MEM32(0x2044) = 0x0014BF8C;
    run(stock, stock, queue, 0);
    CHECK(sound_layout.count == recorded);

    return_pc = old_return;
    g_ebp = old_ebp;
    HLE_MEM32(0x2044) = old_queue_caller;
}

static void check_fish_caption(void)
{
    const uint32_t old_return = return_pc, old_ebp = g_ebp;
    const uint32_t old_caller = HLE_MEM32(0x2044);
    g_ebp = 0x2000;
    return_pc = 0x000D5EE6;
    HLE_MEM32(0x2044) = 0x00079A91;
    HLE_MEM32(0x2040) = 0x2080;
    const float bounds[] = {91.0f, 0.0f, 105.0f, 375.0f};
    memcpy(HLE_PTR(0x2080 - 120u), bounds, sizeof(bounds));

    house_fish = 1;
    run("\212 : Continue", "Continue", 1, 0);
    CHECK(continue_captions == 1 && hud_side == 0);
    house_fish = 0;
    title_fish = 1;
    run("\212: Weiter", "Beliebige Taste dr\374cken", 1, 0);
    run("\212 : Continue", "Press any key to continue", 1, 0);
    CHECK(continue_captions == 1);
    keyboard = 0;
    run("\212 : Continue", "\212 : Continue", 1, 0);
    keyboard = 1;
    return_pc = 0x00079A25;
    run("\212 : Continue", "Press any key to continue", 0, 0);
    title_fish = 0;
    run("\212 : Continue", "Home : Continue", 0, 0);
    HLE_MEM32(0x2044) = old_caller;
    g_ebp = old_ebp;
    return_pc = old_return;
}

int main(void)
{
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)guest;
    *(uint8_t *)HLE_PTR(FONT) = 1;
    run("\212 : Continue", "Home : Continue", 1, 0);
    run("\210: Abbrechen", "G: Abbrechen", 0, 0);
    run("\212 : S\355", "Home : S\355", 1, 0);
    run("Press START", "Press Enter", 0, 0);
    run("START dr\374cken", "Enter dr\374cken", 0, 0);
    run("Appuyer sur START", "Appuyer sur Enter", 1, 0);
    run("Premi START", "Premi Enter", 1, 0);
    run("Presiona START", "Presiona Enter", 1, 0);
    return_pc = 0x00147302;
    run("Press START", "Press any key to continue", 0, 0);
    run("START dr\374cken", "Beliebige Taste dr\374cken", 0, 0);
    keyboard = 0;
    run("Press START", "Press START", 0, 0);
    keyboard = 1;
    return_pc = 0x000D5EE6;
    g_ebp = 0x2000;
    HLE_MEM32(g_ebp) = 0x2040;
    HLE_MEM32(g_ebp + 4) = 0x000D5FF2;
    HLE_MEM32(0x2044) = 0x00147360;
    run("Press START", "Press any key to continue", 1, 0);
    run("Appuyer sur START", "Appuyez sur une touche", 1, 0);
    HLE_MEM32(0x2044) = 0x00157783;
    run("\212 : Select", "Enter Level", 1, 0);
    CHECK(hud_side == -1);
    run("\212 : Seleccionar ", "Entrar en el nivel", 1, 0);
    run("\212 : Yes", "Yes", 1, 0);
    run("\212: Ja", "Ja", 1, 0);
    run("\212 : S\354", "S\354", 1, 0);
    keyboard = 0;
    run("\212 : Select", "\212 : Select", 1, 0);
    keyboard = 1;
    HLE_MEM32(0x2044) = 0x00157AAB;
    run("\210 : No", "No", 1, 0);
    CHECK(hud_side == 1);
    run("\210 : Non", "Non", 1, 0);
    HLE_MEM32(0x2044) = 0x001579F0;
    run("Move", "Move", 1, 0);
    CHECK(hud_side == 1);
    HLE_MEM32(0x2044) = RETURN_PC;
    run("Press START", "Press Enter", 1, 0);
    run("\212 : Select", "Home : Select", 1, 0);
    return_pc = 0x00157739;
    run("\212: W\344hlen", "Level betreten", 0, 0);
    return_pc = 0x00157A42;
    run("\210: Nein", "Nein", 0, 0);
    return_pc = RETURN_PC;
    check_storage(0);
    check_storage(1);
    check_pause_resume(0);
    check_pause_resume(1);
    check_sound_slider(0);
    check_sound_slider(1);
    check_fish_caption();
    run("Press START somewhere", "Press START somewhere", 1, 0);
    run("\201 : PlayStation glyph", "\201 : PlayStation glyph", 0, 0);
    check_prompt("\212 : Save", "Home : Save", 1, 2, 5);
    check_prompt("Jump (\212)", "Jump (Home)", 1, 6, 6);
    check_prompt("Jump (\212)", "Jump (Home)", 1, 7, 10);
    check_prompt("Jump (\212)", "Jump (Home)", 1, 0, 0);
    run("\212 : Save", "\212 : Save", 1, 999);
    run("Dr\374ck die \207-Taste", "Dr\374ck die D-Taste", 0, 0);
    run("jump (\212), slam (\210), shoot (\211)", "jump (Home), slam (G), shoot (S)", 1, 0);
    *(uint8_t *)HLE_PTR(FONT) = 2;
    run("CP437 \207 \210 \211 \212", "CP437 \207 \210 \211 \212", 1, 0);
    *(uint8_t *)HLE_PTR(FONT) = 1;
    keyboard = 0;
    run("\212 : Continue", "\212 : Continue", 1, 0);
    keyboard = 1;
    a_key = "Z";
    run("\212 : Continue", "Z : Continue", 1, 0);
    a_key = NULL;
    run("\212 : Continue", "\212 : Continue", 1, 0);
    return 0;
}
