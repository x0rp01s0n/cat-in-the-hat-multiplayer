#include "cith_va_map.h"
#include "pal-sprite.h"
#include "hle.h"
#include "hle_d3d8_record.h"

#include <math.h>
#include <string.h>

enum {
    VIEW = CITH_VA_002C52E0,
    SPRITE_BYTES = CITH_VA_00267B50, SPRITE_QUADS = CITH_VA_00267B54, SPRITE_DEPTH_BIAS = CITH_VA_00267B58,
};

_Static_assert(sizeof(PalSpriteVertex) == 0x20, "PAL sprite vertex stride");
_Static_assert(sizeof(PalSpriteQuad) == 0x80, "PAL sprite quad stride");

void CITH_SUB_001833A1(void);
void CITH_SUB_000F2B60(void);
void CITH_SUB_00121310(void);
void CITH_SUB_000F2BE0(void);
void CITH_SUB_00122A90(void);
void CITH_SUB_00122B30(void);
void CITH_SUB_00122600(void);
IDirect3DDevice8 *hle_d3d8_shadow_device(void);
void hle_d3d8_shadow_apply_states(IDirect3DDevice8 *dev);
void hle_d3d8_push_constants_sync(void);

static uint32_t guest_call(void (*entry)(void), uint32_t return_pc,
                           unsigned size, const uint32_t *args)
{
    const uint32_t stack = g_esp;
    g_esp -= 4u * (size + 1u);
    HLE_MEM32(g_esp) = return_pc;
    for (unsigned i = 0; i < size; ++i) HLE_ARG(i) = args[i];
    entry();
    g_esp = stack;
    return g_eax;
}

bool pal_sprite_project(const float world[3], float view[3])
{
    if (!isfinite(world[0]) || !isfinite(world[1]) || !isfinite(world[2])) return false;
    const uint32_t stack = g_esp;
    g_esp -= 0x20;
    const uint32_t source = g_esp, projected = source + 0x10;
    memcpy(HLE_PTR(source), world, 3 * sizeof(float));
    guest_call(CITH_SUB_001833A1, CITH_VA_00123937, 3, (uint32_t[]){projected, source, VIEW});
    memcpy(view, HLE_PTR(projected), 3 * sizeof(float));
    g_esp = stack;
    return isfinite(view[0]) && isfinite(view[1]) && isfinite(view[2]) && view[2] > 0.f;
}

uint32_t pal_sprite_texture(uint32_t storage, uint32_t name)
{
    return guest_call(CITH_SUB_000F2B60, CITH_VA_000C929F, 2, (uint32_t[]){storage, name});
}

PalSpriteQuad pal_sprite_billboard(const float view[3], float radius, uint32_t color)
{
    const float x = view[0], y = view[1], z = view[2];
    return (PalSpriteQuad){{
        {x - radius, y + radius, z, color, 0.f, 0.f, {0}},
        {x + radius, y + radius, z, color, 1.f, 0.f, {0}},
        {x + radius, y - radius, z, color, 1.f, 1.f, {0}},
        {x - radius, y - radius, z, color, 0.f, 1.f, {0}},
    }};
}

bool pal_sprite_draw(uint32_t texture, float depth_bias, const PalSpriteQuad *quads,
                          unsigned count)
{
    if (!texture || !count) return false;
    const uint32_t old_bias = HLE_MEM32(SPRITE_DEPTH_BIAS);
    memcpy(HLE_PTR(SPRITE_DEPTH_BIAS), &depth_bias, sizeof depth_bias);
    guest_call(CITH_SUB_00121310, CITH_VA_001238C3, 0, NULL);
    guest_call(CITH_SUB_000F2BE0, CITH_VA_001238D1, 2, (uint32_t[]){0, texture});
    const uint32_t buffer = guest_call(CITH_SUB_00122A90, CITH_VA_001238DB, 1, (uint32_t[]){count});
    if (buffer) {
        memcpy(HLE_PTR(buffer), quads, count * sizeof(*quads));
        /* Reserve returns the current end; stock commits the quads before flushing. */
        HLE_MEM32(SPRITE_BYTES) += count * sizeof(*quads);
        HLE_MEM32(SPRITE_QUADS) += count;
        guest_call(CITH_SUB_00122B30, CITH_VA_00123F2C, 0, NULL);
    }
    guest_call(CITH_SUB_00122600, CITH_VA_00123F31, 0, NULL);
    HLE_MEM32(SPRITE_DEPTH_BIAS) = old_bias;
    return buffer != 0;
}

bool pal_sprite_draw_text(uint32_t texture, const PalSpriteQuad *quads, unsigned count, bool overlay)
{
    if (!overlay) return pal_sprite_draw(texture, 0.f, quads, count);
    IDirect3DDevice8 *dev = hle_d3d8_shadow_device();
    if (!dev || hle_d3d8_interp_rec || hle_d3d8_defer_on()) return false;
    hle_d3d8_push_constants_sync();
    hle_d3d8_shadow_apply_states(dev);
    DWORD z;
    if (FAILED(dev->lpVtbl->GetRenderState(dev, D3DRS_ZENABLE, &z))) return false;
    if (z && FAILED(host_SetRenderState(dev, D3DRS_ZENABLE, 0))) return false;
    const bool drawn = pal_sprite_draw(texture, 0.f, quads, count);
    if (z) host_SetRenderState(dev, D3DRS_ZENABLE, z);
    return drawn;
}
