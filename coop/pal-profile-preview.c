#include "cith_va_map.h"
#include "pal-profile-preview.h"
#include "pal-platform.h"
#include "pal-player-stock.h"
#include "hle.h"
#include "hle_d3d8_record.h"
#include "recomp_types_simd.h"

#include <math.h>
#include <string.h>

enum {
    BODY = 0, HAT, UMBRELLA, PARTS,
    CAT_BODY = CITH_VA_002DD680, CAT_HAT = CITH_VA_002DD300, CAT_UMBRELLA = CITH_VA_002DD3A0,
    STOCK_UMBRELLA_CLIPS = CITH_VA_002DDA70,
    VIEW_PROJECTION = CITH_VA_002C5460, PRIMARY_PASS = CITH_VA_002CBB60,
    MODEL_SIZE = 0xA0, MODEL_RESOURCE = 0x04, MODEL_CLIP = 0x08, MODEL_BLEND = 0x10,
    MODEL_OVERRIDES = 0x48, MODEL_FRACTION = 0x54, MODEL_FRAME = 0x5C,
    RESOURCE_CLIPS = 0x0C, RESOURCE_CLIP_COUNT = 0x10, RESOURCE_MESHES = 0x2C,
    CLIP_FRAME_COUNT = 0x24,
    WAVE_CLIP = 1, /* TheCat's standing wave in PAL. */
    WAVE_SAMPLES_PER_SECOND = 30,
    PREVIEW_WIDTH = 640, PREVIEW_HEIGHT = 480, BLEND_ADD = 1,
};

typedef struct {
    uint8_t model[MODEL_SIZE];
    float matrix[16];
} Part;

typedef struct { DWORD state, value, old; } State;
typedef struct { float x, y, z, rhw, u, v; } Vertex;

static IDirect3DTexture8 *texture;
static IDirect3DSurface8 *surface, *depth;

void CITH_SUB_000E7CE0(void);
void CITH_SUB_000545F0(void);
void CITH_SUB_00183456(void);
void CITH_SUB_0011B760(void);
void CITH_SUB_0011C230(void);
IDirect3DDevice8 *hle_d3d8_shadow_device(void);
void hle_d3d8_shadow_apply_states(IDirect3DDevice8 *dev);
void hle_d3d8_push_constants_sync(void);

static uint32_t guest_call(void (*entry)(void), uint32_t return_pc, unsigned n, const uint32_t *args)
{
    const uint32_t stack = g_esp;
    g_esp -= 4 * (n + 1);
    HLE_MEM32(g_esp) = return_pc;
    for (unsigned i = 0; i < n; ++i) HLE_ARG(i) = args[i];
    entry();
    g_esp = stack;
    return g_eax;
}

static uint16_t read16(uint32_t address)
{
    uint16_t value;
    memcpy(&value, HLE_PTR(address), sizeof value);
    return value;
}

static void write16(uint32_t address, uint16_t value)
{
    memcpy(HLE_PTR(address), &value, sizeof value);
}

static uint16_t clip_frames(uint32_t resource, unsigned clip)
{
    if (clip >= read16(resource + RESOURCE_CLIP_COUNT)) return 0;
    const uint32_t clips = HLE_MEM32(resource + RESOURCE_CLIPS);
    const uint32_t data = clips ? HLE_MEM32(clips + 4 * clip) : 0;
    return data ? read16(data + CLIP_FRAME_COUNT) : 0;
}

static bool copy_pose(uint32_t dst, uint32_t source, unsigned clip, double frames)
{
    const uint32_t resource = HLE_MEM32(source + MODEL_RESOURCE);
    if (!resource || !HLE_MEM32(resource + RESOURCE_MESHES)) return false;
    uint16_t count = clip_frames(resource, clip);
    if (!count) {
        clip = 0;
        count = clip_frames(resource, 0);
    }
    if (!count) return false;
    memcpy(HLE_PTR(dst), HLE_PTR(source), MODEL_SIZE);
    memset(HLE_PTR(dst + MODEL_OVERRIDES), 0, 8);
    write16(dst + MODEL_CLIP, clip);
    write16(dst + MODEL_BLEND, read16(dst + MODEL_BLEND) & ~1u);
    const double sample = count > 1 ? fmod(frames, count - 1) : 0.;
    write16(dst + MODEL_FRAME, (uint16_t)sample);
    const float fraction = (float)(sample - (uint16_t)sample);
    memcpy(HLE_PTR(dst + MODEL_FRACTION), &fraction, sizeof fraction);
    return true;
}

static bool attach(uint32_t child, uint32_t body, unsigned socket)
{
    const uint32_t transform = child + MODEL_SIZE;
    if (!guest_call(CITH_SUB_000545F0, CITH_VA_000A1E1D, 3, (uint32_t[]){body, socket, transform})) return false;
    guest_call(CITH_SUB_00183456, CITH_VA_000A1E3E, 3, (uint32_t[]){transform, transform, body + MODEL_SIZE});
    return true;
}

static struct {
    uint32_t model;
    unsigned part, palette;
} preview_part;

bool pal_profile_preview_part(uint32_t model, unsigned *part, unsigned *palette, float *viewport_height)
{
    if (!model || model != preview_part.model) return false;
    *part = preview_part.part;
    *palette = preview_part.palette;
    *viewport_height = PREVIEW_HEIGHT;
    return true;
}

static void draw_part(uint32_t model, unsigned part, unsigned palette)
{
    guest_call(CITH_SUB_0011B760, CITH_VA_000A1DE5, 0, NULL);
    hle_d3d8_push_constants_sync();
    preview_part.model = model;
    preview_part.part = part;
    preview_part.palette = palette;
    guest_call(CITH_SUB_000E7CE0, CITH_VA_000A1E07, 4, (uint32_t[]){model, model + MODEL_SIZE, 1, 0});
    preview_part.model = 0;
}

static bool draw_cat(unsigned palette)
{
    const double frames = (pal_monotonic_ns() / 1000000000.) * WAVE_SAMPLES_PER_SECOND;
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    g_esp = (g_esp - PARTS * sizeof(Part)) & ~15u;
    const uint32_t body = g_esp, hat = body + sizeof(Part), umbrella = hat + sizeof(Part);
    if (!copy_pose(body, CAT_BODY, WAVE_CLIP, frames)) {
        g_cpu = cpu;
        return false;
    }
    const unsigned body_clip = read16(body + MODEL_CLIP);
    const uint32_t clip_map = HLE_MEM32(STOCK_UMBRELLA_CLIPS);
    const unsigned umbrella_clip = clip_map ? HLE_MEM32(clip_map + 4 * body_clip) : 0;
    const bool hat_ready = copy_pose(hat, CAT_HAT, 0, 0.);
    const bool umbrella_ready = copy_pose(umbrella, CAT_UMBRELLA, umbrella_clip, frames);

    /* A fixed camera and an independent render-space model, not the live Cat's pose. */
    const float c = cosf(.42f), s = sinf(.42f);
    const float transform[16] = {c, 0, -s, 0,  0, 1, 0, 0,  s, 0, c, 0,  0, 0, 0, 1};
    const float projection[16] = {
        -1.f / 1120, 0, 0, 0,  0, 1.f / 1120, 0, 0,
        0, 0, -1.f / 2200, 0,  0, -.84f, .5f, 1,
    };
    float saved_projection[16];
    memcpy(saved_projection, HLE_PTR(VIEW_PROJECTION), sizeof saved_projection);
    memcpy(HLE_PTR(VIEW_PROJECTION), projection, sizeof projection);
    memcpy(HLE_PTR(body + MODEL_SIZE), transform, sizeof transform);
    const uint32_t saved_pass = HLE_MEM32(PRIMARY_PASS);
    HLE_MEM32(PRIMARY_PASS) = 1;
    draw_part(body, BODY, palette);
    if (umbrella_ready && attach(umbrella, body, 0)) draw_part(umbrella, UMBRELLA, palette);
    if (hat_ready && attach(hat, body, 1)) draw_part(hat, HAT, palette);
    guest_call(CITH_SUB_0011C230, CITH_VA_000A1ECB, 0, NULL);
    hle_d3d8_push_constants_sync();
    HLE_MEM32(PRIMARY_PASS) = saved_pass;
    memcpy(HLE_PTR(VIEW_PROJECTION), saved_projection, sizeof saved_projection);
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
    return true;
}

void pal_profile_preview_release(void)
{
    if (depth) depth->lpVtbl->Release(depth);
    if (surface) surface->lpVtbl->Release(surface);
    if (texture) texture->lpVtbl->Release(texture);
    depth = NULL;
    surface = NULL;
    texture = NULL;
}

static bool targets(IDirect3DDevice8 *dev)
{
    if (texture) return true;
    const IDirect3DDevice8Vtbl *ops = dev->lpVtbl;
    if (SUCCEEDED(ops->CreateTexture(dev, PREVIEW_WIDTH, PREVIEW_HEIGHT, 1, D3DUSAGE_RENDERTARGET,
            D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &texture)) &&
        SUCCEEDED(texture->lpVtbl->GetSurfaceLevel(texture, 0, &surface)) &&
        SUCCEEDED(ops->CreateDepthStencilSurface(dev, PREVIEW_WIDTH, PREVIEW_HEIGHT,
            D3DFMT_D24S8, D3DMULTISAMPLE_NONE, &depth))) return true;
    pal_profile_preview_release();
    return false;
}

static bool composite(IDirect3DDevice8 *dev, const D3DVIEWPORT8 *vp, float x, float y, float height)
{
    const IDirect3DDevice8Vtbl *ops = dev->lpVtbl;
    State render[] = {
        {D3DRS_ZENABLE, 0, 0}, {D3DRS_ALPHATESTENABLE, 0, 0}, {D3DRS_ALPHABLENDENABLE, 1, 0},
        {D3DRS_CULLMODE, D3DCULL_NONE, 0}, {D3DRS_SRCBLEND, D3DBLEND_SRCALPHA, 0},
        {D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA, 0}, {D3DRS_BLENDOP, BLEND_ADD, 0},
    }, stage[] = {
        {D3DTSS_COLOROP, D3DTOP_SELECTARG1, 0}, {D3DTSS_COLORARG1, D3DTA_TEXTURE, 0},
        {D3DTSS_ALPHAOP, D3DTOP_SELECTARG1, 0}, {D3DTSS_ALPHAARG1, D3DTA_TEXTURE, 0},
        {D3DTSS_MINFILTER, D3DTEXF_LINEAR, 0}, {D3DTSS_MAGFILTER, D3DTEXF_LINEAR, 0},
    };
    DWORD vs, ps, stage1;
    IDirect3DBaseTexture8 *previous = NULL;
    for (unsigned i = 0; i < sizeof render / sizeof render[0]; ++i)
        if (FAILED(ops->GetRenderState(dev, render[i].state, &render[i].old))) return false;
    for (unsigned i = 0; i < sizeof stage / sizeof stage[0]; ++i)
        if (FAILED(ops->GetTextureStageState(dev, 0, stage[i].state, &stage[i].old))) return false;
    if (FAILED(ops->GetVertexShader(dev, &vs)) || FAILED(ops->GetPixelShader(dev, &ps)) ||
        FAILED(ops->GetTextureStageState(dev, 1, D3DTSS_COLOROP, &stage1)) ||
        FAILED(ops->GetTexture(dev, 0, &previous))) return false;

    const float sx = vp->Width / 640.f, sy = vp->Height / 480.f;
    const float left = vp->X + x * sx - height * sy / 2.f, top = vp->Y + (y - height) * sy;
    const float right = left + height * sy, bottom = top + height * sy;
    const Vertex quad[] = {{left, top, 0, 1, 0, 0}, {right, top, 0, 1, 1, 0},
                           {left, bottom, 0, 1, 0, 1}, {right, bottom, 0, 1, 1, 1}};
    for (unsigned i = 0; i < sizeof render / sizeof render[0]; ++i)
        ops->SetRenderState(dev, render[i].state, render[i].value);
    for (unsigned i = 0; i < sizeof stage / sizeof stage[0]; ++i)
        ops->SetTextureStageState(dev, 0, stage[i].state, stage[i].value);
    ops->SetTextureStageState(dev, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    ops->SetTexture(dev, 0, (IDirect3DBaseTexture8 *)texture);
    ops->SetPixelShader(dev, 0);
    ops->SetVertexShader(dev, D3DFVF_XYZRHW | D3DFVF_TEX1);
    const bool drawn = SUCCEEDED(ops->DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, quad, sizeof(Vertex)));
    ops->SetTexture(dev, 0, previous);
    if (previous) previous->lpVtbl->Release(previous);
    ops->SetVertexShader(dev, vs);
    ops->SetPixelShader(dev, ps);
    ops->SetTextureStageState(dev, 1, D3DTSS_COLOROP, stage1);
    for (unsigned i = 0; i < sizeof stage / sizeof stage[0]; ++i)
        ops->SetTextureStageState(dev, 0, stage[i].state, stage[i].old);
    for (unsigned i = 0; i < sizeof render / sizeof render[0]; ++i)
        ops->SetRenderState(dev, render[i].state, render[i].old);
    return drawn;
}

bool pal_profile_preview_draw(float center_x, float bottom_y, float height, unsigned palette)
{
    IDirect3DDevice8 *dev = hle_d3d8_shadow_device();
    if (!dev || hle_d3d8_interp_rec || hle_d3d8_defer_on() || !(height > 0) ||
        !pal_player_stock_is_cat_body_resource(HLE_MEM32(CAT_BODY + MODEL_RESOURCE)) || !targets(dev)) return false;
    hle_d3d8_push_constants_sync();
    hle_d3d8_shadow_apply_states(dev);
    const IDirect3DDevice8Vtbl *ops = dev->lpVtbl;
    IDirect3DSurface8 *old_color = NULL, *old_depth = NULL;
    /* Native model draws switch back to the title's whole-target viewport. */
    D3DVIEWPORT8 old_vp, vp = {0, 0, PREVIEW_WIDTH, PREVIEW_HEIGHT, 0.f, 1.f};
    bool drawn = false;
    if (SUCCEEDED(ops->GetViewport(dev, &old_vp)) && SUCCEEDED(ops->GetRenderTarget(dev, &old_color)) &&
        SUCCEEDED(ops->GetDepthStencilSurface(dev, &old_depth)) &&
        SUCCEEDED(ops->SetRenderTarget(dev, surface, depth))) {
        if (SUCCEEDED(ops->SetViewport(dev, &vp))) {
            ops->Clear(dev, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0, 1.f, 0);
            drawn = draw_cat(palette);
        }
        ops->SetRenderTarget(dev, old_color, old_depth);
        ops->SetViewport(dev, &old_vp);
        if (drawn) drawn = composite(dev, &old_vp, center_x, bottom_y, height);
    }
    if (old_color) old_color->lpVtbl->Release(old_color);
    if (old_depth) old_depth->lpVtbl->Release(old_depth);
    return drawn;
}
