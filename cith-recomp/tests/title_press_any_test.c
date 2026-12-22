#include "hle.h"
#include "input_bindings.h"

#include <stdio.h>
#include <stdlib.h>

HLE_EXPORT(CITH_TitleScreenInit);
int cith_title_press_any(uint32_t return_pc);
void cith_sound_settings_tick(int editing) { (void)editing; }
int cith_display_reopen_pending(void) { return 0; }

RECOMP_TLS struct recomp_cpu g_cpu;
RECOMP_TLS int g_hle_original_depth;
RECOMP_TLS uint32_t g_hle_ltcg_nargs, g_hle_ltcg_esp, g_hle_ltcg_regs[6];
ptrdiff_t g_xbox_mem_offset;
const uint32_t hle_var_CITH_ActivePad = 8;
const uint32_t hle_var_CITH_PadAwaitingStart = 12;

static uint32_t guest[8];
static uint32_t generation;
static unsigned present, init_calls;

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(1); } } while (0)

uint32_t recomp_bindings_title_key_generation(void) { return generation; }
unsigned recomp_bindings_present_mask(void) { return present; }

static void original(void)
{
    ++init_calls;
    ++generation;
    g_esp += 4;
}

void (*const hle_original_CITH_TitleScreenInit)(void) = original;

int main(void)
{
    enum { START = 0x00146F54, A = 0x00146F72, START_LATCH = 0x00146F01, A_LATCH = 0x00146F29 };
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)guest;
    int8_t *active_pad = HLE_PTR(hle_var_CITH_ActivePad);
    *active_pad = -1;
    HLE_MEM32(hle_var_CITH_PadAwaitingStart) = 1;
    generation = 10;
    CHECK(!cith_title_press_any(START));
    g_esp = 0x100;
    hle_CITH_TitleScreenInit();
    CHECK(init_calls == 1 && g_esp == 0x100);
    CHECK(!cith_title_press_any(START) && !cith_title_press_any(A));
    ++generation;
    CHECK(!cith_title_press_any(START_LATCH) && !cith_title_press_any(A_LATCH));
    CHECK(!cith_title_press_any(START) && *active_pad == -1);
    present = 1;
    CHECK(cith_title_press_any(START) && !cith_title_press_any(A));
    CHECK(*active_pad == 0 && HLE_MEM32(hle_var_CITH_PadAwaitingStart) == 0);
    *active_pad = 2;  /* Do not replace an already selected controller. */
    ++generation;
    CHECK(cith_title_press_any(A) && !cith_title_press_any(START));
    CHECK(*active_pad == 2);
    ++generation;
    hle_CITH_TitleScreenInit();
    CHECK(init_calls == 2 && !cith_title_press_any(A));
    return 0;
}
