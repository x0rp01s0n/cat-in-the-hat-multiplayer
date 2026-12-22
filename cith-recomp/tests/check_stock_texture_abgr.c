#include "d3d8_internal.h"
#include "host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Inputs: original PAL Front_UK.wad, Global.wad, and optionally Plant.wad. */
static void check(HRESULT hr, const char *what)
{
    if (FAILED(hr)) {
        fprintf(stderr, "%s failed: 0x%08x\n", what, (unsigned)hr);
        exit(1);
    }
}

#define D(call, ...) check(dev->lpVtbl->call(dev, __VA_ARGS__), #call)

static uint32_t draw(IDirect3DDevice8 *dev, float u, float v, BOOL blend)
{
    const struct { float x, y, z, rhw; DWORD diffuse; float u, v; } verts[] = {
        {1, 1, 0.5f, 1, 0xffffffff, u, v},
        {31, 1, 0.5f, 1, 0xffffffff, u, v},
        {31, 31, 0.5f, 1, 0xffffffff, u, v},
        {1, 31, 0.5f, 1, 0xffffffff, u, v},
    };
    IDirect3DSurface8 *surf;
    D3DLOCKED_RECT lr;

    D(SetRenderState, D3DRS_ALPHABLENDENABLE, blend);
    D(Clear, 0, NULL, D3DCLEAR_TARGET, 0xff000000, 1.0f, 0);
    check(dev->lpVtbl->BeginScene(dev), "BeginScene");
    D(DrawPrimitiveUP, D3DPT_TRIANGLEFAN, 2, verts, sizeof *verts);
    check(dev->lpVtbl->EndScene(dev), "EndScene");
    D(GetBackBuffer, 0, 0, &surf);
    check(surf->lpVtbl->LockRect(surf, &lr, NULL, D3DLOCK_READONLY), "readback");
    const BYTE *px = (const BYTE *)lr.pBits + 15 * lr.Pitch + 15 * 4;
    uint32_t rgb = ((uint32_t)px[0] << 16) | ((uint32_t)px[1] << 8) | px[2];
    surf->lpVtbl->UnlockRect(surf);
    surf->lpVtbl->Release(surf);
    return rgb;
}

static unsigned spread8(unsigned x)
{
    x = (x | (x << 4)) & 0x0F0F;
    x = (x | (x << 2)) & 0x3333;
    return (x | (x << 1)) & 0x5555;
}

static uint32_t blend_over_black(uint32_t rgb, unsigned alpha)
{
    uint32_t result = 0;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        const uint32_t component = (rgb >> shift) & 255;
        result |= ((component * alpha + 127) / 255) << shift;
    }
    return result;
}

int main(int argc, char **argv)
{
    static const struct {
        unsigned input, offset, side;
        unsigned positions[3][2];
    } assets[] = {
        {1, 0x2ab400, 256, {{0, 0}, {128, 128}, {251, 250}}}, /* Front_UK.wad: title sky */
        {2, 0x178b00, 128, {{0, 0}, {32, 15}, {32, 32}}},    /* Global.wad: CLOD_SKY01 */
        {2, 0x188b00, 128, {{0, 0}, {15, 15}, {32, 15}}},    /* Global.wad: CLOD_SKY02 */
        {3, 0x7980, 64, {{0, 0}, {15, 15}, {30, 32}}},      /* Plant.wad: C#PARTICLE00 */
        {3, 0xb980, 64, {{0, 0}, {15, 15}, {30, 32}}},      /* Plant.wad: C#PARTICLE01 */
    };
    static unsigned char raw[256 * 256 * 4];
    FILE *f;
    D3DPRESENT_PARAMETERS pp = {.BackBufferWidth = 32, .BackBufferHeight = 32, .BackBufferCount = 1, .Windowed = TRUE};
    IDirect3DDevice8 *dev;
    IDirect3DTexture8 *src;
    D3DLOCKED_RECT lr;
    if (argc != 3 && argc != 4) {
        fprintf(stderr, "usage: %s FRONT_UK.WAD GLOBAL.WAD [PLANT.WAD]\n", argv[0]);
        return 2;
    }

    static const host_window_callbacks cb = {0};
    host_window *window = host_window_open(32, 32, "isolated PAL sky fixture", &cb);
    if (!window || !(pp.hDeviceWindow = host_window_present_target(window)))
        return 2;
    IDirect3D8 *d3d = xbox_Direct3DCreate8(0);
    check(d3d->lpVtbl->CreateDevice(d3d, 0, 1, pp.hDeviceWindow, 0, &pp, &dev), "CreateDevice");
    D(SetTextureStageState, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    D(SetTextureStageState, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    D(SetTextureStageState, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    D(SetTextureStageState, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    D(SetTextureStageState, 0, D3DTSS_MINFILTER, D3DTEXF_POINT);
    D(SetTextureStageState, 0, D3DTSS_MAGFILTER, D3DTEXF_POINT);
    D(SetTextureStageState, 0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
    D(SetTextureStageState, 0, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);
    D(SetRenderState, D3DRS_CULLMODE, D3DCULL_NONE);
    D(SetRenderState, D3DRS_ZENABLE, FALSE);
    D(SetRenderState, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    D(SetRenderState, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    D(SetVertexShader, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);

    int failures = 0;
    for (unsigned a = 0; a < sizeof assets / sizeof *assets; ++a) {
        if (assets[a].input >= (unsigned)argc)
            continue;
        if (!(f = fopen(argv[assets[a].input], "rb")))
            return 2;
        const unsigned side = assets[a].side;
        const size_t size = (size_t)side * side * 4;
        if (fseek(f, assets[a].offset, SEEK_SET) || fread(raw, size, 1, f) != 1)
            return 2;
        fclose(f);
        if (raw[0] != (a == 0 ? 255 : 0))
            return 2;

        D(CreateTexture, side, side, 1, 0, D3DFMT_R8G8B8A8, D3DPOOL_MANAGED, &src);
        check(src->lpVtbl->LockRect(src, 0, &lr, NULL, 0), "source lock");
        memcpy(lr.pBits, raw, size);
        check(src->lpVtbl->UnlockRect(src, 0), "source unlock");
        D(SetTexture, 0, (IDirect3DBaseTexture8 *)src);
        for (unsigned i = 0; i < 3; ++i) {
            const unsigned x = assets[a].positions[i][0], y = assets[a].positions[i][1];
            const BYTE *texel = raw + 4 * (spread8(x) | (spread8(y) << 1));
            const float u = (x + .5f) / side, v = (y + .5f) / side;
            const uint32_t expected = ((uint32_t)texel[3] << 16) | ((uint32_t)texel[2] << 8) | texel[1];
            const uint32_t blended_expected = blend_over_black(expected, texel[0]);
            const uint32_t copy = draw(dev, u, v, FALSE);
            const uint32_t blended = draw(dev, u, v, TRUE);
            printf("asset %u at %u,%u: expected %06x/A=%02x, copy %06x, alpha over black %06x (expected %06x)\n",
                   a, x, y, expected, texel[0], copy, blended, blended_expected);
            failures += copy != expected || blended != blended_expected;
        }
        D(SetTexture, 0, NULL);
        src->lpVtbl->Release(src);
    }
    return failures ? 1 : 0;
}
