#include "d3d8_internal.h"
#include "host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Invoke with imported shaders/haze.xpu and Textures/hazen.raw. The second
 * texture is a synthetic coordinate ramp in the game's texel-addressed format. */
static void check(HRESULT hr, const char *what)
{
    if (FAILED(hr)) {
        fprintf(stderr, "%s failed: 0x%08x\n", what, (unsigned)hr);
        exit(1);
    }
}

#define D(call, ...) check(dev->lpVtbl->call(dev, __VA_ARGS__), #call)

static void set_stock_pixel_shader(IDirect3DDevice8 *dev, const uint32_t *ps)
{
    static const unsigned words[][3] = {
        {0, D3DRS_PSALPHAINPUTS0, 8}, {8, D3DRS_PSFINALCOMBINERINPUTSABCD, 2},
        {10, D3DRS_PSCONSTANT0_0, 8}, {18, D3DRS_PSCONSTANT1_0, 8},
        {26, D3DRS_PSALPHAOUTPUTS0, 8}, {34, D3DRS_PSRGBINPUTS0, 8},
        {43, D3DRS_PSFINALCOMBINERCONSTANT0, 2}, {45, D3DRS_PSRGBOUTPUTS0, 8},
        {53, D3DRS_PSCOMBINERCOUNT, 1}, {55, D3DRS_PSDOTMAPPING, 2},
    };
    for (unsigned r = 0; r < sizeof words / sizeof *words; ++r)
        for (unsigned j = 0; j < words[r][2]; ++j)
            D(SetRenderState, words[r][1] + j, ps[words[r][0] + j]);
    D(SetRenderState, D3DRS_PSTEXTUREMODES, D3D8_PSTEXTUREMODES_XBOX | ps[54]);
    D(SetPixelShader, ps[53] & 15);
}

static unsigned draw(IDirect3DDevice8 *dev, DWORD scale)
{
    const struct { float x, y, z, rhw; DWORD diffuse; float u0, v0, u1, v1; } verts[] = {
        {1, 1, 0.5f, 1, 0xffffffff, 0.5f, 0.5f, 16.4f, 16.4f},
        {31, 1, 0.5f, 1, 0xffffffff, 0.5f, 0.5f, 16.4f, 16.4f},
        {31, 31, 0.5f, 1, 0xffffffff, 0.5f, 0.5f, 16.4f, 16.4f},
        {1, 31, 0.5f, 1, 0xffffffff, 0.5f, 0.5f, 16.4f, 16.4f},
    };
    IDirect3DSurface8 *surf;
    D3DLOCKED_RECT lr;
    uint32_t rgb;

    D(SetTextureStageState, 1, D3DTSS_BUMPENVMAT00, scale);
    D(SetTextureStageState, 1, D3DTSS_BUMPENVMAT11, scale);
    D(Clear, 0, NULL, D3DCLEAR_TARGET, 0xff020304, 1.0f, 0);
    check(dev->lpVtbl->BeginScene(dev), "BeginScene");
    D(DrawPrimitiveUP, D3DPT_TRIANGLEFAN, 2, verts, sizeof *verts);
    check(dev->lpVtbl->EndScene(dev), "EndScene");
    D(GetBackBuffer, 0, 0, &surf);
    check(surf->lpVtbl->LockRect(surf, &lr, NULL, D3DLOCK_READONLY), "readback");
    const BYTE *px = (const BYTE *)lr.pBits + 15 * lr.Pitch + 15 * 4;
    rgb = ((uint32_t)px[0] << 16) | ((uint32_t)px[1] << 8) | px[2];
    surf->lpVtbl->UnlockRect(surf);
    surf->lpVtbl->Release(surf);
    return rgb;
}

int main(int argc, char **argv)
{
    uint32_t ps[61];
    unsigned char raw[64 * 64 * 4];
    FILE *f;
    D3DPRESENT_PARAMETERS pp = {.BackBufferWidth = 32, .BackBufferHeight = 32, .BackBufferCount = 1, .Windowed = TRUE};
    IDirect3DDevice8 *dev;
    IDirect3DTexture8 *src, *ramp;
    D3DLOCKED_RECT lr;
    if (argc != 3 || !(f = fopen(argv[1], "rb")))
        return 2;
    if (fread(ps, sizeof *ps, 61, f) != 61 || fgetc(f) != EOF || ps[0] != 0x30425350)
        return 2;
    fclose(f);
    if (!(f = fopen(argv[2], "rb")) || fread(raw, sizeof raw, 1, f) != 1)
        return 2;
    fclose(f);

    unsigned k = 0;
    while (k < sizeof raw && !(raw[k] > 220 && raw[k] < 235 && raw[k+1] > 90 && raw[k+1] < 105 && raw[k+2] > 175 && raw[k+2] < 190 && raw[k+3] == 255))
        k += 4;
    if (k == sizeof raw)
        return 2;
    printf("using stock texel byte offset %u, [A,R,G,B] = %u,%u,%u,%u\n", k, raw[k], raw[k+1], raw[k+2], raw[k+3]);

    IDirect3D8 *d3d = xbox_Direct3DCreate8(0);
    static const host_window_callbacks cb = {0};
    host_window *window = host_window_open(32, 32, "isolated bump fixture", &cb);
    if (!window || !(pp.hDeviceWindow = host_window_present_target(window)))
        return 2;
    check(d3d->lpVtbl->CreateDevice(d3d, 0, 1, pp.hDeviceWindow, 0, &pp, &dev), "CreateDevice");
    D(CreateTexture, 64, 64, 1, 0, D3DFMT_B8G8R8A8, D3DPOOL_MANAGED, &src);
    check(src->lpVtbl->LockRect(src, 0, &lr, NULL, 0), "source lock");
    for (unsigned i = 0; i < 64 * 64; ++i)
        memcpy((BYTE *)lr.pBits + i * 4, raw + k, 4);
    check(src->lpVtbl->UnlockRect(src, 0), "source unlock");
    D(CreateTexture, 32, 32, 1, 0, D3DFMT_LIN_A8R8G8B8, D3DPOOL_MANAGED, &ramp);
    check(ramp->lpVtbl->LockRect(ramp, 0, &lr, NULL, 0), "ramp lock");
    for (unsigned y = 0; y < 32; ++y) {
        uint32_t *row = (uint32_t *)((BYTE *)lr.pBits + y * lr.Pitch);
        for (unsigned x = 0; x < 32; ++x)
            row[x] = 0xff000055 | ((x * 8) << 16) | ((y * 8) << 8);
    }
    check(ramp->lpVtbl->UnlockRect(ramp, 0), "ramp unlock");
    D(SetTexture, 0, (IDirect3DBaseTexture8 *)src);
    D(SetTexture, 1, (IDirect3DBaseTexture8 *)ramp);
    for (unsigned i = 0; i < 2; ++i) {
        D(SetTextureStageState, i, D3DTSS_TEXCOORDINDEX, i);
        D(SetTextureStageState, i, D3DTSS_MINFILTER, D3DTEXF_POINT);
        D(SetTextureStageState, i, D3DTSS_MAGFILTER, D3DTEXF_POINT);
        D(SetTextureStageState, i, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
        D(SetTextureStageState, i, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);
    }
    D(SetRenderState, D3DRS_CULLMODE, D3DCULL_NONE);
    D(SetRenderState, D3DRS_ZENABLE, FALSE);
    D(SetVertexShader, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX2);
    set_stock_pixel_shader(dev, ps + 1);
    const uint32_t zero = draw(dev, 0);
    const uint32_t on = draw(dev, 0x40800000);
    const uint32_t again = draw(dev, 0);
    D(SetTexture, 0, (IDirect3DBaseTexture8 *)ramp);
    const uint32_t fallback = draw(dev, 0x40800000);
    const unsigned expect_x = (unsigned)(16.4f + 4.0f * ((int)raw[k+3] - 256) / 127.0f);
    const unsigned expect_y = (unsigned)(16.4f + 4.0f * ((int)raw[k+2] - 256) / 127.0f);
    const uint32_t on_expected = 0x0055 | (8 * expect_x << 16) | (8 * expect_y << 8);
    printf("readback RGB no-bump=%06x bump4=%06x no-bump-again=%06x fallback=%06x; expected 808055 and %06x\n",
           zero, on, again, fallback, on_expected);

    D(SetTexture, 0, NULL);
    D(SetTexture, 1, NULL);
    src->lpVtbl->Release(src);
    ramp->lpVtbl->Release(ramp);
    /* Like the toolkit's replay tool, the host device/window live until exit. */
    return zero != 0x808055 || on != on_expected || again != zero || fallback != zero;
}
