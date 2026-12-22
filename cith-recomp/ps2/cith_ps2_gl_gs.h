#pragma once

#include "runtime/gs/gs_backend.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

struct GSRegisters;

extern "C" {
#include "pal-menu-paint.h"
#include "pal-sprite.h"
}

enum class CithPs2TwoDPlacement : uint8_t
{
    Auto = 0,
    Centre = 1,
    Left = 2,
    Right = 3,
    Raw = 4,
};

enum class CithPs2SpriteShader : uint8_t
{
    Stock = 0,
    WorldText = 1,
    Rescue = 2,
};

struct CithPs2CatMaterial
{
    uint32_t palette = 0;       // 1..9 (0 = stock)
    uint32_t mask = 0;          // PAL_MATERIAL_FUR | ACCENT | BLACK_ACCENT
    float time = 0.0f;
    float height = 480.0f;
    float eye[4]{0.0f, 0.0f, 1.0f, 1.0f};
    float invPartToScreen[16]{}; // column-major 4x4 inverse(mMatrixWorldToScreen * partMatrix)
    float opacity = 1.0f;
};

std::unique_ptr<GSRasterBackend> createCithPs2GlBackend(const GSRegisters *displayRegs);
void cithGlGsSetRenderConfig(int renderW, int renderH, bool widescreen16x9);
bool cithGlGsPresentToScreen(int screenW, int screenH);
// CITH_PS2_BENCH: per-batch render-thread timings since the last call, as one log line.
void cithGlGsFormatBench(char *buf, size_t size, double seconds);
// Diagnostics: records the GS stream of the next two presented frames (gs_ops.txt) and reads back
// render targets around every draw that samples a render target, into <dir>.
// scene: one line for the gs_ops.txt header (level, section, player position, flip).
bool cithGlGsRequestFrameDump(const char *dir, const char *scene = nullptr);
// CITH_PS2_GLHASH_FILE: per-game-frame hash of the GL op stream; marker = a "# text flip=N" line.
void cithGlGsHashMarker(const char *text);
void cithGlGsHashClose();
void cithGlGsShutdown();
void cithGlGsGetPresentRect(int &outX, int &outY, int &outW, int &outH);
void cithGlGsGetPresentInfo(int &outX, int &outY, int &outW, int &outH,
                            int &outDispW, int &outDispH,
                            int &outOrigX, int &outOrigY);

void cithGlGsSetTwoDPlacement(CithPs2TwoDPlacement mode);
CithPs2TwoDPlacement cithGlGsGetTwoDPlacement();

void cithGlGsSetCaptureFont1Texture(bool enable);
uint32_t cithGlGsGetFont1TextureHandle();
void cithGlGsSetCaptureBubbleTexture(bool enable);
uint32_t cithGlGsGetBubbleTextureHandle();
uint32_t cithGlGsCaptureActiveTex0AsBubble();

void cithGlGsSetCatMaterial(const CithPs2CatMaterial *mat);
void cithGlGsSetCatSectionMaskForTbp(uint32_t tbp0, uint32_t mask);

struct CithPs2VirtualTexMip
{
    uint32_t dbp = 0u;
    uint32_t dbw = 1u;
    uint32_t rrw = 0u;
    uint32_t rrh = 0u;
    uint64_t rawHash = 0u;
    std::shared_ptr<const std::vector<uint8_t>> bytes;
};

struct CithPs2VirtualTexBatch
{
    bool hasClut = false;
    uint32_t clutDbp = 0u;
    uint32_t clutRrw = 0u;
    uint32_t clutRrh = 0u;
    uint32_t clutPixels[256]{};
    uint32_t mipCount = 0u;
    CithPs2VirtualTexMip mips[3]{};
};

uint64_t cithGlGsHashBytes64(const uint8_t *data, size_t len);
void cithGlGsVirtualTexUpload(CithPs2VirtualTexBatch &&batch);

// P7: Native GPU vertex-shader draws for VU1 level/object programs (bypassing AOT transform,
// XGKICK, GIF packing, and GS-frontend vertex expansion). Disabled when CITH_PS2_NATIVE_VU1=0.
struct CithPs2NativeVu1Vert
{
    float px, py, pz;
    float u, v;
    uint8_t r, g, b, a;
};
static_assert(sizeof(CithPs2NativeVu1Vert) == 24u, "CithPs2NativeVu1Vert must be packed 24 bytes");

struct CithPs2NativeVu1Header
{
    float mat[16];
    uint32_t primReg;
    uint8_t hasPre;
    uint8_t flags; // bit 0: is2ndPass, bit 1: isXyzf2 (r2 == 0x04, Z shifted >> 4)
    uint16_t vertCount;
};
static_assert(sizeof(CithPs2NativeVu1Header) == 72u, "CithPs2NativeVu1Header must be 72 bytes");

bool cithGlGsNativeVu1Enabled();
void cithGlGsSubmitNativeVu1(std::vector<uint8_t> &&packet);

void cithGlGsDrawMenuQuads2D(const PalMenuVertex *verts, unsigned count);

// Native movie picture (YUV 4:2:0, BT.601 limited range) drawn into framebuffer `fbp` at GS pixel
// (x, y), in stream order with the guest's own GS work. With upload=false the planes are not read and
// the picture uploaded last is drawn again (the guest alternates two framebuffers per picture).
struct CithPs2MovieFrame
{
    uint32_t fbp = 0;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    const uint8_t *planeY = nullptr;
    const uint8_t *planeU = nullptr;
    const uint8_t *planeV = nullptr;
    bool upload = true;
};
void cithGlGsDrawMovieFrame(const CithPs2MovieFrame &frame);

void cithGlGsSetSpriteShader(CithPs2SpriteShader shader, float rescueSeconds = 0.0f);
bool cithGlGsDrawSprites3D(uint32_t texHandle, const float viewToScreen[16],
                           float depthBias, const PalSpriteQuad *quads,
                           unsigned count, bool overlay);

bool cithGlGsPreviewBegin();
// Fraction of the 640x480 preview area the profile Cat is drawn into, so it renders at Xbox's fixed 640x480
// target size whatever the internal resolution (the composite samples the same corner).
float cithGlGsPreviewScale();
bool cithGlGsPreviewEnd(float centerX, float bottomY, float height);
