#include "hle.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

HLE_EXPORT(CITH_BindStorageDeviceTexture);

enum { STACK = 0x100, FRAME = 0x400, QUAD = FRAME - 4 * 24 };
static uint32_t guest[0x110];
ptrdiff_t g_xbox_mem_offset;
RECOMP_TLS struct recomp_cpu g_cpu;
RECOMP_TLS int g_hle_original_depth;
static unsigned calls;
static unsigned boss_bar_begins;

void cith_hud_boss_bar_begin(void) { ++boss_bar_begins; }
void cith_hud_boss_bar_end(void) {}

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(1); } } while (0)

static void original(void)
{
    CHECK(g_esp == STACK && g_ebp == FRAME && HLE_ARG(0) == 0 && HLE_ARG(1) == 99 && g_hle_original_depth == 0);
    g_esp += 4;
    g_eax = 0x1234;
    ++calls;
}

void (*const hle_original_CITH_BindStorageDeviceTexture)(void) = original;

static void check_call(uint32_t return_pc, int collapsed)
{
    uint32_t expected[sizeof(guest) / sizeof(*guest)];
    for (unsigned i = 0; i < sizeof(guest) / sizeof(*guest); ++i)
        guest[i] = i;
    g_ebp = FRAME;
    g_esp = STACK;
    HLE_MEM32(STACK) = return_pc;
    HLE_MEM32(STACK + 4) = 0;
    HLE_MEM32(STACK + 8) = 99;
    memcpy(expected, guest, sizeof(guest));
    if (collapsed) {
        for (unsigned i = 1; i < 4; ++i) {
            expected[QUAD / 4 + i * 6] = expected[QUAD / 4];
            expected[QUAD / 4 + i * 6 + 1] = expected[QUAD / 4 + 1];
        }
    }
    const unsigned before = calls;
    hle_CITH_BindStorageDeviceTexture();
    CHECK(calls == before + 1 && g_esp == STACK && g_eax == 0x1234);
    CHECK(!memcmp(expected, guest, sizeof(guest)));
}

int main(void)
{
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)guest;
    check_call(0x00128785, 1);
    check_call(0x001287B5, 1);
    check_call(0x0012B224, 1);
    check_call(0x00128798, 0);
    check_call(0x001287C8, 0);
    check_call(0x0012B236, 0);
    check_call(0x000F1326, 0);
    CHECK(boss_bar_begins == 0);
    check_call(0x000F4309, 0);
    CHECK(boss_bar_begins == 1);
    return 0;
}
