#include "cith_va_map.h"
#include "hle.h"
#include "hud_layout.h"

HLE_ORIGINAL(CITH_BindStorageDeviceTexture);

enum {
    BOSS_HEALTH_FILL_BIND_RETURN = CITH_VA_000F4309,
    LOAD_PICKER_CONSOLE_BIND_RETURN = CITH_VA_00128785,
    SAVE_PICKER_CONSOLE_BIND_RETURN = CITH_VA_001287B5,
    DEVICE_BACKDROP_CONSOLE_BIND_RETURN = CITH_VA_0012B224,
    STORAGE_QUAD_VERTICES = 4,
    STORAGE_QUAD_VERTEX_STRIDE = 0x18,
};

HLE_EXPORT(CITH_BindStorageDeviceTexture)
{
    const uint32_t stack = g_esp;
    switch (HLE_MEM32(stack)) {
    case BOSS_HEALTH_FILL_BIND_RETURN:
        cith_hud_boss_bar_begin();
        break;
    case LOAD_PICKER_CONSOLE_BIND_RETURN:
    case SAVE_PICKER_CONSOLE_BIND_RETURN:
    case DEVICE_BACKDROP_CONSOLE_BIND_RETURN: {
        /* In both PAL renderers the console quad is already on the stack.
         * Collapse its XY positions without changing texture or device state. */
        const uint32_t quad = g_ebp - STORAGE_QUAD_VERTICES * STORAGE_QUAD_VERTEX_STRIDE;
        const uint32_t x = HLE_MEM32(quad);
        const uint32_t y = HLE_MEM32(quad + 4);
        for (unsigned i = 1; i < STORAGE_QUAD_VERTICES; ++i) {
            const uint32_t vertex = quad + i * STORAGE_QUAD_VERTEX_STRIDE;
            HLE_MEM32(vertex) = x;
            HLE_MEM32(vertex + 4) = y;
        }
        break;
    }
    }

    /* This cdecl body still does all GPU work. Keep the push-buffer walker
     * active, unlike an HLE that handles the original body's writes itself. */
    hle_original_CITH_BindStorageDeviceTexture();
    g_esp = stack;
}
