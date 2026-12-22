#include "portal_hook.h"
#include "hle.h"

#include <stdio.h>
#include <stdlib.h>

HLE_EXPORT(HUB_UpdateStates);

const uint32_t hle_var_LEVELEXIT_eExitState = 4;
const uint32_t hle_var_LEVELEXIT_uRequestedLevel = 8;
ptrdiff_t g_xbox_mem_offset;
RECOMP_TLS struct recomp_cpu g_cpu;
RECOMP_TLS int g_hle_original_depth;
RECOMP_TLS uint32_t g_hle_ltcg_nargs, g_hle_ltcg_esp, g_hle_ltcg_regs[6];

static uint32_t guest[3];
static uint32_t next_state, next_level, received, callbacks, stock_calls;

static void check(int condition)
{
    if (!condition) {
        fputs("portal hook fixture failed\n", stderr);
        exit(1);
    }
}

static void fake_stock_update(void)
{
    if (guest[1] == 0) {
        guest[1] = next_state;
        guest[2] = next_level;
    }
    stock_calls++;
    g_esp += 4;
}

void (*const hle_original_HUB_UpdateStates)(void) = fake_stock_update;

static void observe(uint32_t level)
{
    check(guest[1] == 3);
    received = level;
    callbacks++;
}

int main(void)
{
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)guest;
    g_esp = 64;
    cith_observe_level_entry_requested(observe);

    hle_HUB_UpdateStates();
    check(stock_calls == 1 && callbacks == 0 && g_esp == 64);

    next_state = 3;
    next_level = 6;
    hle_HUB_UpdateStates();
    check(stock_calls == 2 && callbacks == 1 && received == 1 && guest[2] == 6);

    hle_HUB_UpdateStates();
    check(stock_calls == 3 && callbacks == 1);

    guest[1] = 0;
    next_level = 18;
    hle_HUB_UpdateStates();
    check(stock_calls == 4 && callbacks == 2 && received == 11 && guest[2] == 18);

    guest[1] = 0;
    next_level = 30;
    hle_HUB_UpdateStates();
    check(stock_calls == 5 && callbacks == 2 && guest[2] == 30);

    guest[1] = 0;
    next_state = 2;
    next_level = 6;
    hle_HUB_UpdateStates();
    check(stock_calls == 6 && callbacks == 2);

    guest[1] = 0;
    next_state = 3;
    cith_observe_level_entry_requested(NULL);
    hle_HUB_UpdateStates();
    check(stock_calls == 7 && callbacks == 2 && guest[2] == 6 && g_esp == 64);
    return 0;
}
