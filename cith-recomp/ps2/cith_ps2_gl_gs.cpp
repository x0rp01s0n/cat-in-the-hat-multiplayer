#include "cith_ps2_gl_gs.h"
#include "cith_settings.h"
#include "pal-menu-paint.h"
#include "pal-sprite.h"

#include "external/glad.h"
#include "rlgl.h"
#include "runtime/gs/ps2_gs_common.h"
#include "runtime/gs/ps2_gs_memory.h"
#include "runtime/gs/ps2_gs_psmct16.h"
#include "runtime/gs/ps2_gs_psmct32.h"
#include "runtime/gs/ps2_gs_psmt4.h"
#include "runtime/gs/ps2_gs_psmt8.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_bench.h"
#include "runtime/ps2_pipeline.h"

uint64_t ps2_get_gs_flip_count() noexcept;

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <filesystem>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <type_traits>
#include <vector>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <vector>

#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#endif
#ifndef GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#endif

struct GsPackedStripState
{
    GSVertex *vtxQueue;
    int *vtxCount;
    int *vtxIndex;
    float *curS;
    float *curT;
    float *curQ;
    uint16_t *curU;
    uint16_t *curV;
    uint8_t *curR;
    uint8_t *curG;
    uint8_t *curB;
    uint8_t *curA;
    uint8_t *curFog;
};

using GsSubmitPackedStripCallback = void (*)(GSRasterBackend *backend,
                                             const GSDrawState &state,
                                             const uint8_t *payload,
                                             uint32_t nloop,
                                             uint32_t nreg,
                                             const uint8_t *regs,
                                             const GsPackedStripState &gsState);
void ps2_set_gs_submit_packed_strip_callback(GSRasterBackend *owner, GsSubmitPackedStripCallback cb);
void ps2_clear_gs_submit_packed_strip_callback(GSRasterBackend *owner);
void ps2_acquire_recycled_presentation_pixels(std::vector<uint8_t> &out);
bool ps2_gs_apply_native_prim_and_get_state(bool hasPre, uint32_t primReg, GSDrawState &outState);

namespace
{
    constexpr uint32_t kHostFrameWidth = 640u;
    constexpr uint32_t kHostFrameHeight = 512u;
    constexpr uint32_t kDefaultDisplayWidth = 640u;
    constexpr uint32_t kDefaultDisplayHeight = 448u;
    constexpr uint32_t kVramPageCount = GSMem::MEMORY_SIZE / GSMem::TexturePageCache::kPageSize; // 512

    class CithPs2GlBackend;
    std::atomic<CithPs2GlBackend *> g_activeGlBackend{nullptr};
    // CITH_PS2_GLHASH_FILE: one line per game frame (DISPFB flip) with a hash of the recorded GL op stream.
    FILE *g_glHashFile = nullptr;
    std::mutex g_glHashFileMutex;
    std::atomic<int> g_desiredRenderW{1280};
    std::atomic<int> g_desiredRenderH{720};
    std::atomic<bool> g_desiredWidescreen{true};
    std::atomic<int> g_presentDstX{0};
    std::atomic<int> g_presentDstY{0};
    std::atomic<int> g_presentDstW{1280};
    std::atomic<int> g_presentDstH{720};
    std::atomic<int> g_presentDispW{640};
    std::atomic<int> g_presentDispH{512};
    std::atomic<int> g_presentOrigX{0};
    std::atomic<int> g_presentOrigY{0};
    constexpr uint32_t kFboTexFlag = 0x80000000u;
    // CITH_PS2_BENCH: where the render thread spends a host frame (microseconds summed since last read).
    std::atomic<uint64_t> g_benchLockUs{0}, g_benchExecUs{0}, g_benchPresentUs{0}, g_benchScreenUs{0};
    std::atomic<uint64_t> g_benchCalls{0}, g_benchOps{0}, g_benchTexUploads{0}, g_benchTexDeletes{0}, g_benchBlitBytes{0};
    inline uint64_t benchNowUs()
    {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch())
                                         .count());
    }
    // With kFboTexFlag: the draw samples the render target it writes to (GS feedback, e.g. HEATHAZE_RenderIndirect
    // distorting the frame drawn so far). The draw reads a copy of the target taken just before it.
    constexpr uint32_t kFboSelfFlag = 0x40000000u;
    constexpr uint32_t kPreviewFbp = 0x1FEu;
    constexpr uint32_t kPreviewZbp = 0x1FFu;
    constexpr uint32_t kNoSlot = 0xFFFFFFFFu;
    constexpr size_t kMaxCachedTextures = 8192u;

    // Minimal PNG writer (stored deflate blocks) for the F11 frame dump; no external deps.
    uint32_t dumpCrc32(const uint8_t *p, size_t n, uint32_t crc = 0xFFFFFFFFu)
    {
        static uint32_t table[256];
        static bool init = false;
        if (!init)
        {
            for (uint32_t i = 0; i < 256u; ++i)
            {
                uint32_t c = i;
                for (int k = 0; k < 8; ++k)
                    c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
                table[i] = c;
            }
            init = true;
        }
        for (size_t i = 0; i < n; ++i)
            crc = table[(crc ^ p[i]) & 0xFFu] ^ (crc >> 8);
        return crc;
    }

    bool writePngFile(const std::string &path, const uint8_t *pixels, uint32_t w, uint32_t h, uint32_t channels)
    {
        // channels: 1 = gray, 3 = RGB. Rows top-to-bottom.
        std::vector<uint8_t> raw;
        const size_t stride = static_cast<size_t>(w) * channels;
        raw.reserve((stride + 1u) * h);
        for (uint32_t y = 0; y < h; ++y)
        {
            raw.push_back(0u);
            raw.insert(raw.end(), pixels + y * stride, pixels + (y + 1u) * stride);
        }
        std::vector<uint8_t> z;
        z.push_back(0x78u);
        z.push_back(0x01u);
        uint32_t s1 = 1u, s2 = 0u;
        for (uint8_t b : raw)
        {
            s1 = (s1 + b) % 65521u;
            s2 = (s2 + s1) % 65521u;
        }
        size_t pos = 0;
        do
        {
            const size_t len = std::min<size_t>(65535u, raw.size() - pos);
            const bool last = (pos + len == raw.size());
            z.push_back(last ? 1u : 0u);
            z.push_back(static_cast<uint8_t>(len & 0xFFu));
            z.push_back(static_cast<uint8_t>(len >> 8));
            z.push_back(static_cast<uint8_t>(~len & 0xFFu));
            z.push_back(static_cast<uint8_t>((~len >> 8) & 0xFFu));
            z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(pos), raw.begin() + static_cast<std::ptrdiff_t>(pos + len));
            pos += len;
        } while (pos < raw.size());
        const uint32_t adler = (s2 << 16) | s1;
        for (int i = 3; i >= 0; --i)
            z.push_back(static_cast<uint8_t>(adler >> (i * 8)));

        FILE *f = std::fopen(path.c_str(), "wb");
        if (!f)
            return false;
        auto be32 = [](uint8_t *d, uint32_t v) { d[0] = uint8_t(v >> 24); d[1] = uint8_t(v >> 16); d[2] = uint8_t(v >> 8); d[3] = uint8_t(v); };
        auto chunk = [&](const char *type, const uint8_t *data, size_t len) {
            uint8_t hdr[8];
            be32(hdr, static_cast<uint32_t>(len));
            std::memcpy(hdr + 4, type, 4);
            std::fwrite(hdr, 1, 8, f);
            if (len)
                std::fwrite(data, 1, len, f);
            uint32_t crc = dumpCrc32(hdr + 4, 4);
            crc = dumpCrc32(data, len, crc) ^ 0xFFFFFFFFu;
            uint8_t c[4];
            be32(c, crc);
            std::fwrite(c, 1, 4, f);
        };
        static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
        std::fwrite(sig, 1, 8, f);
        uint8_t ihdr[13];
        be32(ihdr, w);
        be32(ihdr + 4, h);
        ihdr[8] = 8u;
        ihdr[9] = (channels == 1u) ? 0u : 2u;
        ihdr[10] = ihdr[11] = ihdr[12] = 0u;
        chunk("IHDR", ihdr, 13);
        chunk("IDAT", z.data(), z.size());
        chunk("IEND", nullptr, 0);
        std::fclose(f);
        return true;
    }

    // Writes <path> as opaque RGB and <path minus .png>_alpha.png as the raw alpha channel.
    void writeDumpPng(const std::string &path, const std::vector<uint8_t> &rgba, uint32_t w, uint32_t h)
    {
        const size_t n = static_cast<size_t>(w) * h;
        if (rgba.size() < n * 4u)
            return;
        std::vector<uint8_t> rgb(n * 3u), alpha(n);
        for (size_t i = 0; i < n; ++i)
        {
            rgb[i * 3u + 0u] = rgba[i * 4u + 0u];
            rgb[i * 3u + 1u] = rgba[i * 4u + 1u];
            rgb[i * 3u + 2u] = rgba[i * 4u + 2u];
            alpha[i] = rgba[i * 4u + 3u];
        }
        writePngFile(path, rgb.data(), w, h, 3u);
        std::string alphaPath = path;
        if (alphaPath.size() > 4u)
            alphaPath.resize(alphaPath.size() - 4u);
        alphaPath += "_alpha.png";
        writePngFile(alphaPath, alpha.data(), w, h, 1u);
    }

    inline uint64_t fnv1a64Update(uint64_t h, uint64_t v)
    {
        h ^= v;
        h *= 0x100000001B3ull;
        return h;
    }

    // Fast 64-bit mixing hash (~8 GB/s on AVX2/x86-64).
    inline uint64_t hashBytes64(const uint8_t *data, size_t len, uint64_t seed = 0xCBF29CE484222325ull)
    {
        uint64_t h1 = seed ^ (len * 0x9E3779B97F4A7C15ull);
        uint64_t h2 = seed ^ 0x517CC1B727220A95ull;
        size_t i = 0;
        for (; i + 16 <= len; i += 16)
        {
            uint64_t w0, w1;
            std::memcpy(&w0, data + i, 8);
            std::memcpy(&w1, data + i + 8, 8);
            h1 = (h1 ^ w0) * 0x9E3779B185EBCA87ull;
            h2 = (h2 ^ w1) * 0xC2B2AE3D27D4EB4Full;
        }
        uint64_t h = h1 ^ (h2 * 0x165667B19E3779F9ull);
        for (; i + 8 <= len; i += 8)
        {
            uint64_t w;
            std::memcpy(&w, data + i, 8);
            h = (h ^ w) * 0x9E3779B185EBCA87ull;
        }
        for (; i < len; ++i)
        {
            h = (h ^ data[i]) * 0x100000001B3ull;
        }
        h ^= h >> 33;
        h *= 0xFF51AFD7ED558CCDull;
        h ^= h >> 33;
        return h;
    }

    inline float fabsQ(float q)
    {
        return (std::fabs(q) > 1.0e-8f) ? q : 1.0f;
    }

    inline uint32_t Rgba5551ToRgba8888(uint16_t c)
    {
        const uint32_t r = ((c >> 0) & 0x1Fu) << 3;
        const uint32_t g = ((c >> 5) & 0x1Fu) << 3;
        const uint32_t b = ((c >> 10) & 0x1Fu) << 3;
        const uint32_t a = ((c >> 15) & 0x01u) << 7;
        return r | (g << 8) | (b << 16) | (a << 24);
    }

    inline uint32_t applyTexa(const GSTexaReg &texa, uint8_t psm, uint32_t texel)
    {
        if (psm == GS_PSM_CT32)
            return texel;

        const uint8_t r = static_cast<uint8_t>(texel & 0xFFu);
        const uint8_t g = static_cast<uint8_t>((texel >> 8) & 0xFFu);
        const uint8_t b = static_cast<uint8_t>((texel >> 16) & 0xFFu);
        const bool rgbZero = (r == 0u && g == 0u && b == 0u);
        uint8_t a = static_cast<uint8_t>((texel >> 24) & 0xFFu);

        switch (psm)
        {
        case GS_PSM_CT24:
            a = (texa.aem && rgbZero) ? 0u : texa.ta0;
            break;
        case GS_PSM_CT16:
        case GS_PSM_CT16S:
            if ((a & 0x80u) != 0u)
                a = texa.ta1;
            else
                a = (texa.aem && rgbZero) ? 0u : texa.ta0;
            break;
        default:
            break;
        }

        return (texel & 0x00FFFFFFu) | (static_cast<uint32_t>(a) << 24);
    }

    inline bool isFourBitIndexedPsm(uint8_t psm)
    {
        return psm == GS_PSM_T4 || psm == GS_PSM_T4HL || psm == GS_PSM_T4HH;
    }

    inline bool isEightBitIndexedPsm(uint8_t psm)
    {
        return psm == GS_PSM_T8 || psm == GS_PSM_T8H;
    }

    inline uint32_t swizzleClutIndexCSM1(uint32_t index)
    {
        return (index & ~0x18u) | ((index & 0x08u) << 1u) | ((index & 0x10u) >> 1u);
    }

    struct PageSpan
    {
        uint32_t first = 0;
        uint32_t count = 0;
    };

    void psmPageShift(uint32_t psm, uint32_t &widthShift, uint32_t &heightShift)
    {
        switch (psm)
        {
        case GS_PSM_CT16:
        case GS_PSM_CT16S:
        case GS_PSM_Z16:
        case GS_PSM_Z16S:
            widthShift = 6u;
            heightShift = 6u;
            break;
        case GS_PSM_T8:
            widthShift = 7u;
            heightShift = 6u;
            break;
        case GS_PSM_T4:
            widthShift = 7u;
            heightShift = 7u;
            break;
        default:
            widthShift = 6u;
            heightShift = 5u;
            break;
        }
    }

    PageSpan pageSpan(uint32_t baseBlock, uint32_t bw, uint32_t psm, uint32_t x, uint32_t y, uint32_t maxX, uint32_t maxY)
    {
        uint32_t widthShift = 6u;
        uint32_t heightShift = 5u;
        psmPageShift(psm, widthShift, heightShift);
        const uint64_t stride = std::max<uint64_t>(1ull, (static_cast<uint64_t>(std::max<uint32_t>(bw, 1u)) * 64u) >> widthShift);
        const uint64_t first = baseBlock / 32u + (y >> heightShift) * stride + (x >> widthShift);
        uint64_t spill = ((baseBlock % 32u) != 0u) ? 1ull : 0ull;
        // Exact non-spilling fast check for small 16x16 CLUT blocks (e.g. 0x3DF0 inside page 495):
        // in CT32/CT24/CT16/CT16S, x<16 && y<16 only touches block offsets <= 3 from baseBlock.
        if (spill != 0ull && maxX < 16u && maxY < 16u &&
            (psm == GS_PSM_CT32 || psm == GS_PSM_CT24 || psm == GS_PSM_CT16 || psm == GS_PSM_CT16S) &&
            (baseBlock % 32u) + 4u <= 32u)
        {
            spill = 0ull;
        }
        const uint64_t last = baseBlock / 32u + (maxY >> heightShift) * stride + (maxX >> widthShift) + spill;
        PageSpan span{};
        span.first = static_cast<uint32_t>(first % kVramPageCount);
        span.count = static_cast<uint32_t>(std::min<uint64_t>(last - first + 1u, kVramPageCount));
        return span;
    }

    // GS local memory is 4 MiB = 16384 blocks of 256 bytes.
    constexpr uint32_t kVramBlockCount = GSMem::MEMORY_SIZE / 256u;

    // Block (256-byte unit of GS local memory) holding pixel (x,y) of a buffer at block address bp.
    inline uint32_t gsBlockOf(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
    {
        uint32_t byteAddr = 0u;
        switch (psm)
        {
        case GS_PSM_CT16:  byteAddr = GSPSMCT16::addrPSMCT16(bp, bw, x, y); break;
        case GS_PSM_CT16S: byteAddr = GSPSMCT16::addrPSMCT16S(bp, bw, x, y); break;
        case GS_PSM_T8:    byteAddr = GSPSMT8::addrPSMT8(bp, bw, x, y); break;
        case GS_PSM_T4:    byteAddr = GSPSMT4::addrPSMT4(bp, bw, x, y) >> 1u; break; // nibble address
        default:           byteAddr = GSPSMCT32::addrPSMCT32(bp, bw, x, y); break; // CT32/CT24/T8H/T4HL/T4HH
        }
        return (byteAddr >> 8u) % kVramBlockCount;
    }

    // Pixel dimensions of one GS block for a pixel storage mode.
    inline void gsBlockDims(uint32_t psm, uint32_t &w, uint32_t &h)
    {
        switch (psm)
        {
        case GS_PSM_CT16:
        case GS_PSM_CT16S: w = 16u; h = 8u; break;
        case GS_PSM_T8:    w = 16u; h = 16u; break;
        case GS_PSM_T4:    w = 32u; h = 16u; break;
        default:           w = 8u;  h = 8u;  break;
        }
    }

    uint32_t transferByteSize(uint8_t dpsm, uint32_t totalPixels)
    {
        switch (dpsm)
        {
        case GS_PSM_CT32:
        case GS_PSM_Z32:
            return totalPixels * 4u;
        case GS_PSM_CT24:
        case GS_PSM_Z24:
            return totalPixels * 3u;
        case GS_PSM_CT16:
        case GS_PSM_CT16S:
        case GS_PSM_Z16:
        case GS_PSM_Z16S:
            return totalPixels * 2u;
        case GS_PSM_T8:
        case GS_PSM_T8H:
            return totalPixels;
        case GS_PSM_T4:
        case GS_PSM_T4HL:
        case GS_PSM_T4HH:
            return (totalPixels + 1u) / 2u;
        default:
            return 0u;
        }
    }

    void decodeDisplaySize(uint64_t display64, uint32_t &outWidth, uint32_t &outHeight)
    {
        const uint32_t dw = static_cast<uint32_t>((display64 >> 32) & 0x0FFFu);
        const uint32_t dh = static_cast<uint32_t>((display64 >> 44) & 0x07FFu);
        const uint32_t magh = static_cast<uint32_t>((display64 >> 23) & 0x0Fu);

        outWidth = (dw + 1u) / (magh + 1u);
        outHeight = dh + 1u;
        if (outWidth < 64u || outHeight < 64u)
        {
            outWidth = kDefaultDisplayWidth;
            outHeight = kDefaultDisplayHeight;
        }
        outWidth = std::min<uint32_t>(outWidth, kHostFrameWidth);
        outHeight = std::min<uint32_t>(outHeight, kHostFrameHeight);
    }

    GSFrameReg decodeDisplayFrame(uint64_t dispfb64)
    {
        GSFrameReg frame{};
        frame.fbp = static_cast<uint32_t>(dispfb64 & 0x1FFu);
        frame.fbw = static_cast<uint32_t>((dispfb64 >> 9) & 0x3Fu);
        frame.psm = static_cast<uint8_t>((dispfb64 >> 15) & 0x1Fu);
        return frame;
    }

    struct GSDisplayReadOrigin
    {
        uint32_t x = 0u;
        uint32_t y = 0u;
    };

    GSDisplayReadOrigin decodeDisplayReadOrigin(uint64_t dispfb64)
    {
        return {
            static_cast<uint32_t>((dispfb64 >> 32) & 0x7FFu),
            static_cast<uint32_t>((dispfb64 >> 43) & 0x7FFu)};
    }

    bool hasDisplaySetup(uint64_t display64, const GSFrameReg &frame)
    {
        const uint32_t dw = static_cast<uint32_t>((display64 >> 32) & 0x0FFFu);
        const uint32_t dh = static_cast<uint32_t>((display64 >> 44) & 0x07FFu);
        const uint32_t magh = static_cast<uint32_t>((display64 >> 23) & 0x0Fu);
        return frame.fbw != 0u || dw != 0u || dh != 0u || magh != 0u;
    }

    struct GSPmodeState
    {
        bool enableCrt1 = false;
        bool enableCrt2 = false;
        bool mmod = false;
        bool amod = false;
        bool slbg = false;
        uint8_t alp = 0u;
    };

    GSPmodeState decodePmode(uint64_t pmode64)
    {
        return {
            (pmode64 & 0x1ull) != 0ull,
            (pmode64 & 0x2ull) != 0ull,
            ((pmode64 >> 5) & 0x1ull) != 0ull,
            ((pmode64 >> 6) & 0x1ull) != 0ull,
            ((pmode64 >> 7) & 0x1ull) != 0ull,
            static_cast<uint8_t>((pmode64 >> 8) & 0xFFu)};
    }

    uint8_t blendPresentationChannel(uint8_t src, uint8_t dst, uint32_t factor)
    {
        const int delta = static_cast<int>(src) - static_cast<int>(dst);
        return GSInternal::clampU8(static_cast<int>(dst) + ((delta * static_cast<int>(factor)) / 255));
    }

    void normalizePresentationAlpha(std::vector<uint8_t> &pixels, uint32_t width, uint32_t height)
    {
        for (uint32_t y = 0; y < height; ++y)
        {
            uint32_t *row32 = reinterpret_cast<uint32_t *>(pixels.data() + y * kHostFrameWidth * 4u);
            for (uint32_t x = 0; x < width; ++x)
                row32[x] |= 0xFF000000u;
        }
    }

    inline double zMaxForPsm(uint8_t zpsm)
    {
        switch (zpsm)
        {
        case GS_PSM_Z32:
            return 4294967295.0;
        case GS_PSM_Z24:
            return 16777215.0;
        case GS_PSM_Z16:
        case GS_PSM_Z16S:
            return 65535.0;
        default:
            return 16777215.0;
        }
    }

    // std::allocator value-initializes on resize(): every resize() of a staging vector zero-filled
    // memory that the caller overwrites right away (SubmitPackedStrip reserved 3 vertices per GIF
    // loop that way). This allocator default-initializes instead, so resize() leaves it as is.
    template <typename T>
    struct NoInitAllocator : std::allocator<T>
    {
        template <typename U>
        struct rebind
        {
            using other = NoInitAllocator<U>;
        };
        NoInitAllocator() = default;
        template <typename U>
        NoInitAllocator(const NoInitAllocator<U> &) noexcept {}
        template <typename U>
        void construct(U *p) noexcept(std::is_nothrow_default_constructible_v<U>)
        {
            ::new (static_cast<void *>(p)) U;
        }
        template <typename U, typename... Args>
        void construct(U *p, Args &&...args)
        {
            ::new (static_cast<void *>(p)) U(std::forward<Args>(args)...);
        }
    };
    template <typename T>
    using NoInitVector = std::vector<T, NoInitAllocator<T>>;

    struct GlVertex
    {
        float x, y, z;
        float s, t, q;
        uint8_t r, g, b, a;
        float fog;
    };

    struct GlDrawState
    {
        uint32_t fbp = 0;
        uint32_t zbp = 0;
        uint32_t fbmsk = 0;
        uint8_t fpsm = 0;
        uint8_t zpsm = 0;
        uint8_t zmask = 0;
        uint8_t ztst = 1;
        uint8_t ate = 0;
        uint8_t atst = 1;
        uint8_t aref = 0;
        uint8_t afail = 0;
        uint8_t abe = 0;
        uint8_t pabe = 0;
        uint8_t fba = 0;
        uint8_t fge = 0;
        uint8_t fogR = 0;
        uint8_t fogG = 0;
        uint8_t fogB = 0;
        uint8_t tme = 0;
        uint8_t fst = 0;
        uint8_t tfx = 0;
        uint8_t tcc = 0;
        uint8_t linear = 0;
        uint8_t wrapU = 0;
        uint8_t wrapV = 0;
        uint16_t minU = 0;
        uint16_t maxU = 0;
        uint16_t minV = 0;
        uint16_t maxV = 0;
        uint16_t texW = 1;
        uint16_t texH = 1;
        uint16_t sx0 = 0;
        uint16_t sy0 = 0;
        uint16_t sx1 = 639;
        uint16_t sy1 = 511;
        uint64_t alphaReg = 0;
        uint32_t texHandle = 0;
        uint32_t catMatSlot = 0;

        bool operator==(const GlDrawState &o) const
        {
            return fbp == o.fbp && zbp == o.zbp && fbmsk == o.fbmsk &&
                   fpsm == o.fpsm && zpsm == o.zpsm && zmask == o.zmask && ztst == o.ztst &&
                   ate == o.ate && atst == o.atst && aref == o.aref && afail == o.afail &&
                   abe == o.abe && pabe == o.pabe && fba == o.fba &&
                   fge == o.fge && fogR == o.fogR && fogG == o.fogG && fogB == o.fogB &&
                   tme == o.tme && fst == o.fst && tfx == o.tfx && tcc == o.tcc &&
                   linear == o.linear && wrapU == o.wrapU && wrapV == o.wrapV &&
                   minU == o.minU && maxU == o.maxU && minV == o.minV && maxV == o.maxV &&
                   texW == o.texW && texH == o.texH &&
                   sx0 == o.sx0 && sy0 == o.sy0 && sx1 == o.sx1 && sy1 == o.sy1 &&
                   alphaReg == o.alphaReg && texHandle == o.texHandle && catMatSlot == o.catMatSlot;
        }
    };

    struct GlCatMaterialParams
    {
        CithPs2CatMaterial mat{};
        float ofx = 1728.0f;
        float ofy = 1808.0f;
        float zMax = 16777215.0f;

        bool sameAs(const GlCatMaterialParams &o) const
        {
            return mat.palette == o.mat.palette &&
                   mat.mask == o.mat.mask &&
                   mat.time == o.mat.time &&
                   mat.height == o.mat.height &&
                   mat.opacity == o.mat.opacity &&
                   ofx == o.ofx && ofy == o.ofy && zMax == o.zMax &&
                   std::memcmp(mat.eye, o.mat.eye, sizeof(mat.eye)) == 0 &&
                   std::memcmp(mat.invPartToScreen, o.mat.invPartToScreen, sizeof(mat.invPartToScreen)) == 0;
        }
    };

    struct GlTexUpload
    {
        uint32_t handle = 0;
        uint16_t width = 0;
        uint16_t height = 0;
        std::vector<uint8_t> rgba;
    };

    struct GlNativeVu1DrawParams
    {
        float mat[16];
        float ofx = 0.0f;
        float ofy = 0.0f;
        float invZMax = 0.0f;
        uint32_t primMode = 0u;
    };

    struct GlOp
    {
        enum class Kind : uint8_t
        {
            Draw,
            NativeVu1Draw,
            ClearFb,
            BlitVramToFb,
            MenuQuads2D,
            CompositePreview2D,
            CustomSprite3D,
            DumpReadback,
            // Native movie picture: Y, U, V planes at blitDataOffset (if movieUpload), drawn to
            // blitX/blitY with size blitW x blitH.
            MovieYuv,
        };
        Kind kind = Kind::Draw;
        GlDrawState state{};
        uint32_t firstVertex = 0;
        uint32_t vertexCount = 0;
        uint32_t nativeDrawSlot = 0;
        uint32_t clearRgba = 0;
        bool clearDepth = false;
        CithPs2SpriteShader spriteShader = CithPs2SpriteShader::Stock;
        bool spriteOverlay = false;
        float rescueTime = 0.0f;
        uint32_t blitX = 0;
        uint32_t blitY = 0;
        uint32_t blitW = 0;
        uint32_t blitH = 0;
        uint32_t blitDataOffset = 0;
        bool movieUpload = false;
        // F11 frame dump: id of this op in gs_ops.txt; dumpSnap = read back the render target
        // before/after the op (and its FBO texture source) at native 640x512.
        uint32_t dumpId = 0;
        bool dumpSnap = false;
        bool selfFeedbackBarrier = false;
    };

    // EE staging hand-off: try to pass staged vertices to the render thread from this size on,
    // and copy them over even if it has not taken the previous batch yet from kStagingForceVerts.
    constexpr size_t kStagingHandOffVerts = 8192u;
    constexpr size_t kStagingForceVerts = 256u << 10;
    constexpr size_t kMaxSharedBatchVerts = 512u << 10;
    constexpr size_t kMaxSharedBatchOps = 131072u;

    struct GlCommandBatch
    {
        NoInitVector<GlVertex> verts;
        NoInitVector<CithPs2NativeVu1Vert> nativeVerts;
        std::vector<GlNativeVu1DrawParams> nativeDraws;
        std::vector<GlOp> ops;
        std::vector<GlTexUpload> texUploads;
        std::vector<uint32_t> texDeletes;
        NoInitVector<uint8_t> blitPixels;
        std::vector<GlCatMaterialParams> catMaterials;

        size_t totalVerts() const
        {
            return verts.size() + nativeVerts.size();
        }

        void shrinkIfOversized()
        {
            if (verts.capacity() > kMaxSharedBatchVerts * 2u)
                NoInitVector<GlVertex>().swap(verts);
            if (nativeVerts.capacity() > kMaxSharedBatchVerts * 2u)
                NoInitVector<CithPs2NativeVu1Vert>().swap(nativeVerts);
            if (nativeDraws.capacity() > kMaxSharedBatchOps * 2u)
                std::vector<GlNativeVu1DrawParams>().swap(nativeDraws);
            if (ops.capacity() > kMaxSharedBatchOps * 2u)
                std::vector<GlOp>().swap(ops);
        }

        bool empty() const
        {
            return ops.empty() && texUploads.empty() && texDeletes.empty();
        }

        void clear()
        {
            verts.clear();
            nativeVerts.clear();
            nativeDraws.clear();
            ops.clear();
            texUploads.clear();
            texDeletes.clear();
            blitPixels.clear();
            catMaterials.clear();
        }

        void appendFrom(GlCommandBatch &src)
        {
            if (src.empty())
                return;
            if (ops.empty() && verts.empty() && nativeVerts.empty() && nativeDraws.empty() &&
                texUploads.empty() && texDeletes.empty() && blitPixels.empty() && catMaterials.empty())
            {
                // Nothing queued yet: take src's buffers as they are (all offsets already start at 0)
                // instead of copying every vertex; src keeps this batch's empty buffers and capacity.
                verts.swap(src.verts);
                nativeVerts.swap(src.nativeVerts);
                nativeDraws.swap(src.nativeDraws);
                ops.swap(src.ops);
                texUploads.swap(src.texUploads);
                texDeletes.swap(src.texDeletes);
                blitPixels.swap(src.blitPixels);
                catMaterials.swap(src.catMaterials);
                return;
            }
            if (!src.texUploads.empty())
            {
                for (auto &u : src.texUploads)
                    texUploads.push_back(std::move(u));
            }
            if (!src.texDeletes.empty())
            {
                texDeletes.insert(texDeletes.end(), src.texDeletes.begin(), src.texDeletes.end());
            }
            const uint32_t vertBase = static_cast<uint32_t>(verts.size());
            const uint32_t nativeVertBase = static_cast<uint32_t>(nativeVerts.size());
            const uint32_t nativeDrawBase = static_cast<uint32_t>(nativeDraws.size());
            const uint32_t blitBase = static_cast<uint32_t>(blitPixels.size());
            const uint32_t catBase = static_cast<uint32_t>(catMaterials.size());
            if (!src.verts.empty())
                verts.insert(verts.end(), src.verts.begin(), src.verts.end());
            if (!src.nativeVerts.empty())
                nativeVerts.insert(nativeVerts.end(), src.nativeVerts.begin(), src.nativeVerts.end());
            if (!src.nativeDraws.empty())
                nativeDraws.insert(nativeDraws.end(), src.nativeDraws.begin(), src.nativeDraws.end());
            if (!src.blitPixels.empty())
                blitPixels.insert(blitPixels.end(), src.blitPixels.begin(), src.blitPixels.end());
            if (!src.catMaterials.empty())
                catMaterials.insert(catMaterials.end(), src.catMaterials.begin(), src.catMaterials.end());
            for (const GlOp &srcOp : src.ops)
            {
                GlOp op = srcOp;
                if (op.state.catMatSlot != 0u)
                    op.state.catMatSlot += catBase;
                const bool usesVerts = (op.kind == GlOp::Kind::Draw ||
                                        op.kind == GlOp::Kind::MenuQuads2D ||
                                        op.kind == GlOp::Kind::CompositePreview2D ||
                                        op.kind == GlOp::Kind::CustomSprite3D);
                if (op.kind == GlOp::Kind::Draw &&
                    !op.selfFeedbackBarrier &&
                    !ops.empty() &&
                    ops.back().kind == GlOp::Kind::Draw &&
                    !ops.back().selfFeedbackBarrier &&
                    ops.back().state == op.state &&
                    ops.back().firstVertex + ops.back().vertexCount == vertBase + op.firstVertex)
                {
                    ops.back().vertexCount += op.vertexCount;
                    ops.back().dumpSnap = ops.back().dumpSnap || op.dumpSnap;
                    if (ops.back().dumpId == 0u)
                        ops.back().dumpId = op.dumpId;
                }
                else
                {
                    if (op.kind == GlOp::Kind::NativeVu1Draw)
                    {
                        op.firstVertex += nativeVertBase;
                        op.nativeDrawSlot += nativeDrawBase;
                    }
                    else if (usesVerts)
                        op.firstVertex += vertBase;
                    else if (op.kind == GlOp::Kind::BlitVramToFb || op.kind == GlOp::Kind::MovieYuv)
                        op.blitDataOffset += blitBase;
                    ops.push_back(op);
                }
            }
            src.clear();
        }
    };

    const char *kVertShaderSrc = R"GLSL(
#version 330 core
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_stq;
layout(location = 2) in vec4 a_col;
layout(location = 3) in float a_fog;

uniform int u_hasCoat;
uniform mat4 u_invPartToScreen;
uniform vec3 u_gsUnpack;

out vec3 v_stq;
out vec4 v_col;
out float v_fog;
out vec3 v_cithPosQ;

void main()
{
    float ndcX = (a_pos.x / 640.0) * 2.0 - 1.0;
    float ndcY = (a_pos.y / 512.0) * 2.0 - 1.0;
    float ndcZ = a_pos.z * 2.0 - 1.0;
    gl_Position = vec4(ndcX, ndcY, ndcZ, 1.0);
    v_stq = a_stq;
    v_col = a_col;
    v_fog = a_fog;
    if (u_hasCoat != 0)
    {
        vec4 gsScreen = vec4(a_pos.x + u_gsUnpack.x,
                             a_pos.y + u_gsUnpack.y,
                             a_pos.z * u_gsUnpack.z,
                             1.0);
        v_cithPosQ = (u_invPartToScreen * gsScreen).xyz;
    }
    else
    {
        v_cithPosQ = vec3(0.0);
    }
}
)GLSL";

    const char *kNativeVu1VertShaderSrc = R"GLSL(
#version 330 core
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec2 a_uv;
layout(location = 2) in vec4 a_col;

uniform mat4 u_vu1Matrix;
uniform vec3 u_vu1Screen;
uniform int u_hasCoat;
uniform mat4 u_invPartToScreen;

out vec3 v_stq;
out vec4 v_col;
out float v_fog;
out vec3 v_cithPosQ;

void main()
{
    vec4 clip = u_vu1Matrix * vec4(a_pos, 1.0);
    float ndcX = (clip.x - u_vu1Screen.x * clip.w) * (2.0 / 640.0) - clip.w;
    float ndcY = (clip.y - u_vu1Screen.y * clip.w) * (2.0 / 512.0) - clip.w;
    // Bias native Z back linearly in clip space by 16 Z24 units (~9.5e-7) to cover AOT FTOI4
    // (1/16 px) X/Y/Z truncation on slanted surfaces so coplanar AOT overlays (RenderReflection,
    // RenderGloss) pass GL_GEQUAL while keeping NativeVu1Draw 1st/2nd passes equal.
    float ndcZ = ((clip.z - clip.w) * u_vu1Screen.z) * 2.0 - clip.w;
    gl_Position = vec4(ndcX, ndcY, ndcZ, clip.w);
    // Perspective-correct interpolation divides v_stq by clip.w == gl_Position.w automatically.
    v_stq = vec3(a_uv, 1.0);
    v_col = a_col;
    v_fog = 1.0;
    if (u_hasCoat != 0)
    {
        // gl_Position.w == clip.w and v_stq.z == 1.0, so OpenGL interpolates modelPos
        // perspective-correctly directly without dividing clip by clip.w.
        v_cithPosQ = (u_invPartToScreen * clip).xyz;
    }
    else
    {
        v_cithPosQ = vec3(0.0);
    }
}
)GLSL";

    const char *kFragShaderSrc =
        "#version 330 core\n"
        "in vec3 v_stq;\n"
        "in vec4 v_col;\n"
        "in float v_fog;\n"
        "in vec3 v_cithPosQ;\n"
        "layout(location = 0, index = 0) out vec4 o_color;\n"
        "layout(location = 0, index = 1) out vec4 o_blend;\n"
        "uniform sampler2D u_tex;\n"
        "uniform int u_tme;\n"
        "uniform int u_isFboTex;\n"
        "uniform int u_fst;\n"
        "uniform int u_tfx;\n"
        "uniform int u_tcc;\n"
        "uniform int u_linear;\n"
        "uniform vec2 u_texSize;\n"
        "uniform ivec2 u_wrapMode;\n"
        "uniform ivec4 u_region;\n"
        "uniform int u_fge;\n"
        "uniform vec3 u_fogColor;\n"
        "uniform int u_ate;\n"
        "uniform int u_atst;\n"
        "uniform int u_aref;\n"
        "uniform int u_alphaInvert;\n"
        "uniform int u_fba;\n"
        "uniform int u_rgbPremulMode;\n"
        "uniform float u_fixFactor;\n"
        "uniform int u_pabe;\n"
        "uniform uint u_coatPalette;\n"
        "uniform uint u_coatMask;\n"
        "uniform float u_coatTime;\n"
        "uniform float u_coatHeight;\n"
        "uniform vec4 u_coatEye;\n"
        "uniform float u_avatarOpacity;\n"
#include "pal-player-material-glsl.inc"
        R"GLSL(
vec3 cith_coat(vec3 stock, vec3 rgb, vec3 position, vec2 screen, vec4 fog)
{
    if (u_coatPalette == 0u) return stock;
    vec3 p = position / 650.0;
    vec3 dx = dFdx(p), dy = dFdy(p);
    float hi = max(rgb.r, max(rgb.g, rgb.b)), lo = min(rgb.r, min(rgb.g, rgb.b));
    float red = min(rgb.r - rgb.g, rgb.r - rgb.b);
    float fur = ((u_coatMask & 1u) != 0u) ? (1.0 - smoothstep(0.20, 0.38, hi)) *
        (1.0 - smoothstep(0.05, 0.14, hi - lo)) : 0.0;
    float accent = ((u_coatMask & 6u) != 0u) ? smoothstep(0.07, 0.25, red) *
        smoothstep(0.20, 0.45, rgb.r) : 0.0;
    float coverage = max(fur, accent);
    if (coverage <= 0.002) return stock;
    vec3 view = normalize(u_coatEye.xyz - position * u_coatEye.w);
    vec3 plane = cross(dy, dx);
    vec3 normal = dot(plane, view) < 0.0 ? -plane : plane;
    if (dot(normal, normal) < 1e-14) normal = view;
    uint marked = accent > fur ? 1u : 0u;
    vec3 paint = (marked != 0u && (u_coatMask & 4u) != 0u) ? vec3(rgb.r * 0.08) :
        cith_material_shade(u_coatPalette, marked, p, normalize(normal), view,
                            screen, u_coatHeight, u_coatTime, max(length(dx), length(dy)));
    return mix(stock, mix(fog.rgb, paint, fog.a), coverage);
}
)GLSL"
        R"GLSL(
int wrapCoord(int c, int sz, int mode, int rmin, int rmax)
{
    if (mode == 0)
        return c & (sz - 1);
    if (mode == 1)
        return clamp(c, 0, sz - 1);
    if (mode == 2)
        return clamp(c, rmin, rmax);
    return (c & rmin) | rmax;
}

vec4 samplePs2Texture(vec2 tc)
{
    if (u_isFboTex != 0)
    {
        vec2 t = tc;
        if (u_wrapMode.x == 2)
            t.x = clamp(t.x, float(u_region.x) + 0.5, float(u_region.y) + 0.5);
        else
            t.x = clamp(t.x, 0.5, max(0.5, u_texSize.x - 0.5));

        if (u_wrapMode.y == 2)
            t.y = clamp(t.y, float(u_region.z) + 0.5, float(u_region.w) + 0.5);
        else
            t.y = clamp(t.y, 0.5, max(0.5, u_texSize.y - 0.5));

        return texture(u_tex, t / vec2(640.0, 512.0));
    }

    ivec2 glSz = textureSize(u_tex, 0);
    if (u_wrapMode.x < 2 && u_wrapMode.y < 2)
    {
        return texture(u_tex, tc / vec2(glSz));
    }

    int szX = int(u_texSize.x);
    int szY = int(u_texSize.y);
    if (u_linear == 0)
    {
        int iu = wrapCoord(int(floor(tc.x)), szX, u_wrapMode.x, u_region.x, u_region.y);
        int iv = wrapCoord(int(floor(tc.y)), szY, u_wrapMode.y, u_region.z, u_region.w);
        return texelFetch(u_tex, clamp(ivec2(iu, iv), ivec2(0), glSz - ivec2(1)), 0);
    }

    vec2 s = tc - vec2(0.5);
    ivec2 c0 = ivec2(floor(s));
    vec2 f = s - vec2(c0);
    int u0 = clamp(wrapCoord(c0.x,     szX, u_wrapMode.x, u_region.x, u_region.y), 0, glSz.x - 1);
    int u1 = clamp(wrapCoord(c0.x + 1, szX, u_wrapMode.x, u_region.x, u_region.y), 0, glSz.x - 1);
    int v0 = clamp(wrapCoord(c0.y,     szY, u_wrapMode.y, u_region.z, u_region.w), 0, glSz.y - 1);
    int v1 = clamp(wrapCoord(c0.y + 1, szY, u_wrapMode.y, u_region.z, u_region.w), 0, glSz.y - 1);
    vec4 t00 = texelFetch(u_tex, ivec2(u0, v0), 0);
    vec4 t10 = texelFetch(u_tex, ivec2(u1, v0), 0);
    vec4 t01 = texelFetch(u_tex, ivec2(u0, v1), 0);
    vec4 t11 = texelFetch(u_tex, ivec2(u1, v1), 0);
    return mix(mix(t00, t10, f.x), mix(t01, t11, f.x), f.y);
}

void main()
{
    vec4 col = v_col;
    vec3 rawTexRgb = v_col.rgb;
    float q = abs(v_stq.z) > 1.0e-8 ? v_stq.z : 1.0;
    if (u_tme != 0)
    {
        vec2 tc;
        if (u_fst != 0)
        {
            tc = v_stq.xy;
        }
        else
        {
            tc = (v_stq.xy / q) * u_texSize;
        }
        vec4 tex = samplePs2Texture(tc);
        rawTexRgb = tex.rgb;
        const float kScale = 255.0 / 128.0;
        if (u_tfx == 0)
        {
            col.rgb = clamp(tex.rgb * v_col.rgb * kScale, 0.0, 1.0);
            col.a = (u_tcc != 0) ? clamp(tex.a * v_col.a * kScale, 0.0, 1.0) : v_col.a;
        }
        else if (u_tfx == 1)
        {
            col.rgb = tex.rgb;
            col.a = (u_tcc != 0) ? tex.a : v_col.a;
        }
        else if (u_tfx == 2)
        {
            col.rgb = clamp(tex.rgb * v_col.rgb * kScale + vec3(v_col.a), 0.0, 1.0);
            col.a = (u_tcc != 0) ? clamp(tex.a + v_col.a, 0.0, 1.0) : v_col.a;
        }
        else
        {
            col.rgb = clamp(tex.rgb * v_col.rgb * kScale + vec3(v_col.a), 0.0, 1.0);
            col.a = (u_tcc != 0) ? tex.a : v_col.a;
        }
    }

    if (u_fge != 0)
    {
        col.rgb = mix(u_fogColor, col.rgb, v_fog);
    }

    if (u_coatPalette != 0u)
    {
        vec3 cithPos = v_cithPosQ / q;
        vec4 fogInfo = vec4(u_fogColor, (u_fge != 0) ? v_fog : 1.0);
        col.rgb = cith_coat(col.rgb, rawTexRgb, cithPos, gl_FragCoord.xy, fogInfo);
    }

    if (u_ate != 0)
    {
        int aInt = int(floor(col.a * 255.0 + 0.5));
        bool pass = true;
        if      (u_atst == 0) pass = false;
        else if (u_atst == 1) pass = true;
        else if (u_atst == 2) pass = (aInt <  u_aref);
        else if (u_atst == 3) pass = (aInt <= u_aref);
        else if (u_atst == 4) pass = (aInt == u_aref);
        else if (u_atst == 5) pass = (aInt >= u_aref);
        else if (u_atst == 6) pass = (aInt >  u_aref);
        else if (u_atst == 7) pass = (aInt != u_aref);
        if (u_alphaInvert != 0)
            pass = !pass;
        if (!pass)
            discard;
    }

    float ps2Alpha = col.a * (255.0 / 128.0);
    if (u_avatarOpacity < 0.999)
    {
        o_blend = vec4(clamp(ps2Alpha * u_avatarOpacity, 0.0, 1.0));
    }
    else if (u_pabe != 0 && col.a < (127.5 / 255.0))
    {
        o_blend = vec4(1.0);
    }
    else
    {
        if (u_rgbPremulMode == 1)
            col.rgb = col.rgb * ps2Alpha;
        else if (u_rgbPremulMode == 2)
            col.rgb = col.rgb * u_fixFactor;
        o_blend = vec4(clamp(ps2Alpha, 0.0, 1.0));
    }

    if (u_fba != 0)
    {
        int aInt = int(floor(col.a * 255.0 + 0.5)) | 128;
        col.a = float(aInt) / 255.0;
    }
    o_color = col;
}
)GLSL";

    const char *kWorldTextFragSrc = R"GLSL(
#version 330 core
in vec3 v_stq;
in vec4 v_col;
in float v_fog;
in vec3 v_cithPosQ;

layout(location = 0) out vec4 o_color;

uniform sampler2D u_tex;

vec4 glyph_coverage(vec2 uv)
{
    vec2 size = vec2(textureSize(u_tex, 0));
    vec2 texel = 1.0 / max(size, vec2(1.0));
    vec2 span = fwidth(uv);
    vec4 s;
    if (all(lessThanEqual(span, texel)))
    {
        s = textureLod(u_tex, uv, 0.0);
    }
    else
    {
        vec2 d = min(max(span - texel, vec2(0.0)) * 0.35, texel);
        s = 0.25 * (textureLod(u_tex, uv - d, 0.0)
                  + textureLod(u_tex, uv + d, 0.0)
                  + textureLod(u_tex, uv + vec2(d.x, -d.y), 0.0)
                  + textureLod(u_tex, uv + vec2(-d.x, d.y), 0.0));
    }
    s.a = clamp(s.a * (255.0 / 128.0), 0.0, 1.0);
    return s;
}

void main()
{
    float q = abs(v_stq.z) > 1.0e-8 ? v_stq.z : 1.0;
    vec2 uv = v_stq.xy / q;
    vec4 color = v_col;
    if (color.a > 0.5 && color.a < 0.75)
    {
        vec2 ext = vec2(max(fwidth(uv.y) / max(fwidth(uv.x), 0.00001), 1.0), 1.0);
        vec2 edge = max((abs(uv * 2.0 - 1.0) - 1.0) * ext + 0.30, 0.0);
        float dist = length(edge);
        float aa = max(fwidth(dist), 0.002);
        o_color = vec4(0.16, 0.16, 0.16, 1.0 - smoothstep(0.30 - aa, 0.30, dist));
        return;
    }
    vec4 glyph = glyph_coverage(uv);
    if (color.a <= 0.35)
    {
        o_color = vec4(0.05, 0.05, 0.06, glyph.a);
        return;
    }
    if (color.a <= 0.5)
    {
        o_color = vec4(0.0, 0.0, 0.0, smoothstep(0.0, 0.85, glyph.a) * 0.55);
        return;
    }
    if (color.a < 0.94)
    {
        float top = clamp((color.a * 255.0 - 195.0) / 40.0, 0.0, 1.0);
        vec3 fill = clamp(mix(color.rgb * 0.7, color.rgb * 1.25 + 0.15, top), 0.0, 1.0);
        o_color = vec4(fill, glyph.a);
        return;
    }
    o_color = vec4(color.a < 0.99 ? glyph.rgb : vec3(1.0, 1.0, 1.0), glyph.a);
}
)GLSL";

    const char *kStockSpriteFragSrc = R"GLSL(
#version 330 core
in vec3 v_stq;
in vec4 v_col;
in float v_fog;
in vec3 v_cithPosQ;

layout(location = 0) out vec4 o_color;

uniform sampler2D u_tex;

void main()
{
    float q = abs(v_stq.z) > 1.0e-8 ? v_stq.z : 1.0;
    vec2 uv = v_stq.xy / q;
    vec4 tex = texture(u_tex, uv);
    float ps2Alpha = clamp(tex.a * (255.0 / 128.0), 0.0, 1.0);
    o_color = vec4(tex.rgb * v_col.rgb, ps2Alpha * v_col.a);
}
)GLSL";

    const char *kRescueFragSrc = R"GLSL(
#version 330 core
in vec3 v_stq;
in vec4 v_col;
in float v_fog;
in vec3 v_cithPosQ;

layout(location = 0) out vec4 o_color;

uniform float u_rescueTime;

void main()
{
    float q = abs(v_stq.z) > 1.0e-8 ? v_stq.z : 1.0;
    vec2 uv = v_stq.xy / q;
    vec4 color = v_col;
    if (color.a > 0.99)
    {
        o_color = color;
        return;
    }
    const float radius = 0.72;
    float opacity = clamp(color.a * (255.0 / 104.0), 0.0, 1.0);
    float t = u_rescueTime;
    vec2 p = (uv * 2.0 - 1.0) * vec2(1.0, -1.0);
    float r2 = dot(p, p);
    if (r2 >= 1.0)
    {
        o_color = vec4(0.0);
        return;
    }
    if (r2 < radius * radius)
    {
        float br2 = r2 / (radius * radius);
        vec3 n = vec3(p / radius, sqrt(clamp(1.0 - br2, 0.0, 1.0)));
        float rim = 1.0 - n.z;
        float fresnel = rim * rim * sqrt(rim);
        float wave = sin(n.x * 5.0 + t * 2.0) * cos(n.y * 5.0 - t * 1.5);
        float phase = fresnel * 3.5 + wave * 0.6 + t * 0.5;
        vec3 rainbow = 0.5 + 0.5 * cos(6.283185 * (phase + vec3(0.0, 0.33, 0.67)));
        float spec = smoothstep(0.92, 0.96, dot(n, vec3(-0.4511, 0.5514, 0.7018)));
        vec3 shell = clamp(rainbow * (0.8 + fresnel * 1.5) + vec3(spec), 0.0, 1.0);
        float alpha = opacity * clamp(fresnel * 1.15 + spec, 0.06, 1.0) * (1.0 - smoothstep(0.9216, 1.0, br2));
        o_color = vec4(shell * alpha, alpha);
        return;
    }
    float dist = sqrt(r2) - radius;
    float d = dist / (1.0 - radius);
    float angle = atan(p.y, p.x);
    float rays = 0.5 + 0.3 * sin(angle * 7.0 + t) + 0.2 * sin(angle * 11.0 - t * 0.7);
    rays *= rays;
    bool dark = all(lessThan(color.rgb, vec3(0.5 / 255.0)));
    float phase = fract(t * 0.5);
    float travel = dark ? 1.0 - phase : phase;
    float ring = exp(-abs(d - travel) * (dark ? 10.0 : 8.0)) * (dark ? sin(phase * 3.141593) : 1.0 - phase);
    float base = (1.0 - d) * (1.0 - d);
    float glow = base * (0.35 + 0.65 * rays) + ring * (0.5 + 0.7 * rays);
    float fade = smoothstep(-0.005, 0.015, dist) * (1.0 - smoothstep(0.82, 1.0, d));
    if (dark)
    {
        float shade = min(glow * 1.5, 0.95) * fade * opacity;
        float edge = smoothstep(0.02, 0.12, glow) * (1.0 - smoothstep(0.12, 0.26, glow));
        float shimmer = (edge + ring * 0.35) * (0.35 + 0.65 * rays) * 0.22 * fade * opacity;
        o_color = vec4(vec3(0.85, 0.90, 1.0) * shimmer, shade);
        return;
    }
    o_color = vec4(color.rgb * clamp(glow * 0.65 * fade, 0.0, 1.0) * opacity, 0.0);
}
)GLSL";

    const char *kUiOverlayFragSrc = R"GLSL(
#version 330 core
in vec3 v_stq;
in vec4 v_col;
in float v_fog;
in vec3 v_cithPosQ;

layout(location = 0) out vec4 o_color;

uniform sampler2D u_tex;
uniform int u_uiTextured;

void main()
{
    if (u_uiTextured != 0)
    {
        vec4 c = texture(u_tex, v_stq.xy);
        c.a = clamp(c.a * (255.0 / 128.0), 0.0, 1.0);
        o_color = c;
    }
    else
    {
        o_color = v_col;
    }
}
)GLSL";

    const char *kPresentVertSrc = R"GLSL(
#version 330 core
uniform vec4 u_uvRect;
out vec2 v_uv;
void main()
{
    vec2 p = vec2((gl_VertexID & 1) != 0 ? 1.0 : -1.0,
                  (gl_VertexID & 2) != 0 ? 1.0 : -1.0);
    vec2 t = p * 0.5 + 0.5;
    // Flip Y: PS2 GS y=0 (top) is at GL texture y=0 (bottom), while backbuffer y=screenH is window top.
    v_uv = vec2(mix(u_uvRect.x, u_uvRect.z, t.x),
                mix(u_uvRect.w, u_uvRect.y, t.y));
    gl_Position = vec4(p, 0.0, 1.0);
}
)GLSL";

    // Upscales framebuffer uploads (FMV strips) into a render target above native resolution.
    // glBlitFramebuffer with GL_LINEAR may filter across the source rectangle's edge (the GL spec
    // leaves those texels undefined): AMD and Apple read the neighbouring staging texels there,
    // which painted a dark column every 16 px into the movies. Clamping to the valid rectangle
    // in the shader makes the result identical on every driver.
    const char *kVramBlitVertSrc = R"GLSL(
#version 330 core
uniform vec4 u_dstRect;
uniform vec4 u_srcRect;
out vec2 v_tc;
void main()
{
    vec2 t = vec2((gl_VertexID & 1) != 0 ? 1.0 : 0.0,
                  (gl_VertexID & 2) != 0 ? 1.0 : 0.0);
    v_tc = mix(u_srcRect.xy, u_srcRect.zw, t);
    gl_Position = vec4(mix(u_dstRect.xy, u_dstRect.zw, t), 0.0, 1.0);
}
)GLSL";

    const char *kVramBlitFragSrc = R"GLSL(
#version 330 core
in vec2 v_tc;
layout(location = 0) out vec4 o_color;
uniform sampler2D u_tex;
uniform vec4 u_srcRect;
uniform vec2 u_invTexSize;
void main()
{
    vec2 tc = clamp(v_tc, u_srcRect.xy + vec2(0.5), u_srcRect.zw - vec2(0.5));
    o_color = texture(u_tex, tc * u_invTexSize);
}
)GLSL";

    // Native movie pictures: MPEG-2 4:2:0 planes, BT.601 limited range (the IPU's CSC matrix).
    // Uses kVramBlitVertSrc with u_srcRect = (0, 0, 1, 1).
    const char *kMovieYuvFragSrc = R"GLSL(
#version 330 core
in vec2 v_tc;
layout(location = 0) out vec4 o_color;
uniform sampler2D u_texY;
uniform sampler2D u_texU;
uniform sampler2D u_texV;
void main()
{
    float y = 1.1643836 * (texture(u_texY, v_tc).r - 0.0627451);
    float u = texture(u_texU, v_tc).r - 0.5019608;
    float v = texture(u_texV, v_tc).r - 0.5019608;
    vec3 rgb = vec3(y + 1.5960268 * v,
                    y - 0.3917623 * u - 0.8129676 * v,
                    y + 2.0172321 * u);
    o_color = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
)GLSL";

    const char *kPresentFragSrc = R"GLSL(
#version 330 core
in vec2 v_uv;
layout(location = 0) out vec4 o_color;
uniform sampler2D u_tex;
uniform vec2 u_texelStep;
void main()
{
    vec2 o = u_texelStep;
    vec3 sum = texture(u_tex, v_uv + vec2(-o.x, -o.y)).rgb
             + texture(u_tex, v_uv + vec2( o.x, -o.y)).rgb
             + texture(u_tex, v_uv + vec2(-o.x,  o.y)).rgb
             + texture(u_tex, v_uv + vec2( o.x,  o.y)).rgb;
    o_color = vec4(0.25 * sum, 1.0);
}
)GLSL";

    GLuint compileShader(GLenum type, const char *src)
    {
        GLuint s = glCreateShader(type);
        glShaderSource(s, 1, &src, nullptr);
        glCompileShader(s);
        GLint ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok)
        {
            char buf[1024];
            glGetShaderInfoLog(s, sizeof(buf), nullptr, buf);
            std::cerr << "[cith-ps2-gl] shader compile error: " << buf << std::endl;
        }
        return s;
    }

    class CithPs2GlBackend final : public GSRasterBackend
    {
    public:
        explicit CithPs2GlBackend(const GSRegisters *displayRegs)
            : m_displayRegs(displayRegs)
        {
            using namespace GSMem;
            static std::once_flag lookupTablesOnce;
            std::call_once(lookupTablesOnce, []() { InitLookupTables(); });

            for (size_t i = 0; i < 64u; ++i)
            {
                switch (i)
                {
                case GS_PSM_CT32:  m_readVram[i] = ReadCT32;  m_writeVram[i] = WriteCT32;  break;
                case GS_PSM_CT24:  m_readVram[i] = ReadCT24;  m_writeVram[i] = WriteCT24;  break;
                case GS_PSM_CT16:  m_readVram[i] = ReadCT16;  m_writeVram[i] = WriteCT16;  break;
                case GS_PSM_CT16S: m_readVram[i] = ReadCT16S; m_writeVram[i] = WriteCT16S; break;
                case GS_PSM_T8:    m_readVram[i] = ReadP8;    m_writeVram[i] = WriteP8;    break;
                case GS_PSM_T8H:   m_readVram[i] = ReadP8H;   m_writeVram[i] = WriteP8H;   break;
                case GS_PSM_T4:    m_readVram[i] = ReadP4;    m_writeVram[i] = WriteP4;    break;
                case GS_PSM_T4HH:  m_readVram[i] = ReadP4HH;  m_writeVram[i] = WriteP4HH;  break;
                case GS_PSM_T4HL:  m_readVram[i] = ReadP4HL;  m_writeVram[i] = WriteP4HL;  break;
                case GS_PSM_Z32:   m_readVram[i] = ReadZ32;   m_writeVram[i] = WriteZ32;   break;
                case GS_PSM_Z24:   m_readVram[i] = ReadZ24;   m_writeVram[i] = WriteZ24;   break;
                case GS_PSM_Z16:   m_readVram[i] = ReadZ16;   m_writeVram[i] = WriteZ16;   break;
                case GS_PSM_Z16S:  m_readVram[i] = ReadZ16S;  m_writeVram[i] = WriteZ16S;  break;
                default:           m_readVram[i] = ReadNull;  m_writeVram[i] = WriteNull;  break;
                }
            }
            m_pageGen.fill(1u);
            m_pageHash.fill(0u);
            m_pageHashDirty.fill(true);
            m_pageSlotDbp.fill(kNoSlot);
            m_fbGpuWriteSeq.fill(0u);
            m_fbVramUploadSeq.fill(0u);
            std::fill(m_blockUploadSeq.begin(), m_blockUploadSeq.end(), 0u);
            m_pageUploadMax.fill(0u);
            m_fbVramSyncSeq.fill(0u);
            m_lastVramUploadSeq = 0u;
            m_eeStaging.verts.reserve(16384);
            m_eeStaging.ops.reserve(512);
            Reset();
            ps2_set_gs_submit_packed_strip_callback(this, &CithPs2GlBackend::SubmitPackedStripThunk);
            g_activeGlBackend.store(this, std::memory_order_release);
        }

        ~CithPs2GlBackend() override
        {
            shutdown();
            CithPs2GlBackend *expected = this;
            g_activeGlBackend.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
            ps2_clear_gs_submit_packed_strip_callback(this);
        }

        void shutdown()
        {
            m_shuttingDown.store(true, std::memory_order_release);
            std::vector<std::thread> toJoin;
            {
                std::lock_guard<std::mutex> lock(m_dumpThreadsMutex);
                toJoin.swap(m_dumpThreads);
            }
            for (auto &t : toJoin)
            {
                if (t.joinable())
                    t.join();
            }
        }

        static void SubmitPackedStripThunk(GSRasterBackend *backend,
                                           const GSDrawState &state,
                                           const uint8_t *payload,
                                           uint32_t nloop,
                                           uint32_t nreg,
                                           const uint8_t *regs,
                                           const GsPackedStripState &gsState)
        {
            static_cast<CithPs2GlBackend *>(backend)->SubmitPackedStrip(state, payload, nloop, nreg, regs, gsState);
        }

        const GlDrawState &prepareDrawState(const GSDrawState &state)
        {
            if (!m_hasProducerTid)
            {
                m_producerTid = std::this_thread::get_id();
                m_hasProducerTid = true;
            }

            const auto &ctx = state.context;
            const bool isParticleSprite = (state.prim.type == GS_PRIM_SPRITE &&
                                           state.prim.tme && !state.prim.fst && state.prim.abe);
            const bool catSlotValid = !m_activeCatMatActive ||
                                      (m_cachedGlState.catMatSlot != 0u &&
                                       m_cachedGlState.catMatSlot <= m_eeStaging.catMaterials.size());
            const bool stateHit = (state.stateVersion != 0u &&
                                   state.stateVersion == m_cachedSubmitVersion &&
                                   state.prim.type == m_cachedPrimType &&
                                   (!state.prim.tme || m_l1Valid) &&
                                   catSlotValid);

            if (!stateHit)
            {
                GlDrawState glState{};
                glState.fbp = ctx.frame.fbp & 0x1FFu;
                glState.zbp = ctx.zbuf.zbp & 0x1FFu;
                glState.fbmsk = ctx.frame.fbmsk;
                glState.fpsm = ctx.frame.psm;
                glState.zpsm = ctx.zbuf.psm;
                glState.zmask = ctx.zbuf.zmask ? 1u : 0u;
                glState.ztst = static_cast<uint8_t>((ctx.test >> 17) & 3u);
                glState.ate = static_cast<uint8_t>(ctx.test & 1u);
                glState.atst = static_cast<uint8_t>((ctx.test >> 1) & 7u);
                glState.aref = static_cast<uint8_t>((ctx.test >> 4) & 0xFFu);
                glState.afail = static_cast<uint8_t>((ctx.test >> 12) & 3u);
                glState.abe = state.prim.abe ? 1u : 0u;
                glState.pabe = state.pabe ? 1u : 0u;
                glState.fba = ((ctx.fba & 1ull) != 0ull && ctx.frame.psm != GS_PSM_CT24) ? 1u : 0u;
                glState.fge = state.prim.fge ? 1u : 0u;
                glState.fogR = state.fogR;
                glState.fogG = state.fogG;
                glState.fogB = state.fogB;
                glState.tme = state.prim.tme ? 1u : 0u;
                glState.fst = state.prim.fst ? 1u : 0u;
                glState.tfx = ctx.tex0.tfx;
                glState.tcc = ctx.tex0.tcc;
                // Context 2 particle sprites (VU1PROG_EX_RenderSprite) rely on bilinear
                // filtering & clamped edges; if the game never wrote TEX1_2 / CLAMP_2,
                // avoid blocky GL_NEAREST + GL_REPEAT seam artifacts.
                glState.linear = (state.linearFilter || (isParticleSprite && ctx.tex1 == 0ull)) ? 1u : 0u;
                glState.wrapU = (isParticleSprite && ctx.clamp == 0ull) ? 1u : static_cast<uint8_t>(ctx.clamp & 3u);
                glState.wrapV = (isParticleSprite && ctx.clamp == 0ull) ? 1u : static_cast<uint8_t>((ctx.clamp >> 2) & 3u);
                glState.minU = static_cast<uint16_t>((ctx.clamp >> 4) & 0x3FFu);
                glState.maxU = static_cast<uint16_t>((ctx.clamp >> 14) & 0x3FFu);
                glState.minV = static_cast<uint16_t>((ctx.clamp >> 24) & 0x3FFu);
                glState.maxV = static_cast<uint16_t>((ctx.clamp >> 34) & 0x3FFu);
                glState.texW = std::max<uint16_t>(state.textureWidth, 1u);
                glState.texH = std::max<uint16_t>(state.textureHeight, 1u);
                glState.sx0 = ctx.scissor.x0;
                glState.sy0 = ctx.scissor.y0;
                glState.sx1 = ctx.scissor.x1;
                glState.sy1 = ctx.scissor.y1;
                glState.alphaReg = ctx.alpha;

                if (state.prim.tme)
                {
                    uint64_t texMeta = 0u, clutMeta = 0u;
                    computeTexMeta(state, texMeta, clutMeta);
                    const bool indexed = isFourBitIndexedPsm(state.context.tex0.psm) ||
                                         isEightBitIndexedPsm(state.context.tex0.psm);
                    if (m_l1Valid && m_l1TexMeta == texMeta && m_l1ClutMeta == clutMeta && (!indexed || m_l1ClutGen == m_clutGen))
                    {
                        glState.texHandle = m_l1Handle;
                    }
                    else
                    {
                        std::lock_guard<std::mutex> vlock(m_vramMutex);
                        glState.texHandle = resolveTextureUnlocked(state, glState.fbp, texMeta, clutMeta, m_eeStaging.texUploads, m_eeStaging.texDeletes);
                    }
                    if (m_captureFont1Tex && state.prim.fst && glState.texHandle != 0u && (glState.texHandle & kFboTexFlag) == 0u)
                    {
                        m_font1TexHandle.store(glState.texHandle, std::memory_order_relaxed);
                    }
                    if (m_captureBubbleTex && glState.texHandle != 0u && (glState.texHandle & kFboTexFlag) == 0u)
                    {
                        m_bubbleTexHandle.store(glState.texHandle, std::memory_order_relaxed);
                    }
                }

                float curOfx = static_cast<float>(ctx.xyoffset.ofx >> 4);
                float curOfy = static_cast<float>(ctx.xyoffset.ofy >> 4);
                float curZMax = static_cast<float>(zMaxForPsm(ctx.zbuf.psm));
                if (m_inPreview)
                {
                    curOfx = 1728.0f;
                    curOfy = 1808.0f;
                    // VU1_OBJECT emits XYZ2 (0x05) with FTOI4 (*16) over Z=[0..16777215], so preview uses Z32
                    // to avoid clamping Z values against Z24 before unpacking by zMax * 0.0625f.
                    curZMax = 4294967295.0f;
                    glState.fbp = kPreviewFbp;
                    glState.zbp = kPreviewZbp;
                    glState.fpsm = GS_PSM_CT32;
                    glState.zpsm = GS_PSM_Z32;
                    glState.ztst = 2u;
                    glState.zmask = 0u;
                    glState.fge = 0u;
                    glState.fbmsk = 0u;
                    glState.fba = 1u;
                    glState.sx0 = 0u;
                    glState.sy0 = 0u;
                    glState.sx1 = 639u;
                    glState.sy1 = 479u;
                }
                else
                {
                    m_activeSceneFbp = glState.fbp;
                    m_activeSceneZbp = glState.zbp;
                    m_activeSceneOfx = curOfx;
                    m_activeSceneOfy = curOfy;
                    m_activeSceneZMax = curZMax;
                }

                if (m_activeCatMatActive)
                {
                    GlCatMaterialParams params{};
                    params.mat = m_activeCatMat;
                    if (state.prim.tme)
                    {
                        for (uint32_t i = 0u; i < m_catTbpMaskCount; ++i)
                        {
                            if (m_catTbpMasks[i].first == ctx.tex0.tbp0)
                            {
                                params.mat.mask = m_catTbpMasks[i].second;
                                break;
                            }
                        }
                    }
                    params.ofx = curOfx;
                    params.ofy = curOfy;
                    params.zMax = curZMax;
                    if (!m_eeStaging.catMaterials.empty() && m_eeStaging.catMaterials.back().sameAs(params))
                    {
                        glState.catMatSlot = static_cast<uint32_t>(m_eeStaging.catMaterials.size());
                    }
                    else
                    {
                        m_eeStaging.catMaterials.push_back(params);
                        glState.catMatSlot = static_cast<uint32_t>(m_eeStaging.catMaterials.size());
                    }
                    if (params.mat.opacity < 0.999f)
                    {
                        glState.zmask = 1u;
                    }
                }

                m_cachedGlState = glState;
                m_cachedOfx = curOfx;
                m_cachedOfy = curOfy;
                m_cachedInvZMax = 1.0 / static_cast<double>(curZMax);
                m_cachedPrimType = state.prim.type;
                m_cachedSubmitVersion = (!state.prim.tme || m_l1Valid) ? state.stateVersion : 0u;
            }

            return m_cachedGlState;
        }

        void SubmitPackedStrip(const GSDrawState &state,
                               const uint8_t *payload,
                               uint32_t nloop,
                               uint32_t nreg,
                               const uint8_t *regs,
                               const GsPackedStripState &gs)
        {
            if (!m_vram || nloop == 0u)
                return;
            std::lock_guard<std::recursive_mutex> stagingLock(m_stagingMutex);
            m_nativeStripTailCount = 0;
            ps2_bench::Scope benchZone(ps2_bench::Backend);
            hashCheckFlip();

            const GlDrawState &glState = prepareDrawState(state);
            const float ofx = m_cachedOfx;
            const float ofy = m_cachedOfy;
            const float invZMaxF = static_cast<float>(m_cachedInvZMax);
            constexpr float kInv255 = 1.0f / 255.0f;
            const bool fst = state.prim.fst;
            const bool iip = state.prim.iip;
            const GSPrimType primType = state.prim.type;

            struct RawTailVert
            {
                float x, y, z, s, t, q;
                uint16_t u, v;
                uint8_t r, g, b, a, fog;
            };

            GlVertex gvRing[3];
            RawTailVert rawRing[3];
            int idx[3] = {0, 1, 2};
            int vCount = std::clamp(*gs.vtxCount, 0, 2);
            int vIndex = *gs.vtxIndex;

            for (int k = 0; k < vCount; ++k)
            {
                const GSVertex &v = gs.vtxQueue[k];
                rawRing[k] = {v.x, v.y, static_cast<float>(v.z), v.s, v.t, v.q, v.u, v.v, v.r, v.g, v.b, v.a, v.fog};
                GlVertex &gv = gvRing[k];
                gv.x = v.x - ofx;
                gv.y = v.y - ofy;
                gv.z = std::clamp(static_cast<float>(v.z * m_cachedInvZMax), 0.0f, 1.0f);
                if (fst)
                {
                    gv.s = static_cast<float>(v.u) * 0.0625f;
                    gv.t = static_cast<float>(v.v) * 0.0625f;
                    gv.q = 1.0f;
                }
                else
                {
                    gv.s = v.s;
                    gv.t = v.t;
                    gv.q = v.q;
                }
                gv.r = v.r;
                gv.g = v.g;
                gv.b = v.b;
                gv.a = v.a;
                gv.fog = static_cast<float>(v.fog) * kInv255;
            }

            float curS = *gs.curS;
            float curT = *gs.curT;
            float curQ = *gs.curQ;
            uint16_t curU = *gs.curU;
            uint16_t curV = *gs.curV;
            uint8_t curR = *gs.curR;
            uint8_t curG = *gs.curG;
            uint8_t curB = *gs.curB;
            uint8_t curA = *gs.curA;
            uint8_t curFog = *gs.curFog;

            uint32_t kicksPerLoop = 0u;
            for (uint32_t r = 0u; r < nreg; ++r)
            {
                const uint8_t rd = regs[r];
                if (rd == 0x04u || rd == 0x05u || rd == 0x0Cu || rd == 0x0Du)
                    ++kicksPerLoop;
            }
            const uint32_t firstV = static_cast<uint32_t>(m_eeStaging.verts.size());
            m_eeStaging.verts.resize(static_cast<size_t>(firstV) +
                                     static_cast<size_t>(nloop) * std::max<uint32_t>(1u, kicksPerLoop) * 3u);
            GlVertex *dst = m_eeStaging.verts.data() + firstV;
            uint32_t emitted = 0u;

            auto load64 = [](const uint8_t *p) -> uint64_t
            {
                uint64_t v;
                std::memcpy(&v, p, 8);
                return v;
            };

            auto pushV = [&](float vx, float vy, float vz, uint8_t vfog, bool drawing)
            {
                const int slot = idx[vCount];
                rawRing[slot] = {vx, vy, vz, curS, curT, curQ, curU, curV, curR, curG, curB, curA, vfog};
                const float gx = vx - ofx;
                const float gy = vy - ofy;
                const float gz = std::clamp(vz * invZMaxF, 0.0f, 1.0f);
                const float gs = fst ? static_cast<float>(curU) * 0.0625f : curS;
                const float gt = fst ? static_cast<float>(curV) * 0.0625f : curT;
                const float gq = fst ? 1.0f : curQ;
                const float gfog = static_cast<float>(vfog) * kInv255;
                // Written field by field into every destination: copying the ring slot just filled
                // as one 32-byte block stalls on store forwarding (the hottest spot of this loop).
                auto fill = [&](GlVertex &o, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
                {
                    o.x = gx;
                    o.y = gy;
                    o.z = gz;
                    o.s = gs;
                    o.t = gt;
                    o.q = gq;
                    o.r = r;
                    o.g = g;
                    o.b = b;
                    o.a = a;
                    o.fog = gfog;
                };
                fill(gvRing[slot], curR, curG, curB, curA);

                ++vCount;
                ++vIndex;
                if (vCount < 3)
                    return;

                if (drawing)
                {
                    dst[emitted + 0u] = gvRing[idx[0]];
                    dst[emitted + 1u] = gvRing[idx[1]];
                    fill(dst[emitted + 2u], curR, curG, curB, curA);
                    if (!iip)
                    {
                        // Flat shading: the last vertex's colour for the whole triangle.
                        for (uint32_t k = 0u; k < 2u; ++k)
                        {
                            dst[emitted + k].r = curR;
                            dst[emitted + k].g = curG;
                            dst[emitted + k].b = curB;
                            dst[emitted + k].a = curA;
                        }
                    }
                    emitted += 3u;
                }

                if (primType == GS_PRIM_TRISTRIP)
                {
                    const int old0 = idx[0];
                    idx[0] = idx[1];
                    idx[1] = idx[2];
                    idx[2] = old0;
                    vCount = 2;
                }
                else if (primType == GS_PRIM_TRIFAN)
                {
                    const int old1 = idx[1];
                    idx[1] = idx[2];
                    idx[2] = old1;
                    vCount = 2;
                }
                else
                {
                    vCount = 0;
                }
            };

            auto unpackXyz2Z = [&](uint32_t rawZ) -> float
            {
                return static_cast<float>((glState.zpsm == GS_PSM_Z24 && rawZ > 0xFFFFFFu)
                                              ? ((rawZ >> 4) & 0xFFFFFFu)
                                              : rawZ);
            };

            uint32_t off = 0u;
            if (nreg == 3u &&
                ((regs[0] == 0x02u && regs[1] == 0x01u) || (regs[0] == 0x01u && regs[1] == 0x02u)) &&
                (regs[2] == 0x04u || regs[2] == 0x05u))
            {
                const uint32_t stOff = (regs[0] == 0x02u) ? 0u : 16u;
                const uint32_t rgbaOff = (regs[0] == 0x01u) ? 0u : 16u;
                const bool isXyzf2 = (regs[2] == 0x04u);
                for (uint32_t loop = 0u; loop < nloop; ++loop, off += 48u)
                {
                    const uint64_t stLo = load64(payload + off + stOff);
                    const uint64_t stHi = load64(payload + off + stOff + 8u);
                    const uint32_t sBits = static_cast<uint32_t>(stLo);
                    const uint32_t tBits = static_cast<uint32_t>(stLo >> 32);
                    const uint32_t qBits = static_cast<uint32_t>(stHi);
                    std::memcpy(&curS, &sBits, 4);
                    std::memcpy(&curT, &tBits, 4);
                    std::memcpy(&curQ, &qBits, 4);
                    if (curQ == 0.0f)
                        curQ = 1.0f;

                    const uint64_t cLo = load64(payload + off + rgbaOff);
                    const uint64_t cHi = load64(payload + off + rgbaOff + 8u);
                    curR = static_cast<uint8_t>(cLo & 0xFFu);
                    curG = static_cast<uint8_t>((cLo >> 32) & 0xFFu);
                    curB = static_cast<uint8_t>(cHi & 0xFFu);
                    curA = static_cast<uint8_t>((cHi >> 32) & 0xFFu);

                    const uint64_t pLo = load64(payload + off + 32u);
                    const uint64_t pHi = load64(payload + off + 40u);
                    const float vx = static_cast<float>(static_cast<uint16_t>(pLo & 0xFFFFu)) * 0.0625f;
                    const float vy = static_cast<float>(static_cast<uint16_t>((pLo >> 32) & 0xFFFFu)) * 0.0625f;
                    const uint32_t rawZ = static_cast<uint32_t>(pHi);
                    const float vz = isXyzf2
                                         ? static_cast<float>((rawZ >> 4) & 0xFFFFFFu)
                                         : unpackXyz2Z(rawZ);
                    const uint8_t vfog = isXyzf2 ? static_cast<uint8_t>((pHi >> 36) & 0xFFu) : curFog;
                    pushV(vx, vy, vz, vfog, ((pHi >> 47) & 1u) == 0u);
                }
            }
            else
            {
                for (uint32_t loop = 0u; loop < nloop; ++loop)
                {
                    for (uint32_t r = 0u; r < nreg; ++r)
                    {
                        const uint64_t lo = load64(payload + off);
                        const uint64_t hi = load64(payload + off + 8u);
                        off += 16u;
                        switch (regs[r])
                        {
                        case 0x01u:
                            curR = static_cast<uint8_t>(lo & 0xFFu);
                            curG = static_cast<uint8_t>((lo >> 32) & 0xFFu);
                            curB = static_cast<uint8_t>(hi & 0xFFu);
                            curA = static_cast<uint8_t>((hi >> 32) & 0xFFu);
                            break;
                        case 0x02u:
                        {
                            const uint32_t sBits = static_cast<uint32_t>(lo);
                            const uint32_t tBits = static_cast<uint32_t>(lo >> 32);
                            const uint32_t qBits = static_cast<uint32_t>(hi);
                            std::memcpy(&curS, &sBits, 4);
                            std::memcpy(&curT, &tBits, 4);
                            std::memcpy(&curQ, &qBits, 4);
                            if (curQ == 0.0f)
                                curQ = 1.0f;
                            break;
                        }
                        case 0x03u:
                            curU = static_cast<uint16_t>(lo & 0x3FFFu);
                            curV = static_cast<uint16_t>((lo >> 32) & 0x3FFFu);
                            break;
                        case 0x04u:
                            pushV(static_cast<float>(static_cast<uint16_t>(lo & 0xFFFFu)) * 0.0625f,
                                  static_cast<float>(static_cast<uint16_t>((lo >> 32) & 0xFFFFu)) * 0.0625f,
                                  static_cast<float>(static_cast<uint32_t>((hi >> 4) & 0xFFFFFFu)),
                                  static_cast<uint8_t>((hi >> 36) & 0xFFu),
                                  ((hi >> 47) & 1u) == 0u);
                            break;
                        case 0x05u:
                            pushV(static_cast<float>(static_cast<uint16_t>(lo & 0xFFFFu)) * 0.0625f,
                                  static_cast<float>(static_cast<uint16_t>((lo >> 32) & 0xFFFFu)) * 0.0625f,
                                  unpackXyz2Z(static_cast<uint32_t>(hi)),
                                  curFog,
                                  ((hi >> 47) & 1u) == 0u);
                            break;
                        case 0x0Au:
                            curFog = static_cast<uint8_t>((hi >> 36) & 0xFFu);
                            break;
                        case 0x0Cu:
                            pushV(static_cast<float>(lo & 0xFFFFu) * 0.0625f,
                                  static_cast<float>((lo >> 32) & 0xFFFFu) * 0.0625f,
                                  static_cast<float>((hi >> 4) & 0xFFFFFFu),
                                  static_cast<uint8_t>((hi >> 36) & 0xFFu),
                                  false);
                            break;
                        case 0x0Du:
                            pushV(static_cast<float>(lo & 0xFFFFu) * 0.0625f,
                                  static_cast<float>((lo >> 32) & 0xFFFFu) * 0.0625f,
                                  unpackXyz2Z(static_cast<uint32_t>(hi)),
                                  curFog,
                                  false);
                            break;
                        default:
                            break;
                        }
                    }
                }
            }

            m_eeStaging.verts.resize(firstV + emitted);

            *gs.vtxCount = vCount;
            *gs.vtxIndex = vIndex;
            *gs.curS = curS;
            *gs.curT = curT;
            *gs.curQ = curQ;
            *gs.curU = curU;
            *gs.curV = curV;
            *gs.curR = curR;
            *gs.curG = curG;
            *gs.curB = curB;
            *gs.curA = curA;
            *gs.curFog = curFog;

            for (int k = 0; k < vCount; ++k)
            {
                const RawTailVert &rv = rawRing[idx[k]];
                GSVertex &dstV = gs.vtxQueue[k];
                dstV.x = rv.x;
                dstV.y = rv.y;
                dstV.z = rv.z;
                dstV.s = rv.s;
                dstV.t = rv.t;
                dstV.q = rv.q;
                dstV.u = rv.u;
                dstV.v = rv.v;
                dstV.r = rv.r;
                dstV.g = rv.g;
                dstV.b = rv.b;
                dstV.a = rv.a;
                dstV.fog = rv.fog;
            }

            if (emitted == 0u)
                return;

            syncRenderTargetFromVram(state.context);
            const size_t dumpOpsBefore = m_eeStaging.ops.size();
            // Self-sampling 2D sprites (e.g. LENSFLARE_GetFlareAlpha in-place alpha pyramid)
            // sample pixels written by the previous sprite and need per-sprite FBO resolve/snapshot.
            // 3D refraction meshes (BLASTRING / HEATHAZE triangles & strips) all sample the same
            // pre-pass scene framebuffer and must coalesce so each triangle doesn't trigger a
            // full-resolution MSAA resolve or FBO copy.
            const bool selfFeedbackBarrier =
                (glState.tme != 0u && (glState.texHandle & kFboSelfFlag) != 0u &&
                 state.prim.type == GS_PRIM_SPRITE);
            if (!selfFeedbackBarrier &&
                !m_eeStaging.ops.empty() &&
                m_eeStaging.ops.back().kind == GlOp::Kind::Draw &&
                !m_eeStaging.ops.back().selfFeedbackBarrier &&
                ((state.stateVersion != 0u && state.stateVersion == m_lastDrawOpVersion) ||
                 m_eeStaging.ops.back().state == glState))
            {
                m_eeStaging.ops.back().vertexCount += emitted;
            }
            else
            {
                GlOp op{};
                op.kind = GlOp::Kind::Draw;
                op.state = glState;
                op.firstVertex = firstV;
                op.vertexCount = emitted;
                op.selfFeedbackBarrier = selfFeedbackBarrier;
                m_eeStaging.ops.push_back(op);
            }
            if (m_dumpActive.load(std::memory_order_relaxed))
                dumpRecordDraw(state, glState, firstV, emitted, m_eeStaging.ops.size() == dumpOpsBefore);
            m_lastDrawOpVersion = (state.stateVersion != 0u && state.stateVersion == m_cachedSubmitVersion)
                                      ? state.stateVersion
                                      : 0u;
            m_fbGpuWriteSeq[glState.fbp] = ++m_fbSeqCounter;
            if (m_l1Valid && ((m_l1TexMeta & 0x3FFFull) >> 5u) == static_cast<uint64_t>(glState.fbp))
                m_l1Valid = false;

            if (m_eeStaging.verts.size() >= kStagingHandOffVerts)
                flushStagingToShared();
        }

        void Initialize(uint8_t *vram, uint32_t vramSize) override
        {
            if (vram && vramSize < GSMem::MEMORY_SIZE)
                throw std::invalid_argument("GS GL backend requires at least 4 MiB of VRAM");
            std::lock_guard<std::mutex> lock(m_vramMutex);
            m_vram = vram;
            m_vramSize = vramSize;
            resetUnlocked();
        }

        void Reset() override
        {
            std::lock_guard<std::mutex> lock(m_vramMutex);
            resetUnlocked();
        }

        void Submit(const GSPrimitiveBatch &batch) override
        {
            if (!m_vram || batch.vertexCount == 0u)
                return;
            std::lock_guard<std::recursive_mutex> stagingLock(m_stagingMutex);
            m_nativeStripTailCount = 0;
            ps2_bench::Scope benchZone(ps2_bench::Backend);
            hashCheckFlip();

            const GSDrawState &state = batch.state;
            const auto &ctx = state.context;
            const GlDrawState &glState = prepareDrawState(state);
            const float ofx = m_cachedOfx;
            const float ofy = m_cachedOfy;
            const double invZMax = m_cachedInvZMax;

            auto makeVert = [&](const GSVertex &v, const GSVertex &colorSrc) -> GlVertex
            {
                GlVertex gv{};
                gv.x = v.x - ofx;
                gv.y = v.y - ofy;
                gv.z = static_cast<float>(std::clamp(v.z * invZMax, 0.0, 1.0));
                if (state.prim.fst)
                {
                    gv.s = static_cast<float>(v.u) / 16.0f;
                    gv.t = static_cast<float>(v.v) / 16.0f;
                    gv.q = 1.0f;
                }
                else
                {
                    gv.s = v.s;
                    gv.t = v.t;
                    gv.q = v.q;
                }
                gv.r = colorSrc.r;
                gv.g = colorSrc.g;
                gv.b = colorSrc.b;
                gv.a = colorSrc.a;
                gv.fog = static_cast<float>(v.fog) / 255.0f;
                return gv;
            };

            GlVertex primVerts[6];
            bool coversTarget = false;
            uint32_t emitCount = 0;

            switch (state.prim.type)
            {
            case GS_PRIM_TRIANGLE:
            case GS_PRIM_TRISTRIP:
            case GS_PRIM_TRIFAN:
            {
                if (batch.vertexCount < 3u)
                    return;
                const GSVertex &v0 = batch.vertices[0];
                const GSVertex &v1 = batch.vertices[1];
                const GSVertex &v2 = batch.vertices[2];
                const GSVertex &c0 = state.prim.iip ? v0 : v2;
                const GSVertex &c1 = state.prim.iip ? v1 : v2;
                primVerts[0] = makeVert(v0, c0);
                primVerts[1] = makeVert(v1, c1);
                primVerts[2] = makeVert(v2, v2);
                emitCount = 3u;
                break;
            }
            case GS_PRIM_SPRITE:
            {
                if (batch.vertexCount < 2u)
                    return;
                const GSVertex &v0 = batch.vertices[0];
                const GSVertex &v1 = batch.vertices[1];
                float fx0 = v0.x - ofx;
                float fy0 = v0.y - ofy;
                float fx1 = v1.x - ofx;
                float fy1 = v1.y - ofy;

                float u0 = 0.0f, v0_ = 0.0f, u1 = 0.0f, v1_ = 0.0f;
                if (state.prim.tme)
                {
                    if (state.prim.fst)
                    {
                        u0 = static_cast<float>(v0.u) / 16.0f;
                        v0_ = static_cast<float>(v0.v) / 16.0f;
                        u1 = static_cast<float>(v1.u) / 16.0f;
                        v1_ = static_cast<float>(v1.v) / 16.0f;
                    }
                    else
                    {
                        const float q0 = fabsQ(v0.q);
                        const float q1 = fabsQ(v1.q);
                        u0 = v0.s / q0;
                        v0_ = v0.t / q0;
                        u1 = v1.s / q1;
                        v1_ = v1.t / q1;
                    }
                }

                if (fx0 > fx1)
                {
                    std::swap(fx0, fx1);
                    std::swap(u0, u1);
                }
                if (fy0 > fy1)
                {
                    std::swap(fy0, fy1);
                    std::swap(v0_, v1_);
                }
                if (state.prim.fst)
                {
                    if (fx1 - fx0 < 1.0f) fx1 = fx0 + 1.0f;
                    if (fy1 - fy0 < 1.0f) fy1 = fy0 + 1.0f;
                }
                const float spanX = fx1 - fx0;
                const float spanY = fy1 - fy0;
                const bool wide = g_desiredWidescreen.load(std::memory_order_relaxed) &&
                                  !cith::bridge().inFmv.load(std::memory_order_relaxed);
                if (wide)
                {
                    if (m_twoDPlacement != CithPs2TwoDPlacement::Auto)
                    {
                        fx0 = mapTwoDX(fx0, m_twoDPlacement);
                        fx1 = mapTwoDX(fx1, m_twoDPlacement);
                    }
                    else if (state.prim.tme && state.prim.fst && spanX < 128.0f && spanY < 128.0f &&
                             (glState.texHandle & kFboTexFlag) == 0u &&
                             (state.context.frame.fbmsk & 0x00FFFFFFu) != 0x00FFFFFFu &&
                             !(((state.context.test >> 16) & 1u) != 0u && ((state.context.test >> 17) & 3u) >= 2u))
                    {
                        fx0 = 320.0f + (fx0 - 320.0f) * 0.75f;
                        fx1 = 320.0f + (fx1 - 320.0f) * 0.75f;
                    }
                }
                const float fz = static_cast<float>(std::clamp(v1.z * invZMax, 0.0, 1.0));
                const float ffog = static_cast<float>(v1.fog) / 255.0f;

                coversTarget = replacesTargetUpToScissor(state, state.prim.tme ? -1 : static_cast<int>(v1.a),
                                                         fx0, fy0, fx1, fy1);
                GlVertex tl{fx0, fy0, fz, u0, v0_, 1.0f, v1.r, v1.g, v1.b, v1.a, ffog};
                GlVertex tr{fx1, fy0, fz, u1, v0_, 1.0f, v1.r, v1.g, v1.b, v1.a, ffog};
                GlVertex br{fx1, fy1, fz, u1, v1_, 1.0f, v1.r, v1.g, v1.b, v1.a, ffog};
                GlVertex bl{fx0, fy1, fz, u0, v1_, 1.0f, v1.r, v1.g, v1.b, v1.a, ffog};
                primVerts[0] = tl; primVerts[1] = tr; primVerts[2] = br;
                primVerts[3] = tl; primVerts[4] = br; primVerts[5] = bl;
                emitCount = 6u;
                break;
            }
            case GS_PRIM_LINE:
            case GS_PRIM_LINESTRIP:
            {
                if (batch.vertexCount < 2u)
                    return;
                const GSVertex &v0 = batch.vertices[0];
                const GSVertex &v1 = batch.vertices[1];
                const GSVertex &c0 = state.prim.iip ? v0 : v1;
                GlVertex a = makeVert(v0, c0);
                GlVertex b = makeVert(v1, v1);
                float dx = b.x - a.x;
                float dy = b.y - a.y;
                float len = std::hypot(dx, dy);
                float nx = (len > 1e-4f) ? (-dy / len * 0.5f) : 0.0f;
                float ny = (len > 1e-4f) ? ( dx / len * 0.5f) : 0.5f;
                GlVertex a0 = a; a0.x += nx; a0.y += ny;
                GlVertex a1 = a; a1.x -= nx; a1.y -= ny;
                GlVertex b0 = b; b0.x += nx; b0.y += ny;
                GlVertex b1 = b; b1.x -= nx; b1.y -= ny;
                primVerts[0] = a0; primVerts[1] = b0; primVerts[2] = b1;
                primVerts[3] = a0; primVerts[4] = b1; primVerts[5] = a1;
                emitCount = 6u;
                break;
            }
            case GS_PRIM_POINT:
            {
                const GSVertex &v = batch.vertices[0];
                GlVertex p = makeVert(v, v);
                GlVertex tl = p;
                GlVertex tr = p; tr.x += 1.0f;
                GlVertex br = p; br.x += 1.0f; br.y += 1.0f;
                GlVertex bl = p; bl.y += 1.0f;
                primVerts[0] = tl; primVerts[1] = tr; primVerts[2] = br;
                primVerts[3] = tl; primVerts[4] = br; primVerts[5] = bl;
                emitCount = 6u;
                break;
            }
            default:
                return;
            }

            // Append into lock-free EE staging batch; flushed at >= 8192 verts or Sync()/Presentation.
            const uint32_t firstV = static_cast<uint32_t>(m_eeStaging.verts.size());
            m_eeStaging.verts.insert(m_eeStaging.verts.end(), primVerts, primVerts + emitCount);
            if (coversTarget)
                skipRenderTargetSync(state.context);
            else
                syncRenderTargetFromVram(state.context);
            const size_t dumpOpsBefore = m_eeStaging.ops.size();
            // Self-sampling 2D sprites (e.g. LENSFLARE_GetFlareAlpha in-place alpha pyramid)
            // sample pixels written by the previous sprite and need per-sprite FBO resolve/snapshot.
            // 3D refraction meshes (BLASTRING / HEATHAZE triangles & strips) all sample the same
            // pre-pass scene framebuffer and must coalesce so each triangle doesn't trigger a
            // full-resolution MSAA resolve or FBO copy.
            const bool selfFeedbackBarrier =
                (glState.tme != 0u && (glState.texHandle & kFboSelfFlag) != 0u &&
                 state.prim.type == GS_PRIM_SPRITE);
            if (!selfFeedbackBarrier &&
                !m_eeStaging.ops.empty() &&
                m_eeStaging.ops.back().kind == GlOp::Kind::Draw &&
                !m_eeStaging.ops.back().selfFeedbackBarrier &&
                ((state.stateVersion != 0u && state.stateVersion == m_lastDrawOpVersion) ||
                 m_eeStaging.ops.back().state == glState))
            {
                m_eeStaging.ops.back().vertexCount += emitCount;
            }
            else
            {
                GlOp op{};
                op.kind = GlOp::Kind::Draw;
                op.state = glState;
                op.firstVertex = firstV;
                op.vertexCount = emitCount;
                op.selfFeedbackBarrier = selfFeedbackBarrier;
                m_eeStaging.ops.push_back(op);
            }
            if (m_dumpActive.load(std::memory_order_relaxed))
                dumpRecordDraw(state, glState, firstV, emitCount, m_eeStaging.ops.size() == dumpOpsBefore);
            m_lastDrawOpVersion = (state.stateVersion != 0u && state.stateVersion == m_cachedSubmitVersion)
                                      ? state.stateVersion
                                      : 0u;
            m_fbGpuWriteSeq[glState.fbp] = ++m_fbSeqCounter;
            if (m_l1Valid && ((m_l1TexMeta & 0x3FFFull) >> 5u) == static_cast<uint64_t>(glState.fbp))
                m_l1Valid = false;

            if (m_eeStaging.verts.size() >= kStagingHandOffVerts)
                flushStagingToShared();
        }

        void LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut) override
        {
            ps2_bench::Scope benchZone(ps2_bench::Backend);
            std::lock_guard<std::mutex> lock(m_vramMutex);
            m_lastTex0 = tex0;
            m_hasLastTex0 = true;

            if (tex0.cld == 0u || tex0.cld >= 6u)
                return;
            if (!isFourBitIndexedPsm(tex0.psm) && !isEightBitIndexedPsm(tex0.psm))
                return;
            if (!m_vram)
                return;

            switch (tex0.cld)
            {
            case 1u:
                break;
            case 2u:
                m_clutCbp[0] = tex0.cbp;
                break;
            case 3u:
                m_clutCbp[1] = tex0.cbp;
                break;
            case 4u:
                if (m_clutCbp[0] == tex0.cbp)
                    return;
                m_clutCbp[0] = tex0.cbp;
                break;
            case 5u:
                if (m_clutCbp[1] == tex0.cbp)
                    return;
                m_clutCbp[1] = tex0.cbp;
                break;
            default:
                return;
            }

            const bool fourBit = isFourBitIndexedPsm(tex0.psm);
            const bool sixteenBit = (tex0.cpsm == GS_PSM_CT16 || tex0.cpsm == GS_PSM_CT16S);
            const bool thirtyTwoBit = (tex0.cpsm == GS_PSM_CT32 || tex0.cpsm == GS_PSM_CT24);
            if (!sixteenBit && !thirtyTwoBit)
                return;

            // Fast path: CSM1 CLUT uploaded via RawClutSlot (avoids materializing any co-located texture page!).
            if (tex0.csm == 0u)
            {
                auto cit = m_rawClutSlots.find(tex0.cbp);
                if (cit != m_rawClutSlots.end() && cit->second.valid && cit->second.dpsm == tex0.cpsm)
                {
                    const RawClutSlot &cs = cit->second;
                    const bool dimsOk = fourBit ? (cs.rrw >= 8u && cs.rrh >= 2u) : (cs.rrw >= 16u && cs.rrh >= 16u);
                    if (dimsOk)
                    {
                        ++m_clutGen;
                        m_l1Valid = false;
                        m_cachedSubmitVersion = 0u;
                        m_lastDrawOpVersion = 0u;
                        const uint32_t entryCount = fourBit ? 16u : 256u;
                        const uint32_t csaMask = sixteenBit ? 0x1Fu : 0x0Fu;
                        const uint32_t destinationBase = (static_cast<uint32_t>(tex0.csa) & csaMask) << 4u;
                        const bool loadCsm1Suffix = (thirtyTwoBit && !fourBit);
                        const uint32_t firstEntry = loadCsm1Suffix ? destinationBase : 0u;
                        for (uint32_t entry = firstEntry; entry < entryCount; ++entry)
                        {
                            const uint32_t sourceIndex = swizzleClutIndexCSM1(entry);
                            const uint32_t sourceX = sourceIndex & 0x0Fu;
                            const uint32_t sourceY = sourceIndex >> 4u;
                            const uint32_t raw = cs.pixels[sourceY * cs.rrw + sourceX];
                            const uint32_t destination = (loadCsm1Suffix ? entry : destinationBase + entry) & (sixteenBit ? 0x1FFu : 0x0FFu);
                            if (sixteenBit)
                            {
                                m_clut[destination] = static_cast<uint16_t>(raw);
                            }
                            else
                            {
                                m_clut[destination] = static_cast<uint16_t>(raw & 0xFFFFu);
                                m_clut[destination + 256u] = static_cast<uint16_t>(raw >> 16u);
                            }
                        }
                        return;
                    }
                }
            }

            // Ensure any deferred texture/CLUT slot overlapping the CLUT source pages is materialized first.
            const uint32_t srcW = (tex0.csm == 0u) ? 1u : std::max<uint32_t>(texclut.cbw, 1u);
            const uint32_t maxX = (tex0.csm == 0u) ? 15u : ((static_cast<uint32_t>(texclut.cou) << 4u) + 255u);
            const uint32_t maxY = (tex0.csm == 0u) ? 15u : texclut.cov;
            const PageSpan clutSpan = pageSpan(tex0.cbp, srcW, tex0.cpsm, 0u, 0u, maxX, maxY);
            materializePagesUnlocked(clutSpan);
            materializeClutsInSpanUnlocked(clutSpan);

            ++m_clutGen;
            m_l1Valid = false;
            m_cachedSubmitVersion = 0u;
            m_lastDrawOpVersion = 0u;
            const uint32_t entryCount = fourBit ? 16u : 256u;
            const uint32_t csaMask = sixteenBit ? 0x1Fu : 0x0Fu;
            const uint32_t destinationBase = (static_cast<uint32_t>(tex0.csa) & csaMask) << 4u;
            const bool loadCsm1Suffix = (tex0.csm == 0u && thirtyTwoBit && !fourBit);
            const uint32_t firstEntry = loadCsm1Suffix ? destinationBase : 0u;

            for (uint32_t entry = firstEntry; entry < entryCount; ++entry)
            {
                uint32_t sourceX = 0u;
                uint32_t sourceY = 0u;
                uint32_t sourceWidth = 1u;
                if (tex0.csm == 0u)
                {
                    const uint32_t sourceIndex = swizzleClutIndexCSM1(entry);
                    sourceX = sourceIndex & 0x0Fu;
                    sourceY = sourceIndex >> 4u;
                }
                else
                {
                    sourceWidth = texclut.cbw != 0u ? static_cast<uint32_t>(texclut.cbw) : 1u;
                    sourceX = (static_cast<uint32_t>(texclut.cou) << 4u) + entry;
                    sourceY = static_cast<uint32_t>(texclut.cov);
                }

                const uint32_t raw = m_readVram[tex0.cpsm & 0x3Fu](m_vram, tex0.cbp, sourceWidth, sourceX, sourceY);
                const uint32_t destination = (loadCsm1Suffix ? entry : destinationBase + entry) & (sixteenBit ? 0x1FFu : 0x0FFu);
                if (sixteenBit)
                {
                    m_clut[destination] = static_cast<uint16_t>(raw);
                }
                else
                {
                    m_clut[destination] = static_cast<uint16_t>(raw & 0xFFFFu);
                    m_clut[destination + 256u] = static_cast<uint16_t>(raw >> 16u);
                }
            }
        }

        void BeginTransfer(const GSTransferCommand &command) override
        {
            ps2_bench::Scope benchZone(ps2_bench::Backend);
            hashCheckFlip();
            if (command.direction == 0u)
                ps2_bench::count(ps2_bench::ImageTransfers);
            std::lock_guard<std::mutex> lock(m_vramMutex);
            m_transfer = command;
            m_transferState.x = command.trxpos.dsax;
            m_transferState.y = command.trxpos.dsay;
            m_transferState.totalPixels = static_cast<uint32_t>(command.trxreg.rrw) * static_cast<uint32_t>(command.trxreg.rrh);
            m_transferState.copiedPixels = 0u;
            m_transferState.direction = command.direction;
            m_transferState.localToHostPendingBytes = 0u;
            m_uploadCarryBytes = 0u;
            dumpLine("TRX dir=%u sbp=0x%04X sbw=%u %s ssa=(%u,%u) dbp=0x%04X(pg 0x%03X) dbw=%u %s dsa=(%u,%u) rr=%ux%u",
                     command.direction, command.bitbltbuf.sbp, command.bitbltbuf.sbw, dumpPsmName(command.bitbltbuf.spsm),
                     command.trxpos.ssax, command.trxpos.ssay, command.bitbltbuf.dbp, (command.bitbltbuf.dbp >> 5u) & 0x1FFu,
                     command.bitbltbuf.dbw, dumpPsmName(command.bitbltbuf.dpsm), command.trxpos.dsax, command.trxpos.dsay,
                     command.trxreg.rrw, command.trxreg.rrh);

            if (command.direction == 2u)
                performLocalToLocalUnlocked();
            else if (command.direction == 1u)
                performLocalToHostUnlocked();
        }

        void UploadImage(const uint8_t *data, uint32_t sizeBytes) override
        {
            if (!data || sizeBytes == 0u)
                return;
            ps2_bench::Scope benchZone(ps2_bench::Backend);
            hashCheckFlip();
            ps2_bench::count(ps2_bench::ImageBytes, sizeBytes);

            bool finishedFbUpload = false;
            uint32_t fbFbp = 0u, fbX = 0u, fbY = 0u, fbW = 0u, fbH = 0u;
            std::vector<uint8_t> fbPixels;

            {
                std::lock_guard<std::mutex> lock(m_vramMutex);
                if (!m_vram || m_transferState.direction != 0u)
                    return;
                if (m_transfer.trxreg.rrw == 0u || m_transfer.trxreg.rrh == 0u || m_transferState.totalPixels == 0u)
                    return;

                const uint32_t dbp = m_transfer.bitbltbuf.dbp;
                const uint32_t dbw = std::max<uint32_t>(m_transfer.bitbltbuf.dbw, 1u);
                const uint8_t dpsm = m_transfer.bitbltbuf.dpsm;
                const uint32_t rrw = m_transfer.trxreg.rrw;
                const uint32_t rrh = m_transfer.trxreg.rrh;
                const uint32_t dsax = m_transfer.trxpos.dsax;
                const uint32_t dsay = m_transfer.trxpos.dsay;
                const uint32_t totalPixels = m_transferState.totalPixels;

                const bool isColorPsm = (dpsm == GS_PSM_CT32 || dpsm == GS_PSM_CT24 || dpsm == GS_PSM_CT16 || dpsm == GS_PSM_CT16S);
                // Framebuffers (front/back) are >= 512 px wide (dbw >= 8), while textures are <= 256 px (dbw <= 4).
                // Matching dbw >= 8 catches full-frame, vertical-strip (16x448), and macroblock (16x16) FMV uploads
                // into either front or back buffer without false-triggering on texture slots.
                const bool isKnownFb = ((dbp & 31u) == 0u && isColorPsm && dbw >= 8u &&
                                        dsax < kHostFrameWidth && dsay < kHostFrameHeight);

                // FAST PATH 1: Small CSM1 CLUT uploads (<=16x16 color) kept in m_rawClutSlots so they
                // never force materialization of a co-located texture slot or get clobbered by later materialization.
                // Skip if an existing texture RawUploadSlot starts at this exact dbp (e.g. a 16x16 texture
                // reusing texture slot 0/1) — let that fall through so m_rawSlots[dbp] is properly replaced.
                const uint32_t expectedBytes = transferByteSize(dpsm, totalPixels);
                if (!isKnownFb &&
                    isColorPsm &&
                    dsax == 0u && dsay == 0u &&
                    m_transferState.copiedPixels == 0u &&
                    rrw <= 16u && rrh <= 16u &&
                    totalPixels > 0u && totalPixels <= 256u &&
                    expectedBytes != 0u &&
                    sizeBytes >= expectedBytes &&
                    m_rawSlots.find(dbp) == m_rawSlots.end())
                {
                    RawClutSlot &cs = m_rawClutSlots[dbp];
                    cs.valid = true;
                    cs.dbp = dbp;
                    cs.dbw = dbw;
                    cs.dpsm = dpsm;
                    cs.rrw = rrw;
                    cs.rrh = rrh;
                    cs.page = (dbp / 32u) % kVramPageCount;
                    if (dpsm == GS_PSM_CT32)
                    {
                        std::memcpy(cs.pixels.data(), data, totalPixels * 4u);
                    }
                    else if (dpsm == GS_PSM_CT24)
                    {
                        for (uint32_t i = 0; i < totalPixels; ++i)
                        {
                            uint32_t v = 0u;
                            std::memcpy(&v, data + i * 3u, 3);
                            cs.pixels[i] = v;
                        }
                    }
                    else
                    {
                        for (uint32_t i = 0; i < totalPixels; ++i)
                        {
                            uint16_t v = 0u;
                            std::memcpy(&v, data + i * 2u, 2);
                            cs.pixels[i] = v;
                        }
                    }
                    m_l1Valid = false;
                    m_cachedSubmitVersion = 0u;
                    m_lastDrawOpVersion = 0u;
                    markVramUploadUnlocked(dbp, dbw, dpsm, 0u, 0u, rrw, rrh);
                    dumpUpload("clut16", dbp, dbw, dpsm, dsax, dsay, rrw, rrh, sizeBytes,
                               pageSpan(dbp, dbw, dpsm, 0u, 0u, rrw - 1u, rrh - 1u), false);
                    m_transferState.copiedPixels = totalPixels;
                    m_transferState.direction = 3u;
                    m_transferState.totalPixels = 0u;
                    return;
                }

                // FAST PATH 2: Deferred/Lazy VRAM materialization for full-rect texture uploads (>256 pixels).
                // Avoids swizzling 16-64 KB per texture into m_vram when the texture is already cached in OpenGL!
                if (!isKnownFb &&
                    dsax == 0u && dsay == 0u &&
                    m_transferState.copiedPixels == 0u &&
                    totalPixels > 256u &&
                    expectedBytes != 0u &&
                    sizeBytes >= expectedBytes)
                {
                    const PageSpan span = pageSpan(dbp, dbw, dpsm, 0u, 0u, rrw - 1u, rrh - 1u);

                    // Invalidate any cached raw CLUT whose VRAM page falls inside this upload's page span.
                    if (!m_rawClutSlots.empty())
                    {
                        for (auto cit = m_rawClutSlots.begin(); cit != m_rawClutSlots.end(); )
                        {
                            bool overlaps = (cit->first == dbp);
                            if (!overlaps)
                            {
                                const uint32_t cpage = cit->second.page;
                                for (uint32_t i = 0; i < span.count; ++i)
                                {
                                    if (((span.first + i) % kVramPageCount) == cpage)
                                    {
                                        overlaps = true;
                                        break;
                                    }
                                }
                            }
                            if (overlaps)
                                cit = m_rawClutSlots.erase(cit);
                            else
                                ++cit;
                        }
                    }

                    // Materialize any DIFFERENT overlapping unmaterialized slots so non-overwritten regions remain intact.
                    for (uint32_t i = 0; i < span.count; ++i)
                    {
                        const uint32_t p = (span.first + i) % kVramPageCount;
                        const uint32_t prevDbp = m_pageSlotDbp[p];
                        if (prevDbp != kNoSlot && prevDbp != dbp)
                        {
                            auto pit = m_rawSlots.find(prevDbp);
                            if (pit != m_rawSlots.end() && !pit->second.materialized)
                                materializeSlotUnlocked(pit->second);
                        }
                    }

                    // Overwrite existing slot at this dbp: if the old slot had uncovered pages,
                    // materialize it first so tail pages in m_vram stay valid.
                    RawUploadSlot &slot = m_rawSlots[dbp];
                    if (slot.valid)
                    {
                        if (!slot.materialized && (slot.span.first != span.first || slot.span.count > span.count))
                            materializeSlotUnlocked(slot);
                        for (uint32_t i = 0; i < slot.span.count; ++i)
                        {
                            const uint32_t p = (slot.span.first + i) % kVramPageCount;
                            if (m_pageSlotDbp[p] == dbp)
                                m_pageSlotDbp[p] = kNoSlot;
                        }
                    }

                    slot.valid = true;
                    slot.materialized = false;
                    slot.dbp = dbp;
                    slot.dbw = dbw;
                    slot.dpsm = dpsm;
                    slot.rrw = rrw;
                    slot.rrh = rrh;
                    slot.span = span;
                    slot.rawHash = hashBytes64(data, expectedBytes);
                    slot.rawBytesShared.reset();
                    slot.rawBytes.assign(data, data + expectedBytes);

                    for (uint32_t i = 0; i < span.count; ++i)
                    {
                        const uint32_t p = (span.first + i) % kVramPageCount;
                        if (m_fbGpuWriteSeq[p] != 0u)
                            m_fbVramUploadSeq[p] = ++m_fbSeqCounter;
                    }

                    m_l1Valid = false;
                    m_cachedSubmitVersion = 0u;
                    m_lastDrawOpVersion = 0u;
                    for (uint32_t i = 0; i < span.count; ++i)
                    {
                        const uint32_t p = (span.first + i) % kVramPageCount;
                        m_pageSlotDbp[p] = dbp;
                        ++m_pageGen[p];
                        m_pageHashDirty[p] = true;
                    }
                    markVramUploadUnlocked(dbp, dbw, dpsm, 0u, 0u, rrw, rrh);
                    dumpUpload("fast", dbp, dbw, dpsm, dsax, dsay, rrw, rrh, sizeBytes, span, true);

                    m_transferState.copiedPixels = totalPixels;
                    m_transferState.direction = 3u;
                    m_transferState.totalPixels = 0u;
                    return;
                }

                // Slow / exact path (small non-CLUT uploads, partial-rect uploads, multi-chunk uploads, FB uploads):
                // Always materialize any deferred slots touching these pages BEFORE writing.
                const PageSpan span = pageSpan(dbp, dbw, dpsm, dsax, dsay, dsax + rrw - 1u, dsay + rrh - 1u);
                materializePagesUnlocked(span);
                materializeClutsInSpanUnlocked(span);

                const bool directFullFbLinear = isKnownFb &&
                                                m_transferState.copiedPixels == 0u &&
                                                sizeBytes >= expectedBytes &&
                                                (dpsm == GS_PSM_CT32 || dpsm == GS_PSM_CT24);

                // A framebuffer upload (FMV) replaces part of a live render target: first bring the
                // target up to date with older transfers, so the blit below only adds this one.
                if (isKnownFb && m_transferState.copiedPixels == 0u)
                    syncRenderTargetFromVramUnlocked((dbp >> 5u) & 0x1FFu, dbw, dpsm,
                                                     kHostFrameWidth - 1u, kHostFrameHeight - 1u);
                writeLinearToVramUnlocked(dpsm, dbp, dbw, dsax, dsay, rrw, data, sizeBytes);
                markPagesDirtyUnlocked(span);
                markVramUploadUnlocked(dbp, dbw, dpsm, dsax, dsay, rrw, rrh);
                dumpUpload(isKnownFb ? "slow-fb" : "slow", dbp, dbw, dpsm, dsax, dsay, rrw, rrh, sizeBytes, span, true);
                for (uint32_t i = 0; i < span.count; ++i)
                {
                    const uint32_t p = (span.first + i) % kVramPageCount;
                    if (m_fbGpuWriteSeq[p] != 0u)
                        m_fbVramUploadSeq[p] = ++m_fbSeqCounter;
                }

                if (m_transferState.direction == 3u && isKnownFb)
                {
                    const uint32_t fbp = (dbp >> 5u) & 0x1FFu;
                    m_fbVramUploadSeq[fbp] = ++m_fbSeqCounter;
                    // The BlitVramToFb op queued below writes this transfer into the target texture.
                    m_fbVramSyncSeq[fbp] = m_fbSeqCounter;
                    fbFbp = fbp;
                    fbX = dsax;
                    fbY = dsay;
                    fbW = std::min<uint32_t>(rrw, kHostFrameWidth - dsax);
                    fbH = std::min<uint32_t>(rrh, kHostFrameHeight - dsay);
                    fbPixels.resize(static_cast<size_t>(fbW) * fbH * 4u);
                    if (directFullFbLinear && dpsm == GS_PSM_CT32)
                    {
                        for (uint32_t y = 0; y < fbH; ++y)
                        {
                            std::memcpy(fbPixels.data() + static_cast<size_t>(y) * fbW * 4u,
                                        data + static_cast<size_t>(y) * rrw * 4u,
                                        static_cast<size_t>(fbW) * 4u);
                        }
                    }
                    else if (directFullFbLinear && dpsm == GS_PSM_CT24)
                    {
                        for (uint32_t y = 0; y < fbH; ++y)
                        {
                            const uint8_t *src = data + static_cast<size_t>(y) * rrw * 3u;
                            uint8_t *dst = fbPixels.data() + static_cast<size_t>(y) * fbW * 4u;
                            for (uint32_t x = 0; x < fbW; ++x)
                            {
                                dst[x * 4u + 0u] = src[x * 3u + 0u];
                                dst[x * 4u + 1u] = src[x * 3u + 1u];
                                dst[x * 4u + 2u] = src[x * 3u + 2u];
                                dst[x * 4u + 3u] = 0x80u;
                            }
                        }
                    }
                    else
                    {
                        const auto readFn = m_readVram[dpsm & 0x3Fu];
                        for (uint32_t y = 0; y < fbH; ++y)
                        {
                            uint8_t *dst = fbPixels.data() + static_cast<size_t>(y) * fbW * 4u;
                            for (uint32_t x = 0; x < fbW; ++x)
                            {
                                uint32_t px = readFn(m_vram, dbp, dbw, dsax + x, dsay + y);
                                if (dpsm == GS_PSM_CT16 || dpsm == GS_PSM_CT16S)
                                    px = Rgba5551ToRgba8888(static_cast<uint16_t>(px));
                                else if (dpsm == GS_PSM_CT24)
                                    px |= 0x80000000u;
                                dst[x * 4u + 0u] = static_cast<uint8_t>(px);
                                dst[x * 4u + 1u] = static_cast<uint8_t>(px >> 8u);
                                dst[x * 4u + 2u] = static_cast<uint8_t>(px >> 16u);
                                dst[x * 4u + 3u] = static_cast<uint8_t>(px >> 24u);
                            }
                        }
                    }
                    finishedFbUpload = true;
                }
            }

            if (finishedFbUpload)
            {
                std::lock_guard<std::recursive_mutex> stagingLock(m_stagingMutex);
                GlOp op{};
                op.kind = GlOp::Kind::BlitVramToFb;
                op.state.fbp = fbFbp;
                op.blitX = fbX;
                op.blitY = fbY;
                op.blitW = fbW;
                op.blitH = fbH;
                op.blitDataOffset = static_cast<uint32_t>(m_eeStaging.blitPixels.size());
                m_eeStaging.blitPixels.insert(m_eeStaging.blitPixels.end(), fbPixels.begin(), fbPixels.end());
                m_eeStaging.ops.push_back(op);
                m_lastDrawOpVersion = 0u;
                flushStagingToShared();
            }
        }

        void Flush() override
        {
            // Deferred until m_eeStaging reaches 8192 vertices or Sync() is called at frame/finish boundary.
        }

        void TextureFlush() override
        {
            std::lock_guard<std::recursive_mutex> stagingLock(m_stagingMutex);
            m_l1Valid = false;
            m_cachedSubmitVersion = 0u;
            m_lastDrawOpVersion = 0u;
        }

        void Sync(GSSyncReason reason) override
        {
            std::lock_guard<std::recursive_mutex> stagingLock(m_stagingMutex);
            ps2_bench::Scope benchZone(ps2_bench::Backend);
            // Presentation, Finish, and Reset run while GS::m_stateMutex is held, so flushing
            // m_eeStaging -> m_eeBatch is race-free from either the EE thread or the main thread.
            if (reason == GSSyncReason::Presentation)
                dumpOnPresentation();
            if (reason == GSSyncReason::Presentation ||
                reason == GSSyncReason::Reset ||
                reason == GSSyncReason::DebugReadback)
            {
                flushStagingToShared(true);
            }
            else if (reason == GSSyncReason::Finish ||
                     (m_hasProducerTid && std::this_thread::get_id() == m_producerTid))
            {
                flushStagingToShared();
            }
        }

        bool ClearFramebuffer(const GSContext &context, uint32_t rgba) override
        {
            std::lock_guard<std::recursive_mutex> stagingLock(m_stagingMutex);
            ps2_bench::Scope benchZone(ps2_bench::Backend);
            hashCheckFlip();
            const uint8_t psm = context.frame.psm;
            if (!m_vram || context.frame.fbw == 0u ||
                (psm != GS_PSM_CT32 && psm != GS_PSM_CT24 && psm != GS_PSM_CT16 && psm != GS_PSM_CT16S))
                return false;

            uint8_t r = static_cast<uint8_t>(rgba);
            uint8_t g = static_cast<uint8_t>(rgba >> 8u);
            uint8_t b = static_cast<uint8_t>(rgba >> 16u);
            uint8_t a = static_cast<uint8_t>(rgba >> 24u);
            if ((context.fba & 1ull) != 0ull && psm != GS_PSM_CT24)
                a |= 0x80u;

            GlOp op{};
            op.kind = GlOp::Kind::ClearFb;
            op.state.fbp = context.frame.fbp & 0x1FFu;
            op.state.zbp = context.zbuf.zbp & 0x1FFu;
            op.state.fpsm = psm;
            op.state.fbmsk = context.frame.fbmsk;
            op.state.sx0 = context.scissor.x0;
            op.state.sy0 = context.scissor.y0;
            op.state.sx1 = std::max<uint16_t>(context.scissor.x0, context.scissor.x1);
            op.state.sy1 = std::max<uint16_t>(context.scissor.y0, context.scissor.y1);
            op.clearRgba = static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8u) |
                           (static_cast<uint32_t>(b) << 16u) | (static_cast<uint32_t>(a) << 24u);

            // ClearFramebuffer is always invoked while GS::m_stateMutex is held.
            if (!m_inPreview)
            {
                m_activeSceneFbp = op.state.fbp;
                m_activeSceneZbp = op.state.zbp;
            }
            // The clear replaces the target from (0,0) to the scissor end unless FBMSK keeps bits.
            const uint32_t liveBits = (psm == GS_PSM_CT24) ? 0x00FFFFFFu
                                      : (psm == GS_PSM_CT16 || psm == GS_PSM_CT16S) ? 0x80F8F8F8u
                                                                                     : 0xFFFFFFFFu;
            if (context.scissor.x0 == 0u && context.scissor.y0 == 0u && (context.frame.fbmsk & liveBits) == 0u)
                skipRenderTargetSync(context);
            else
                syncRenderTargetFromVram(context);
            dumpLine("CLEAR fb=0x%03X fbw=%u %s z=0x%03X rgba=%08X sc=(%u,%u)-(%u,%u) fbmsk=%08X",
                     op.state.fbp, context.frame.fbw, dumpPsmName(psm), op.state.zbp, op.clearRgba,
                     op.state.sx0, op.state.sy0, op.state.sx1, op.state.sy1, op.state.fbmsk);
            m_eeStaging.ops.push_back(op);
            m_lastDrawOpVersion = 0u;
            m_cachedSubmitVersion = 0u;
            flushStagingToShared();
            m_fbGpuWriteSeq[op.state.fbp] = ++m_fbSeqCounter;
            return true;
        }

        uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override
        {
            std::lock_guard<std::mutex> lock(m_vramMutex);
            if (!dst || maxBytes == 0u || m_localToHostReadPos >= m_localToHostBuffer.size())
                return 0u;
            const size_t count = std::min<size_t>(maxBytes, m_localToHostBuffer.size() - m_localToHostReadPos);
            std::memcpy(dst, m_localToHostBuffer.data() + m_localToHostReadPos, count);
            m_localToHostReadPos += count;
            m_transferState.localToHostPendingBytes = m_localToHostBuffer.size() - m_localToHostReadPos;
            return static_cast<uint32_t>(count);
        }

        uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override
        {
            std::lock_guard<std::mutex> lock(m_vramMutex);
            if (!m_vram)
                return 0u;
            const PageSpan span = pageSpan(base, std::max<uint32_t>(bw, 1u), psm, x, y, x, y);
            const_cast<CithPs2GlBackend *>(this)->materializePagesUnlocked(span);
            const_cast<CithPs2GlBackend *>(this)->materializeClutsInSpanUnlocked(span);
            return m_readVram[psm & 0x3Fu](m_vram, base, bw, x, y);
        }

        void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override
        {
            std::lock_guard<std::mutex> lock(m_vramMutex);
            if (!m_vram)
                return;
            const PageSpan span = pageSpan(base, std::max<uint32_t>(bw, 1u), psm, x, y, x, y);
            materializePagesUnlocked(span);
            materializeClutsInSpanUnlocked(span);
            m_writeVram[psm & 0x3Fu](m_vram, base, bw, x, y, value);
            markPagesDirtyUnlocked(span);
        }

        void SnapshotVram(std::vector<uint8_t> &out) const override
        {
            std::lock_guard<std::mutex> lock(m_vramMutex);
            if (!m_vram || m_vramSize == 0u)
            {
                out.clear();
                return;
            }
            const_cast<CithPs2GlBackend *>(this)->materializeAllSlotsUnlocked();
            out.assign(m_vram, m_vram + m_vramSize);
        }

        GSTransferSnapshot GetTransferSnapshot() const override
        {
            std::lock_guard<std::mutex> lock(m_vramMutex);
            GSTransferSnapshot res = m_transferState;
            res.localToHostPendingBytes = (m_localToHostReadPos < m_localToHostBuffer.size())
                                              ? (m_localToHostBuffer.size() - m_localToHostReadPos)
                                              : 0u;
            return res;
        }

        PresentationFrame Present(const GSPresentationRequest &request) override
        {
            ensureGlInitialized();

            GSPresentationRequest req = request;
            const uint64_t benchT0 = benchNowUs();
            m_glBatch.clear();
            m_glBatch.shrinkIfOversized();
            {
                std::lock_guard<std::mutex> qlock(m_queueMutex);
                g_benchLockUs.fetch_add(benchNowUs() - benchT0, std::memory_order_relaxed);
                std::swap(m_glBatch.verts, m_eeBatch.verts);
                std::swap(m_glBatch.nativeVerts, m_eeBatch.nativeVerts);
                std::swap(m_glBatch.nativeDraws, m_eeBatch.nativeDraws);
                std::swap(m_glBatch.ops, m_eeBatch.ops);
                std::swap(m_glBatch.texUploads, m_eeBatch.texUploads);
                std::swap(m_glBatch.texDeletes, m_eeBatch.texDeletes);
                std::swap(m_glBatch.blitPixels, m_eeBatch.blitPixels);
                std::swap(m_glBatch.catMaterials, m_eeBatch.catMaterials);
                m_eeBatchTaken.store(true, std::memory_order_release);
                if (m_displayRegs)
                {
                    req.pmode = m_displayRegs->pmode;
                    req.smode2 = m_displayRegs->smode2;
                    req.dispfb1 = m_displayRegs->dispfb1;
                    req.display1 = m_displayRegs->display1;
                    req.dispfb2 = m_displayRegs->dispfb2;
                    req.display2 = m_displayRegs->display2;
                    req.bgcolor = m_displayRegs->bgcolor;
                }
            }

            GLint savedVp[4] = {0, 0, 640, 480};
            glGetIntegerv(GL_VIEWPORT, savedVp);

            g_benchCalls.fetch_add(1u, std::memory_order_relaxed);
            g_benchOps.fetch_add(m_glBatch.ops.size(), std::memory_order_relaxed);
            g_benchTexUploads.fetch_add(m_glBatch.texUploads.size(), std::memory_order_relaxed);
            g_benchTexDeletes.fetch_add(m_glBatch.texDeletes.size(), std::memory_order_relaxed);
            g_benchBlitBytes.fetch_add(m_glBatch.blitPixels.size(), std::memory_order_relaxed);
            const uint64_t benchT1 = benchNowUs();
            executeGlBatch();
            g_benchExecUs.fetch_add(benchNowUs() - benchT1, std::memory_order_relaxed);

            latchDirectPresentation(req);

            PresentationFrame result{};
            result.width = m_latchedDispW ? m_latchedDispW : kDefaultDisplayWidth;
            result.height = m_latchedDispH ? m_latchedDispH : kDefaultDisplayHeight;
            result.displayFbp = m_latchedFbp;
            result.sourceFbp = m_latchedFbp;

            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glBindVertexArray(0);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            glUseProgram(0);
            glDisable(GL_SCISSOR_TEST);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_MULTISAMPLE);
            glDisable(GL_CULL_FACE);
            glEnable(GL_BLEND);
            glBlendEquation(GL_FUNC_ADD);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glDepthMask(GL_TRUE);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, 0);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glPixelStorei(GL_PACK_ALIGNMENT, 4);
            glPixelStorei(GL_PACK_ROW_LENGTH, 0);
            glViewport(savedVp[0], savedVp[1], savedVp[2], savedVp[3]);
            g_benchPresentUs.fetch_add(benchNowUs() - benchT0, std::memory_order_relaxed);

            return result;
        }

        bool presentDirectToScreen(int screenW, int screenH)
        {
            if (!m_glReady || m_latchedColorTex == 0u || screenW <= 0 || screenH <= 0)
                return false;

            rlDrawRenderBatchActive();
            // PS2X_PERF_LOG / CITH_PS2_BENCH: one line whenever the present geometry changes (window size,
            // 4:3 pillarbox in movies, render preset), to tell a wrong screen size from a wrong picture.
            static const bool s_logGeometry = std::getenv("PS2X_PERF_LOG") || std::getenv("CITH_PS2_BENCH");
            GLint hostVp[4] = {};
            if (s_logGeometry)
                glGetIntegerv(GL_VIEWPORT, hostVp); // the host's own viewport

            const bool wide = g_desiredWidescreen.load(std::memory_order_relaxed) &&
                              !cith::bridge().inFmv.load(std::memory_order_relaxed);
            const double targetAspect = wide ? (16.0 / 9.0) : (4.0 / 3.0);
            const double winAspect = static_cast<double>(screenW) / static_cast<double>(screenH);

            int dstW = screenW;
            int dstH = screenH;
            if (winAspect > targetAspect)
                dstW = std::max(1, static_cast<int>(std::lround(static_cast<double>(screenH) * targetAspect)));
            else
                dstH = std::max(1, static_cast<int>(std::lround(static_cast<double>(screenW) / targetAspect)));
            const int dstX = (screenW - dstW) / 2;
            const int dstY = (screenH - dstH) / 2;

            g_presentDstX.store(dstX, std::memory_order_relaxed);
            g_presentDstY.store(dstY, std::memory_order_relaxed);
            g_presentDstW.store(dstW, std::memory_order_relaxed);
            g_presentDstH.store(dstH, std::memory_order_relaxed);
            g_presentDispW.store(static_cast<int>(m_latchedDispW), std::memory_order_relaxed);
            g_presentDispH.store(static_cast<int>(m_latchedDispH), std::memory_order_relaxed);
            g_presentOrigX.store(static_cast<int>(m_latchedOriginX), std::memory_order_relaxed);
            g_presentOrigY.store(static_cast<int>(m_latchedOriginY), std::memory_order_relaxed);

            const GLint srcX0 = static_cast<GLint>(std::lround(m_latchedOriginX * m_scaleX));
            const GLint srcY0 = static_cast<GLint>(std::lround(m_latchedOriginY * m_scaleY));
            const GLint srcX1 = std::min<GLint>(static_cast<GLint>(m_internalW),
                                                static_cast<GLint>(std::lround((m_latchedOriginX + m_latchedDispW) * m_scaleX)));
            const GLint srcY1 = std::min<GLint>(static_cast<GLint>(m_internalH),
                                                static_cast<GLint>(std::lround((m_latchedOriginY + m_latchedDispH) * m_scaleY)));

            if (srcX1 <= srcX0 || srcY1 <= srcY0)
                return false;

            glDisable(GL_SCISSOR_TEST);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_BLEND);
            glDisable(GL_CULL_FACE);
            glDisable(GL_MULTISAMPLE);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glViewport(0, 0, screenW, screenH);
            glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            const GLint srcW = srcX1 - srcX0;
            const GLint srcH = srcY1 - srcY0;
            if (s_logGeometry)
            {
                static int s_last[6] = {};
                const int now[6] = {screenW, screenH, dstW, dstH, srcW, srcH};
                if (std::memcmp(now, s_last, sizeof(now)) != 0)
                {
                    std::memcpy(s_last, now, sizeof(now));
                    std::fprintf(stderr, "[cith-present] screen=%dx%d dst=%dx%d@%d,%d src=%dx%d tex=%ux%u wide=%d path=%s host_vp=%dx%d\n",
                                 screenW, screenH, dstW, dstH, dstX, dstY, srcW, srcH, m_latchedTexW, m_latchedTexH, wide ? 1 : 0,
                                 (m_presentProg != 0u && (srcW > dstW || srcH > dstH)) ? "shader" : "blit", hostVp[2], hostVp[3]);
                }
            }
            if (m_presentProg != 0u && m_latchedTexW > 0u && m_latchedTexH > 0u && (srcW > dstW || srcH > dstH))
            {
                glViewport(dstX, dstY, dstW, dstH);
                glUseProgram(m_presentProg);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, m_latchedColorTex);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                const float texW = static_cast<float>(m_latchedTexW);
                const float texH = static_cast<float>(m_latchedTexH);
                glUniform1i(m_uPresentTex, 0);
                glUniform4f(m_uPresentUvRect,
                            static_cast<float>(srcX0) / texW,
                            static_cast<float>(srcY0) / texH,
                            static_cast<float>(srcX1) / texW,
                            static_cast<float>(srcY1) / texH);
                glUniform2f(m_uPresentTexelStep,
                            0.25f * static_cast<float>(srcW) / (static_cast<float>(dstW) * texW),
                            0.25f * static_cast<float>(srcH) / (static_cast<float>(dstH) * texH));
                glBindVertexArray(m_presentVao);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
                glBindTexture(GL_TEXTURE_2D, 0);
                glBindVertexArray(0);
                glUseProgram(0);
            }
            else
            {
                glBindFramebuffer(GL_READ_FRAMEBUFFER, m_readFbo);
                glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_latchedColorTex, 0);
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
                // Flip Y: PS2 GS y=0 (top) is at GL texture y=0 (bottom), while backbuffer y=screenH is window top.
                glBlitFramebuffer(srcX0, srcY0, srcX1, srcY1,
                                  dstX, dstY + dstH, dstX + dstW, dstY,
                                  GL_COLOR_BUFFER_BIT, GL_LINEAR);
            }
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glEnable(GL_BLEND);
            glBlendEquation(GL_FUNC_ADD);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glViewport(0, 0, screenW, screenH);
            return true;
        }

    private:
        using ReadVramFunc = uint32_t (*)(uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t);
        using WriteVramFunc = void (*)(uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);

        struct CachedTex
        {
            uint32_t handle = 0;
            uint64_t lastUse = 0;
            uint16_t width = 0;
            uint16_t height = 0;
        };

        struct GlTexObj
        {
            GLuint id = 0;
            uint8_t linear = 1;
            uint8_t wrapU = 0;
            uint8_t wrapV = 0;
        };

        struct RawClutSlot
        {
            bool valid = false;
            uint32_t dbp = 0;
            uint32_t dbw = 1;
            uint8_t dpsm = 0;
            uint32_t rrw = 0;
            uint32_t rrh = 0;
            uint32_t page = 0;
            std::array<uint32_t, 256> pixels{};
        };

        void materializeClutSlotUnlocked(const RawClutSlot &cs)
        {
            if (!cs.valid || !m_vram)
                return;
            const auto writeFn = m_writeVram[cs.dpsm & 0x3Fu];
            for (uint32_t y = 0; y < cs.rrh; ++y)
                for (uint32_t x = 0; x < cs.rrw; ++x)
                    writeFn(m_vram, cs.dbp, cs.dbw, x, y, cs.pixels[y * cs.rrw + x]);
            m_pageHashDirty[cs.page] = true;
            ++m_pageGen[cs.page];
        }

        // ---- Render target <-> transfer coherency -------------------------------------------
        // On the GS, render targets and textures/CLUTs live in the same local memory: a host->local
        // transfer into memory that is also a FRAME buffer replaces those framebuffer pixels.
        // This backend keeps render targets in GL textures and transfers in m_vram, so it records
        // every block a transfer writes (m_blockUploadSeq) and, before the next draw into a target,
        // copies the blocks written since that target was last drawn/synced from m_vram into the
        // target's texture (syncRenderTargetFromVram). Without that, a draw with a masked FRAME
        // (e.g. alpha-only writes over a freshly uploaded texture) keeps the stale GL contents and
        // later reads of that memory as a texture (FBO path) return the old render.

        void markVramUploadUnlocked(uint32_t bp, uint32_t bw, uint8_t psm,
                                    uint32_t x0, uint32_t y0, uint32_t w, uint32_t h)
        {
            if (w == 0u || h == 0u)
                return;
            bw = std::max<uint32_t>(bw, 1u);
            const uint64_t seq = ++m_fbSeqCounter;
            m_lastVramUploadSeq = seq;
            if (psm == GS_PSM_Z32 || psm == GS_PSM_Z24 || psm == GS_PSM_Z16 || psm == GS_PSM_Z16S)
            {
                // Z swizzles differ from the colour block tables: mark whole pages.
                const PageSpan span = pageSpan(bp, bw, psm, x0, y0, x0 + w - 1u, y0 + h - 1u);
                for (uint32_t i = 0; i < span.count; ++i)
                {
                    const uint32_t p = (span.first + i) % kVramPageCount;
                    for (uint32_t b = 0; b < 32u; ++b)
                        m_blockUploadSeq[p * 32u + b] = seq;
                    m_pageUploadMax[p] = seq;
                }
                return;
            }
            uint32_t tw = 8u, th = 8u;
            gsBlockDims(psm, tw, th);
            const uint32_t x1 = x0 + w - 1u;
            const uint32_t y1 = y0 + h - 1u;
            for (uint32_t y = y0 & ~(th - 1u); y <= y1; y += th)
            {
                for (uint32_t x = x0 & ~(tw - 1u); x <= x1; x += tw)
                {
                    const uint32_t blk = gsBlockOf(psm, bp, bw, x, y);
                    m_blockUploadSeq[blk] = seq;
                    m_pageUploadMax[blk >> 5u] = seq;
                }
            }
        }

        // True when a draw writes every pixel of its target from (0,0) to the scissor end without
        // reading the old contents: an opaque sprite (or clear) that covers that whole region.
        // Then the target need not be brought up to date with older transfers first (the sync
        // below covers exactly that region), which saves reading those blocks back from m_vram.
        // vertexAlpha: the alpha of an untextured primitive, or -1 when a texture supplies it.
        static bool replacesTargetUpToScissor(const GSDrawState &state, int vertexAlpha,
                                              float x0, float y0, float x1, float y1)
        {
            const GSContext &ctx = state.context;
            if (state.prim.abe || ctx.scissor.x0 != 0u || ctx.scissor.y0 != 0u || (state.scanmsk & 2u) != 0u)
                return false;
            const uint64_t test = ctx.test;
            const bool ate = (test & 1u) != 0u;
            const uint32_t atst = static_cast<uint32_t>((test >> 1) & 7u);
            const int aref = static_cast<int>((test >> 4) & 0xFFu);
            const uint32_t afail = static_cast<uint32_t>((test >> 12) & 3u);
            const bool date = ((test >> 14) & 1u) != 0u;
            const bool zte = ((test >> 16) & 1u) != 0u;
            const uint32_t ztst = static_cast<uint32_t>((test >> 17) & 3u);
            const uint8_t psm = ctx.frame.psm;
            if (date || (zte && ztst != 1u))
                return false;
            if (ate && atst != 1u && afail != 1u /* FB_ONLY writes the frame either way */)
            {
                // RGB_ONLY still writes the colour; only the alpha bits depend on the test.
                const bool alphaFree = (afail == 3u && psm == GS_PSM_CT24);
                bool passes = false;
                if (vertexAlpha >= 0)
                {
                    switch (atst)
                    {
                    case 2: passes = vertexAlpha < aref; break;
                    case 3: passes = vertexAlpha <= aref; break;
                    case 4: passes = vertexAlpha == aref; break;
                    case 5: passes = vertexAlpha >= aref; break;
                    case 6: passes = vertexAlpha > aref; break;
                    case 7: passes = vertexAlpha != aref; break;
                    default: break;
                    }
                }
                if (!passes && !alphaFree)
                    return false;
            }
            uint32_t liveBits = 0xFFFFFFFFu;
            if (psm == GS_PSM_CT24)
                liveBits = 0x00FFFFFFu;
            else if (psm == GS_PSM_CT16 || psm == GS_PSM_CT16S)
                liveBits = 0x80F8F8F8u;
            else if (psm != GS_PSM_CT32)
                return false;
            if ((ctx.frame.fbmsk & liveBits) != 0u)
                return false;
            const float needX = static_cast<float>(std::max(ctx.scissor.x0, ctx.scissor.x1)) + 1.0f;
            const float needY = static_cast<float>(std::max(ctx.scissor.y0, ctx.scissor.y1)) + 1.0f;
            return x0 <= 0.0f && y0 <= 0.0f && x1 >= needX && y1 >= needY;
        }

        // The draw about to be queued replaces the whole synced region: mark it in sync as
        // syncRenderTargetFromVramUnlocked would, without copying anything.
        void skipRenderTargetSync(const GSContext &ctx)
        {
            const uint32_t fbp = ctx.frame.fbp & 0x1FFu;
            if (m_lastVramUploadSeq > std::max(m_fbGpuWriteSeq[fbp], m_fbVramSyncSeq[fbp]))
                m_fbVramSyncSeq[fbp] = m_fbSeqCounter;
        }

        void syncRenderTargetFromVram(const GSContext &ctx)
        {
            const uint32_t fbp = ctx.frame.fbp & 0x1FFu;
            if (m_lastVramUploadSeq <= std::max(m_fbGpuWriteSeq[fbp], m_fbVramSyncSeq[fbp]))
                return;
            std::lock_guard<std::mutex> lock(m_vramMutex);
            syncRenderTargetFromVramUnlocked(fbp, ctx.frame.fbw, ctx.frame.psm,
                                             std::max<uint32_t>(ctx.scissor.x0, ctx.scissor.x1),
                                             std::max<uint32_t>(ctx.scissor.y0, ctx.scissor.y1));
        }

        // Covers the target from (0,0) to the draw's scissor end (clipped to the host frame).
        void syncRenderTargetFromVramUnlocked(uint32_t fbp, uint32_t fbw, uint8_t psm, uint32_t maxX, uint32_t maxY)
        {
            fbp &= 0x1FFu;
            const uint64_t thr = std::max(m_fbGpuWriteSeq[fbp], m_fbVramSyncSeq[fbp]);
            if (m_lastVramUploadSeq <= thr)
                return;
            m_fbVramSyncSeq[fbp] = m_fbSeqCounter;

            const bool is16 = (psm == GS_PSM_CT16 || psm == GS_PSM_CT16S);
            if (!m_vram || fbw == 0u || (!is16 && psm != GS_PSM_CT32 && psm != GS_PSM_CT24))
                return;

            const uint32_t width = std::min<uint32_t>(std::min<uint32_t>(fbw * 64u, maxX + 1u), kHostFrameWidth);
            const uint32_t height = std::min<uint32_t>(maxY + 1u, kHostFrameHeight);
            if (width == 0u || height == 0u)
                return;
            const uint32_t pageH = is16 ? 64u : 32u;
            const uint32_t tileW = is16 ? 16u : 8u;
            const uint32_t tileH = 8u;
            const uint32_t pageCols = (width + 63u) / 64u;
            const uint32_t pageRows = (height + pageH - 1u) / pageH;
            const uint32_t gridW = (width + tileW - 1u) / tileW;
            const uint32_t gridH = (height + tileH - 1u) / tileH;
            const uint32_t baseBlock = fbp * 32u;

            m_seedTileMask.assign(static_cast<size_t>(gridW) * gridH, 0u);
            bool any = false;
            for (uint32_t pr = 0; pr < pageRows; ++pr)
            {
                for (uint32_t pc = 0; pc < pageCols; ++pc)
                {
                    const uint32_t p = (fbp + pr * fbw + pc) % kVramPageCount;
                    if (m_pageUploadMax[p] <= thr)
                        continue;
                    const PageSpan one{p, 1u};
                    materializePagesUnlocked(one);
                    materializeClutsInSpanUnlocked(one);
                    const uint32_t yEnd = std::min<uint32_t>((pr + 1u) * pageH, height);
                    const uint32_t xEnd = std::min<uint32_t>((pc + 1u) * 64u, width);
                    for (uint32_t ty = pr * pageH; ty < yEnd; ty += tileH)
                    {
                        for (uint32_t tx = pc * 64u; tx < xEnd; tx += tileW)
                        {
                            if (m_blockUploadSeq[gsBlockOf(psm, baseBlock, fbw, tx, ty)] > thr)
                            {
                                m_seedTileMask[static_cast<size_t>(ty / tileH) * gridW + tx / tileW] = 1u;
                                any = true;
                            }
                        }
                    }
                }
            }
            if (!any)
                return;

            // Coalesce dirty tiles into rectangles: horizontal runs, merged downwards when aligned.
            struct SeedRect
            {
                uint32_t x, y, w, h;
                bool open;
            };
            std::vector<SeedRect> rects;
            for (uint32_t gy = 0; gy < gridH; ++gy)
            {
                const uint32_t rowY = gy * tileH;
                for (uint32_t gx = 0; gx < gridW;)
                {
                    if (!m_seedTileMask[static_cast<size_t>(gy) * gridW + gx])
                    {
                        ++gx;
                        continue;
                    }
                    uint32_t gx1 = gx;
                    while (gx1 < gridW && m_seedTileMask[static_cast<size_t>(gy) * gridW + gx1])
                        ++gx1;
                    const uint32_t rx = gx * tileW;
                    const uint32_t rw = (gx1 - gx) * tileW;
                    bool merged = false;
                    for (SeedRect &r : rects)
                    {
                        if (r.open && r.x == rx && r.w == rw && r.y + r.h == rowY)
                        {
                            r.h += tileH;
                            merged = true;
                            break;
                        }
                    }
                    if (!merged)
                        rects.push_back(SeedRect{rx, rowY, rw, tileH, true});
                    gx = gx1;
                }
                for (SeedRect &r : rects)
                    if (r.open && r.y + r.h != rowY + tileH)
                        r.open = false;
            }

            const auto readFn = m_readVram[psm & 0x3Fu];
            uint64_t seededPixels = 0u;
            for (const SeedRect &r : rects)
            {
                const uint32_t w = std::min<uint32_t>(r.w, width - r.x);
                const uint32_t h = std::min<uint32_t>(r.h, height - r.y);
                if (w == 0u || h == 0u)
                    continue;
                GlOp op{};
                op.kind = GlOp::Kind::BlitVramToFb;
                op.state.fbp = fbp;
                op.blitX = r.x;
                op.blitY = r.y;
                op.blitW = w;
                op.blitH = h;
                op.blitDataOffset = static_cast<uint32_t>(m_eeStaging.blitPixels.size());
                m_eeStaging.blitPixels.resize(m_eeStaging.blitPixels.size() + static_cast<size_t>(w) * h * 4u);
                uint8_t *dst = m_eeStaging.blitPixels.data() + op.blitDataOffset;
                for (uint32_t y = 0; y < h; ++y)
                {
                    for (uint32_t x = 0; x < w; ++x, dst += 4)
                    {
                        uint32_t px = readFn(m_vram, baseBlock, fbw, r.x + x, r.y + y);
                        if (is16)
                            px = Rgba5551ToRgba8888(static_cast<uint16_t>(px));
                        else if (psm == GS_PSM_CT24)
                            px = (px & 0x00FFFFFFu) | 0x80000000u;
                        dst[0] = static_cast<uint8_t>(px);
                        dst[1] = static_cast<uint8_t>(px >> 8u);
                        dst[2] = static_cast<uint8_t>(px >> 16u);
                        dst[3] = static_cast<uint8_t>(px >> 24u);
                    }
                }
                m_eeStaging.ops.push_back(op);
                seededPixels += static_cast<uint64_t>(w) * h;
            }
            m_lastDrawOpVersion = 0u;
            dumpLine("SYNC fb=0x%03X fbw=%u %s from VRAM: %zu rect(s), %llu px (blocks uploaded after seq %llu)",
                     fbp, fbw, dumpPsmName(psm), rects.size(),
                     static_cast<unsigned long long>(seededPixels), static_cast<unsigned long long>(thr));
        }

        void materializeClutsInSpanUnlocked(const PageSpan &span)
        {
            if (m_rawClutSlots.empty())
                return;
            for (auto cit = m_rawClutSlots.begin(); cit != m_rawClutSlots.end(); )
            {
                bool hit = false;
                for (uint32_t i = 0; i < span.count; ++i)
                {
                    if (((span.first + i) % kVramPageCount) == cit->second.page)
                    {
                        hit = true;
                        break;
                    }
                }
                if (hit)
                {
                    materializeClutSlotUnlocked(cit->second);
                    cit = m_rawClutSlots.erase(cit);
                }
                else
                {
                    ++cit;
                }
            }
        }

        void materializeAllClutsUnlocked()
        {
            for (const auto &kv : m_rawClutSlots)
                materializeClutSlotUnlocked(kv.second);
            m_rawClutSlots.clear();
        }

        struct RawUploadSlot
        {
            bool valid = false;
            bool materialized = true;
            uint32_t dbp = 0;
            uint32_t dbw = 1;
            uint8_t dpsm = 0;
            uint32_t rrw = 0;
            uint32_t rrh = 0;
            PageSpan span{};
            uint64_t rawHash = 0;
            std::vector<uint8_t> rawBytes;
            std::shared_ptr<const std::vector<uint8_t>> rawBytesShared;

            const uint8_t *rawData() const noexcept
            {
                return rawBytesShared ? rawBytesShared->data() : rawBytes.data();
            }
            size_t rawSize() const noexcept
            {
                return rawBytesShared ? rawBytesShared->size() : rawBytes.size();
            }
        };

        // Hands the EE-side commands to the render thread. The host thread forces this at every
        // presentation latch (GS::latchHostPresentationFrame, under GS::m_stateMutex), so the other
        // call sites only hand off when that is free: if the render thread already took the last
        // batch, the buffers are swapped; otherwise the commands stay in m_eeStaging (order kept)
        // instead of being copied vertex by vertex into m_eeBatch several times per frame.
        static void dropStaleDrawOps(GlCommandBatch &batch)
        {
            std::vector<GlOp> keep;
            keep.reserve(batch.ops.size());
            for (const GlOp &op : batch.ops)
            {
                if (op.vertexCount == 0u && op.kind != GlOp::Kind::Draw && op.kind != GlOp::Kind::NativeVu1Draw)
                    keep.push_back(op);
            }
            batch.ops.swap(keep);
            batch.verts.clear();
            batch.nativeVerts.clear();
            batch.nativeDraws.clear();
            batch.shrinkIfOversized();
            static std::atomic<bool> s_logged{false};
            if (!s_logged.exchange(true, std::memory_order_relaxed))
            {
                std::fprintf(stderr, "[cith-gl] dropped superseded draw batch (>%zu verts/%zu ops) to prevent OOM\n",
                             kMaxSharedBatchVerts, kMaxSharedBatchOps);
                std::fflush(stderr);
            }
        }

        void flushStagingToShared(bool force = false)
        {
            std::lock_guard<std::recursive_mutex> stagingLock(m_stagingMutex);
            m_lastDrawOpVersion = 0u;
            m_cachedSubmitVersion = 0u;
            m_cachedGlState.catMatSlot = 0u;
            if (m_eeStaging.empty())
                return;
            const bool mustCopy = force || m_eeStaging.totalVerts() >= kStagingForceVerts ||
                                  m_eeStaging.ops.size() >= kMaxSharedBatchOps;
            if (!mustCopy && !m_eeBatchTaken.load(std::memory_order_acquire))
                return;
            std::lock_guard<std::mutex> qlock(m_queueMutex);
            if (m_shuttingDown.load(std::memory_order_acquire))
            {
                m_eeStaging.clear();
                m_eeStaging.shrinkIfOversized();
                return;
            }
            if (!force && (m_eeBatch.totalVerts() >= kMaxSharedBatchVerts ||
                           m_eeBatch.ops.size() >= kMaxSharedBatchOps))
            {
                if (m_eeStaging.totalVerts() >= kMaxSharedBatchVerts * 2u ||
                    m_eeStaging.ops.size() >= kMaxSharedBatchOps * 2u)
                    dropStaleDrawOps(m_eeStaging);
                return;
            }
            if (mustCopy || m_eeBatch.empty())
            {
                if (force && !m_eeBatchTaken.load(std::memory_order_acquire) &&
                    (m_eeBatch.totalVerts() >= kMaxSharedBatchVerts ||
                     m_eeBatch.ops.size() >= kMaxSharedBatchOps))
                    dropStaleDrawOps(m_eeBatch);
                else if (m_eeBatch.totalVerts() >= kMaxSharedBatchVerts * 2u ||
                         m_eeBatch.ops.size() >= kMaxSharedBatchOps * 2u)
                    dropStaleDrawOps(m_eeBatch);
                hashBeforeStagingClear();
                m_eeBatch.appendFrom(m_eeStaging);
                m_eeBatchTaken.store(false, std::memory_order_relaxed);
            }
        }

        void resetUnlocked()
        {
            m_clut.fill(0u);
            m_clutCbp.fill(0u);
            ++m_clutGen;
            m_transfer = {};
            m_transfer.direction = 3u;
            m_transferState = {};
            m_transferState.direction = 3u;
            m_localToHostBuffer.clear();
            m_localToHostReadPos = 0u;
            m_uploadCarryBytes = 0u;
            m_l1Valid = false;
            m_hasLastTex0 = false;
            m_cachedSubmitVersion = 0u;
            m_lastDrawOpVersion = 0u;
            m_rawSlots.clear();
            m_rawClutSlots.clear();
            m_pageSlotDbp.fill(kNoSlot);
            m_pageHashDirty.fill(true);
            for (auto &g : m_pageGen) ++g;
        }

        void markPagesDirtyUnlocked(const PageSpan &span)
        {
            m_l1Valid = false;
            m_cachedSubmitVersion = 0u;
            m_lastDrawOpVersion = 0u;
            for (uint32_t i = 0; i < span.count; ++i)
            {
                const uint32_t p = (span.first + i) % kVramPageCount;
                ++m_pageGen[p];
                m_pageHashDirty[p] = true;
            }
        }

        void writeLinearToVramUnlocked(uint8_t dpsm, uint32_t dbp, uint32_t dbw,
                                       uint32_t dsax, uint32_t dsay, uint32_t rrw,
                                       const uint8_t *data, uint32_t sizeBytes)
        {
            const auto writeFn = m_writeVram[dpsm & 0x3Fu];
            uint32_t offset = 0u;
            uint32_t column = m_transferState.copiedPixels % rrw;
            uint32_t row = m_transferState.copiedPixels / rrw;

            auto advancePixel = [&](uint32_t count)
            {
                const uint32_t totalPixels = m_transferState.totalPixels;
                m_transferState.copiedPixels = std::min<uint32_t>(totalPixels, m_transferState.copiedPixels + count);
                if (m_transferState.copiedPixels >= totalPixels)
                {
                    m_transferState.direction = 3u;
                    m_transferState.totalPixels = 0u;
                    return;
                }
                column += count;
                while (column >= rrw)
                {
                    column -= rrw;
                    ++row;
                }
                m_transferState.x = dsax + column;
                m_transferState.y = dsay + row;
            };

            uint32_t bytesPerPixel = 0u;
            switch (dpsm)
            {
            case GS_PSM_CT32: case GS_PSM_Z32: bytesPerPixel = 4u; break;
            case GS_PSM_CT24: case GS_PSM_Z24: bytesPerPixel = 3u; break;
            case GS_PSM_CT16: case GS_PSM_CT16S: case GS_PSM_Z16: case GS_PSM_Z16S: bytesPerPixel = 2u; break;
            default: break;
            }

            if (bytesPerPixel != 0u)
            {
                auto writeDirectPixel = [&](const uint8_t *bytes)
                {
                    uint32_t value = 0u;
                    std::memcpy(&value, bytes, bytesPerPixel);
                    writeFn(m_vram, dbp, dbw, m_transferState.x, m_transferState.y, value);
                    advancePixel(1u);
                };

                if (m_uploadCarryBytes != 0u)
                {
                    const uint32_t take = std::min<uint32_t>(bytesPerPixel - m_uploadCarryBytes, sizeBytes);
                    std::memcpy(m_uploadCarry.data() + m_uploadCarryBytes, data, take);
                    m_uploadCarryBytes += take;
                    offset = take;
                    if (m_uploadCarryBytes < bytesPerPixel)
                        return;
                    m_uploadCarryBytes = 0u;
                    writeDirectPixel(m_uploadCarry.data());
                }

                while (m_transferState.direction == 0u && sizeBytes - offset >= bytesPerPixel)
                {
                    writeDirectPixel(data + offset);
                    offset += bytesPerPixel;
                }

                if (m_transferState.direction == 0u && offset < sizeBytes)
                {
                    m_uploadCarryBytes = sizeBytes - offset;
                    std::memcpy(m_uploadCarry.data(), data + offset, m_uploadCarryBytes);
                }
                return;
            }

            while (offset < sizeBytes && m_transferState.direction == 0u)
            {
                switch (dpsm)
                {
                case GS_PSM_T8:
                case GS_PSM_T8H:
                    writeFn(m_vram, dbp, dbw, m_transferState.x, m_transferState.y, data[offset++]);
                    advancePixel(1u);
                    break;
                case GS_PSM_T4:
                case GS_PSM_T4HL:
                case GS_PSM_T4HH:
                {
                    const uint8_t packed = data[offset++];
                    const uint32_t firstPixel = m_transferState.copiedPixels;
                    writeFn(m_vram, dbp, dbw, dsax + column, dsay + row, packed & 0x0Fu);
                    if (firstPixel + 1u < m_transferState.totalPixels)
                    {
                        const bool wraps = column + 1u >= rrw;
                        writeFn(m_vram, dbp, dbw,
                                dsax + (wraps ? column + 1u - rrw : column + 1u),
                                dsay + (wraps ? row + 1u : row),
                                (packed >> 4u) & 0x0Fu);
                    }
                    advancePixel(std::min<uint32_t>(2u, m_transferState.totalPixels - firstPixel));
                    break;
                }
                default:
                    return;
                }
            }
        }

        void materializeSlotUnlocked(RawUploadSlot &slot)
        {
            if (!slot.valid || slot.materialized || !m_vram)
                return;
            const auto writeFn = m_writeVram[slot.dpsm & 0x3Fu];
            const uint8_t *src = slot.rawData();
            const uint32_t rrw = slot.rrw;
            const uint32_t rrh = slot.rrh;
            const uint32_t total = rrw * rrh;
            switch (slot.dpsm)
            {
            case GS_PSM_CT32:
            case GS_PSM_Z32:
                for (uint32_t y = 0; y < rrh; ++y)
                    for (uint32_t x = 0; x < rrw; ++x)
                    {
                        uint32_t v;
                        std::memcpy(&v, src + (y * rrw + x) * 4u, 4);
                        writeFn(m_vram, slot.dbp, slot.dbw, x, y, v);
                    }
                break;
            case GS_PSM_CT24:
            case GS_PSM_Z24:
                for (uint32_t y = 0; y < rrh; ++y)
                    for (uint32_t x = 0; x < rrw; ++x)
                    {
                        uint32_t v = 0u;
                        std::memcpy(&v, src + (y * rrw + x) * 3u, 3);
                        writeFn(m_vram, slot.dbp, slot.dbw, x, y, v);
                    }
                break;
            case GS_PSM_CT16:
            case GS_PSM_CT16S:
            case GS_PSM_Z16:
            case GS_PSM_Z16S:
                for (uint32_t y = 0; y < rrh; ++y)
                    for (uint32_t x = 0; x < rrw; ++x)
                    {
                        uint16_t v;
                        std::memcpy(&v, src + (y * rrw + x) * 2u, 2);
                        writeFn(m_vram, slot.dbp, slot.dbw, x, y, v);
                    }
                break;
            case GS_PSM_T8:
            case GS_PSM_T8H:
                for (uint32_t y = 0; y < rrh; ++y)
                    for (uint32_t x = 0; x < rrw; ++x)
                        writeFn(m_vram, slot.dbp, slot.dbw, x, y, src[y * rrw + x]);
                break;
            case GS_PSM_T4:
            case GS_PSM_T4HL:
            case GS_PSM_T4HH:
                for (uint32_t i = 0; i < total; i += 2u)
                {
                    const uint8_t b = src[i >> 1u];
                    writeFn(m_vram, slot.dbp, slot.dbw, i % rrw, i / rrw, b & 0x0Fu);
                    if (i + 1u < total)
                        writeFn(m_vram, slot.dbp, slot.dbw, (i + 1u) % rrw, (i + 1u) / rrw, (b >> 4u) & 0x0Fu);
                }
                break;
            default:
                break;
            }
            slot.materialized = true;
            for (uint32_t i = 0; i < slot.span.count; ++i)
            {
                const uint32_t p = (slot.span.first + i) % kVramPageCount;
                if (m_pageSlotDbp[p] == slot.dbp)
                    m_pageSlotDbp[p] = kNoSlot;
                m_pageHashDirty[p] = true;
            }
        }

        void materializePagesUnlocked(const PageSpan &span)
        {
            for (uint32_t i = 0; i < span.count; ++i)
            {
                const uint32_t p = (span.first + i) % kVramPageCount;
                const uint32_t slotDbp = m_pageSlotDbp[p];
                if (slotDbp != kNoSlot)
                {
                    auto it = m_rawSlots.find(slotDbp);
                    if (it != m_rawSlots.end() && !it->second.materialized)
                        materializeSlotUnlocked(it->second);
                    else
                        m_pageSlotDbp[p] = kNoSlot;
                }
            }
        }

        void materializeAllSlotsUnlocked()
        {
            for (auto &kv : m_rawSlots)
            {
                if (!kv.second.materialized)
                    materializeSlotUnlocked(kv.second);
            }
            materializeAllClutsUnlocked();
        }

        uint32_t lookupClutEntryUnlocked(const GSDrawState &state, uint8_t index) const
        {
            const auto &tex = state.context.tex0;
            const bool sixteenBit = (tex.cpsm == GS_PSM_CT16 || tex.cpsm == GS_PSM_CT16S);
            const uint32_t csaMask = sixteenBit ? 0x1Fu : 0x0Fu;
            const uint32_t clutBase = (static_cast<uint32_t>(tex.csa) & csaMask) << 4u;
            const uint32_t sourceIndex = isFourBitIndexedPsm(tex.psm)
                                             ? (static_cast<uint32_t>(index) & 0x0Fu)
                                             : static_cast<uint32_t>(index);
            uint32_t clutIndex = (clutBase + sourceIndex) & (sixteenBit ? 0x1FFu : 0x0FFu);
            if (!sixteenBit && tex.csm == 0u && isEightBitIndexedPsm(tex.psm))
            {
                const uint32_t block = std::min((sourceIndex & 0xF0u) + clutBase, 240u);
                clutIndex = block + (sourceIndex & 0x0Fu);
            }
            switch (tex.cpsm)
            {
            case GS_PSM_CT32:
            {
                const uint32_t raw = static_cast<uint32_t>(m_clut[clutIndex]) | (static_cast<uint32_t>(m_clut[clutIndex + 256u]) << 16u);
                return applyTexa(state.texa, tex.cpsm, raw);
            }
            case GS_PSM_CT24:
            {
                const uint32_t raw = static_cast<uint32_t>(m_clut[clutIndex]) | (static_cast<uint32_t>(m_clut[clutIndex + 256u]) << 16u);
                return applyTexa(state.texa, tex.cpsm, raw & 0x00FFFFFFu);
            }
            case GS_PSM_CT16:
            case GS_PSM_CT16S:
                return applyTexa(state.texa, tex.cpsm, Rgba5551ToRgba8888(m_clut[clutIndex]));
            default:
                return 0xFFFF00FFu;
            }
        }

        uint32_t resolveTextureUnlocked(const GSDrawState &state,
                                        uint32_t activeFbp,
                                        uint64_t texMeta,
                                        uint64_t clutMeta,
                                        std::vector<GlTexUpload> &outUploads,
                                        std::vector<uint32_t> &outDeletes)
        {
            const auto &tex = state.context.tex0;
            const uint16_t tw = std::max<uint16_t>(state.textureWidth, 1u);
            const uint16_t th = std::max<uint16_t>(state.textureHeight, 1u);
            const uint32_t tbw = std::max<uint32_t>(tex.tbw, 1u);

            if ((tex.tbp0 & 31u) == 0u &&
                (tex.psm == GS_PSM_CT32 || tex.psm == GS_PSM_CT24 || tex.psm == GS_PSM_CT16 || tex.psm == GS_PSM_CT16S))
            {
                const uint32_t srcFbp = (tex.tbp0 >> 5u) & 0x1FFu;
                if (m_fbGpuWriteSeq[srcFbp] > m_fbVramUploadSeq[srcFbp])
                {
                    // The GPU copy is newer than VRAM, which this backend never reads back: sampling VRAM here
                    // would show a stale image (black tiles in the Boiler heat haze).
                    return kFboTexFlag | (srcFbp == activeFbp ? kFboSelfFlag : 0u) | srcFbp;
                }
            }

            const bool indexed4 = isFourBitIndexedPsm(tex.psm);
            const bool indexed8 = isEightBitIndexedPsm(tex.psm);
            const bool indexed = indexed4 || indexed8;

            uint64_t clutContentHash = 0x9E3779B97F4A7C15ull;
            if (indexed)
            {
                if (m_expandedClutGen != m_clutGen || m_expandedClutMeta != clutMeta || m_expandedClutPsm != tex.psm)
                {
                    const uint32_t count = indexed4 ? 16u : 256u;
                    for (uint32_t i = 0; i < count; ++i)
                        m_expandedClut[i] = lookupClutEntryUnlocked(state, static_cast<uint8_t>(i));
                    m_expandedClutHash = hashBytes64(reinterpret_cast<const uint8_t *>(m_expandedClut.data()), count * 4u);
                    m_expandedClutGen = m_clutGen;
                    m_expandedClutMeta = clutMeta;
                    m_expandedClutPsm = tex.psm;
                }
                clutContentHash = m_expandedClutHash;
            }

            const PageSpan span = pageSpan(tex.tbp0, tbw, tex.psm, 0u, 0u, tw - 1u, th - 1u);
            const uint32_t pageCount = std::min<uint32_t>(span.count, 128u);

            // Check if ALL touched pages belong cleanly to a single unmaterialized RawUploadSlot at tex.tbp0
            // whose uploaded byte payload covers at least the full sampled texture (including CT32-swizzled
            // uploads of T8/T4 textures where dpsm != tex.psm, so cache hits never force materialization!).
            RawUploadSlot *matchedSlot = nullptr;
            const uint32_t sampledBytes = transferByteSize(tex.psm, static_cast<uint32_t>(tw) * static_cast<uint32_t>(th));
            auto slotIt = (m_rawClutSlots.find(tex.tbp0) == m_rawClutSlots.end()) ? m_rawSlots.find(tex.tbp0) : m_rawSlots.end();
            if (slotIt != m_rawSlots.end() &&
                slotIt->second.valid &&
                !slotIt->second.materialized &&
                sampledBytes != 0u &&
                slotIt->second.rawSize() >= sampledBytes &&
                (slotIt->second.dpsm != tex.psm || (slotIt->second.rrw >= tw && slotIt->second.rrh >= th)))
            {
                bool allCovered = true;
                for (uint32_t i = 0; i < pageCount; ++i)
                {
                    const uint32_t p = (span.first + i) % kVramPageCount;
                    if (m_pageSlotDbp[p] != tex.tbp0)
                    {
                        allCovered = false;
                        break;
                    }
                }
                if (allCovered)
                    matchedSlot = &slotIt->second;
            }

            uint64_t contentHash = 0xCBF29CE484222325ull;
            contentHash = fnv1a64Update(contentHash, static_cast<uint64_t>(tex.tbp0 & 31u));
            contentHash = fnv1a64Update(contentHash, static_cast<uint64_t>(tbw) | (static_cast<uint64_t>(tex.psm) << 16u));
            contentHash = fnv1a64Update(contentHash, static_cast<uint64_t>(tw) | (static_cast<uint64_t>(th) << 16u));
            contentHash = fnv1a64Update(contentHash, static_cast<uint64_t>(state.texa.ta0) |
                                                         (static_cast<uint64_t>(state.texa.ta1) << 8u) |
                                                         (static_cast<uint64_t>(state.texa.aem ? 1u : 0u) << 16u));
            contentHash = fnv1a64Update(contentHash, clutContentHash);

            if (matchedSlot)
            {
                contentHash = fnv1a64Update(contentHash, 0x51A7F00Dull);
                contentHash = fnv1a64Update(contentHash, static_cast<uint64_t>(matchedSlot->dbw) |
                                                             (static_cast<uint64_t>(matchedSlot->dpsm) << 16u) |
                                                             (static_cast<uint64_t>(matchedSlot->rrw) << 24u) |
                                                             (static_cast<uint64_t>(matchedSlot->rrh) << 40u));
                contentHash = fnv1a64Update(contentHash, matchedSlot->rawHash);
            }
            else
            {
                materializePagesUnlocked(span);
                materializeClutsInSpanUnlocked(span);
                for (uint32_t i = 0; i < pageCount; ++i)
                {
                    const uint32_t p = (span.first + i) % kVramPageCount;
                    if (m_pageHashDirty[p])
                    {
                        m_pageHash[p] = hashBytes64(m_vram + p * GSMem::GS_PAGE_SIZE, GSMem::GS_PAGE_SIZE);
                        m_pageHashDirty[p] = false;
                    }
                    contentHash = fnv1a64Update(contentHash, m_pageHash[p]);
                }
            }

            const uint64_t useTick = ++m_texUseTick;
            auto it = m_texCache.find(contentHash);
            if (it != m_texCache.end() && it->second.width == tw && it->second.height == th)
            {
                it->second.lastUse = useTick;
                m_l1Valid = true;
                m_l1TexMeta = texMeta;
                m_l1ClutMeta = clutMeta;
                m_l1ClutGen = m_clutGen;
                m_l1Handle = it->second.handle;
                return it->second.handle;
            }

            if (m_texCache.size() >= kMaxCachedTextures)
            {
                std::vector<std::pair<uint64_t, uint64_t>> ages;
                ages.reserve(m_texCache.size());
                for (const auto &kv : m_texCache)
                    ages.emplace_back(kv.second.lastUse, kv.first);
                const size_t evictCount = kMaxCachedTextures / 4u;
                std::nth_element(ages.begin(), ages.begin() + evictCount, ages.end());
                for (size_t i = 0; i < evictCount; ++i)
                {
                    auto eit = m_texCache.find(ages[i].second);
                    if (eit != m_texCache.end())
                    {
                        if (eit->second.handle == m_font1TexHandle.load(std::memory_order_relaxed) ||
                            eit->second.handle == m_bubbleTexHandle.load(std::memory_order_relaxed))
                            continue;
                        outDeletes.push_back(eit->second.handle);
                        m_texCache.erase(eit);
                    }
                }
            }

            const uint32_t handle = m_nextTexHandle++;
            GlTexUpload upload{};
            upload.handle = handle;
            upload.width = tw;
            upload.height = th;
            upload.rgba.resize(static_cast<size_t>(tw) * th * 4u);
            uint32_t *dst32 = reinterpret_cast<uint32_t *>(upload.rgba.data());

            // Fast linear decode directly from RawUploadSlot when format & dimensions match!
            bool decodedLinear = false;
            if (matchedSlot && matchedSlot->dpsm == tex.psm && matchedSlot->rrw >= tw && matchedSlot->rrh >= th)
            {
                const uint8_t *src = matchedSlot->rawData();
                const uint32_t stridePx = matchedSlot->rrw;
                if (tex.psm == GS_PSM_T8)
                {
                    const uint32_t *clut = m_expandedClut.data();
                    for (uint32_t y = 0; y < th; ++y)
                    {
                        const uint8_t *row = src + y * stridePx;
                        uint32_t *dstRow = dst32 + y * tw;
                        for (uint32_t x = 0; x < tw; ++x)
                            dstRow[x] = clut[row[x]];
                    }
                    decodedLinear = true;
                }
                else if (tex.psm == GS_PSM_T4 && (stridePx & 1u) == 0u)
                {
                    const uint32_t *clut = m_expandedClut.data();
                    for (uint32_t y = 0; y < th; ++y)
                    {
                        const uint8_t *row = src + (y * stridePx) / 2u;
                        uint32_t *dstRow = dst32 + y * tw;
                        for (uint32_t x = 0; x < tw; ++x)
                        {
                            const uint8_t b = row[x >> 1u];
                            const uint8_t idx = (x & 1u) ? (b >> 4u) : (b & 0x0Fu);
                            dstRow[x] = clut[idx];
                        }
                    }
                    decodedLinear = true;
                }
                else if (tex.psm == GS_PSM_CT32)
                {
                    for (uint32_t y = 0; y < th; ++y)
                        std::memcpy(dst32 + y * tw, src + y * stridePx * 4u, tw * 4u);
                    decodedLinear = true;
                }
                else if (tex.psm == GS_PSM_CT24)
                {
                    for (uint32_t y = 0; y < th; ++y)
                        for (uint32_t x = 0; x < tw; ++x)
                        {
                            uint32_t v = 0u;
                            std::memcpy(&v, src + (y * stridePx + x) * 3u, 3);
                            dst32[y * tw + x] = applyTexa(state.texa, tex.psm, v);
                        }
                    decodedLinear = true;
                }
                else if (tex.psm == GS_PSM_CT16 || tex.psm == GS_PSM_CT16S)
                {
                    for (uint32_t y = 0; y < th; ++y)
                        for (uint32_t x = 0; x < tw; ++x)
                        {
                            uint16_t v;
                            std::memcpy(&v, src + (y * stridePx + x) * 2u, 2);
                            dst32[y * tw + x] = applyTexa(state.texa, tex.psm, Rgba5551ToRgba8888(v));
                        }
                    decodedLinear = true;
                }
            }

            if (!decodedLinear)
            {
                if (matchedSlot)
                    materializeSlotUnlocked(*matchedSlot);
                const auto readFn = m_readVram[tex.psm & 0x3Fu];
                if (indexed)
                {
                    const uint32_t *clut = m_expandedClut.data();
                    for (uint32_t y = 0; y < th; ++y)
                        for (uint32_t x = 0; x < tw; ++x)
                            dst32[y * tw + x] = clut[static_cast<uint8_t>(readFn(m_vram, tex.tbp0, tbw, x, y))];
                }
                else if (tex.psm == GS_PSM_CT32 || tex.psm == GS_PSM_Z32)
                {
                    for (uint32_t y = 0; y < th; ++y)
                        for (uint32_t x = 0; x < tw; ++x)
                            dst32[y * tw + x] = readFn(m_vram, tex.tbp0, tbw, x, y);
                }
                else if (tex.psm == GS_PSM_CT24 || tex.psm == GS_PSM_Z24)
                {
                    for (uint32_t y = 0; y < th; ++y)
                        for (uint32_t x = 0; x < tw; ++x)
                            dst32[y * tw + x] = applyTexa(state.texa, tex.psm, readFn(m_vram, tex.tbp0, tbw, x, y));
                }
                else if (tex.psm == GS_PSM_CT16 || tex.psm == GS_PSM_CT16S || tex.psm == GS_PSM_Z16 || tex.psm == GS_PSM_Z16S)
                {
                    for (uint32_t y = 0; y < th; ++y)
                        for (uint32_t x = 0; x < tw; ++x)
                            dst32[y * tw + x] = applyTexa(state.texa, tex.psm, Rgba5551ToRgba8888(static_cast<uint16_t>(readFn(m_vram, tex.tbp0, tbw, x, y))));
                }
                else
                {
                    std::fill(dst32, dst32 + static_cast<size_t>(tw) * th, 0xFFFF00FFu);
                }
            }

            outUploads.push_back(std::move(upload));
            m_texCache[contentHash] = CachedTex{handle, useTick, tw, th};
            m_l1Valid = true;
            m_l1TexMeta = texMeta;
            m_l1ClutMeta = clutMeta;
            m_l1ClutGen = m_clutGen;
            m_l1Handle = handle;
            return handle;
        }

        void performLocalToLocalUnlocked()
        {
            if (!m_vram)
                return;
            const uint32_t rrw = m_transfer.trxreg.rrw;
            const uint32_t rrh = m_transfer.trxreg.rrh;
            const uint32_t total = rrw * rrh;
            if (total == 0u)
            {
                m_transferState.direction = 3u;
                return;
            }
            const uint32_t sbw = std::max<uint32_t>(m_transfer.bitbltbuf.sbw, 1u);
            const uint32_t dbw = std::max<uint32_t>(m_transfer.bitbltbuf.dbw, 1u);
            materializePagesUnlocked(pageSpan(m_transfer.bitbltbuf.sbp, sbw, m_transfer.bitbltbuf.spsm,
                                              m_transfer.trxpos.ssax, m_transfer.trxpos.ssay,
                                              m_transfer.trxpos.ssax + rrw - 1u, m_transfer.trxpos.ssay + rrh - 1u));
            const PageSpan dstSpan = pageSpan(m_transfer.bitbltbuf.dbp, dbw, m_transfer.bitbltbuf.dpsm,
                                              m_transfer.trxpos.dsax, m_transfer.trxpos.dsay,
                                              m_transfer.trxpos.dsax + rrw - 1u, m_transfer.trxpos.dsay + rrh - 1u);
            materializePagesUnlocked(dstSpan);

            const auto readFn = m_readVram[m_transfer.bitbltbuf.spsm & 0x3Fu];
            const auto writeFn = m_writeVram[m_transfer.bitbltbuf.dpsm & 0x3Fu];
            for (uint32_t pixel = 0; pixel < total; ++pixel)
            {
                uint32_t x = pixel % rrw;
                uint32_t y = pixel / rrw;
                if ((m_transfer.trxpos.dir & 0x2u) != 0u) x = rrw - x - 1u;
                if ((m_transfer.trxpos.dir & 0x1u) != 0u) y = rrh - y - 1u;
                const uint32_t v = readFn(m_vram, m_transfer.bitbltbuf.sbp, sbw, x + m_transfer.trxpos.ssax, y + m_transfer.trxpos.ssay);
                writeFn(m_vram, m_transfer.bitbltbuf.dbp, dbw, x + m_transfer.trxpos.dsax, y + m_transfer.trxpos.dsay, v);
            }
            markPagesDirtyUnlocked(dstSpan);
            markVramUploadUnlocked(m_transfer.bitbltbuf.dbp, dbw, m_transfer.bitbltbuf.dpsm,
                                   m_transfer.trxpos.dsax, m_transfer.trxpos.dsay, rrw, rrh);
            m_transferState.copiedPixels = total;
            m_transferState.direction = 3u;
        }

        void performLocalToHostUnlocked()
        {
            m_localToHostBuffer.clear();
            m_localToHostReadPos = 0u;
            if (!m_vram)
                return;
            const uint32_t rrw = m_transfer.trxreg.rrw;
            const uint32_t rrh = m_transfer.trxreg.rrh;
            const uint32_t sbw = std::max<uint32_t>(m_transfer.bitbltbuf.sbw, 1u);
            const uint8_t spsm = m_transfer.bitbltbuf.spsm;
            materializePagesUnlocked(pageSpan(m_transfer.bitbltbuf.sbp, sbw, spsm,
                                              m_transfer.trxpos.ssax, m_transfer.trxpos.ssay,
                                              m_transfer.trxpos.ssax + rrw - 1u, m_transfer.trxpos.ssay + rrh - 1u));
            const uint32_t bpp = static_cast<uint32_t>(GSMem::BitsPerPixel(static_cast<GSMem::PixelStorageMode>(spsm)));
            const uint32_t total = rrw * rrh;
            const auto readFn = m_readVram[spsm & 0x3Fu];
            m_localToHostBuffer.reserve((static_cast<size_t>(total) * bpp + 7u) / 8u);
            for (uint32_t pixel = 0u; pixel < total; ++pixel)
            {
                const uint32_t x = pixel % rrw;
                const uint32_t y = pixel / rrw;
                const uint32_t value = readFn(m_vram, m_transfer.bitbltbuf.sbp, sbw, x + m_transfer.trxpos.ssax, y + m_transfer.trxpos.ssay);
                switch (bpp)
                {
                case 32:
                    m_localToHostBuffer.push_back(static_cast<uint8_t>(value));
                    m_localToHostBuffer.push_back(static_cast<uint8_t>(value >> 8u));
                    m_localToHostBuffer.push_back(static_cast<uint8_t>(value >> 16u));
                    m_localToHostBuffer.push_back(static_cast<uint8_t>(value >> 24u));
                    break;
                case 24:
                    m_localToHostBuffer.push_back(static_cast<uint8_t>(value));
                    m_localToHostBuffer.push_back(static_cast<uint8_t>(value >> 8u));
                    m_localToHostBuffer.push_back(static_cast<uint8_t>(value >> 16u));
                    break;
                case 16:
                    m_localToHostBuffer.push_back(static_cast<uint8_t>(value));
                    m_localToHostBuffer.push_back(static_cast<uint8_t>(value >> 8u));
                    break;
                case 8:
                    m_localToHostBuffer.push_back(static_cast<uint8_t>(value));
                    break;
                case 4:
                    if ((pixel & 1u) != 0u) break;
                    {
                        uint32_t next = 0u;
                        if (pixel + 1u < total)
                            next = readFn(m_vram, m_transfer.bitbltbuf.sbp, sbw, ((pixel + 1u) % rrw) + m_transfer.trxpos.ssax, ((pixel + 1u) / rrw) + m_transfer.trxpos.ssay);
                        m_localToHostBuffer.push_back(static_cast<uint8_t>((value & 0x0Fu) | ((next & 0x0Fu) << 4u)));
                    }
                    break;
                default:
                    break;
                }
            }
            m_transferState.copiedPixels = total;
            m_transferState.localToHostPendingBytes = m_localToHostBuffer.size();
        }

        static float mapTwoDX(float x, CithPs2TwoDPlacement mode)
        {
            switch (mode)
            {
            case CithPs2TwoDPlacement::Left:
                return x * 0.75f;
            case CithPs2TwoDPlacement::Right:
                return 160.0f + x * 0.75f;
            case CithPs2TwoDPlacement::Raw:
                return x;
            case CithPs2TwoDPlacement::Centre:
            case CithPs2TwoDPlacement::Auto:
            default:
                return 320.0f + (x - 320.0f) * 0.75f;
            }
        }

    public:
        void setTwoDPlacement(CithPs2TwoDPlacement mode)
        {
            m_twoDPlacement = mode;
        }

        CithPs2TwoDPlacement getTwoDPlacement() const
        {
            return m_twoDPlacement;
        }

        static void computeTexMeta(const GSDrawState &state, uint64_t &texMeta, uint64_t &clutMeta)
        {
            const auto &tex = state.context.tex0;
            const uint32_t tbw = std::max<uint32_t>(tex.tbw, 1u);
            const uint16_t texW = std::max<uint16_t>(state.textureWidth, 1u);
            const uint16_t texH = std::max<uint16_t>(state.textureHeight, 1u);
            const bool indexed = isFourBitIndexedPsm(tex.psm) || isEightBitIndexedPsm(tex.psm);
            texMeta =
                (static_cast<uint64_t>(tex.tbp0) << 0u) ^
                (static_cast<uint64_t>(tbw) << 16u) ^
                (static_cast<uint64_t>(tex.psm) << 24u) ^
                (static_cast<uint64_t>(texW) << 32u) ^
                (static_cast<uint64_t>(texH) << 44u) ^
                (static_cast<uint64_t>(state.texa.ta0) << 56u);
            clutMeta = indexed
                           ? ((static_cast<uint64_t>(tex.cpsm) << 0u) |
                              (static_cast<uint64_t>(tex.csm) << 8u) |
                              (static_cast<uint64_t>(tex.csa) << 16u) |
                              (static_cast<uint64_t>(state.texa.ta1) << 24u) |
                              (static_cast<uint64_t>(state.texa.aem ? 1u : 0u) << 32u))
                           : ((static_cast<uint64_t>(state.texa.ta1) << 24u) |
                              (static_cast<uint64_t>(state.texa.aem ? 1u : 0u) << 32u));
        }

        void setCaptureFont1Texture(bool enable)
        {
            m_captureFont1Tex = enable;
        }

        uint32_t getFont1TextureHandle() const
        {
            return m_font1TexHandle.load(std::memory_order_relaxed);
        }

        void setCaptureBubbleTexture(bool enable)
        {
            m_captureBubbleTex = enable;
        }

        uint32_t getBubbleTextureHandle() const
        {
            return m_bubbleTexHandle.load(std::memory_order_relaxed);
        }

        uint32_t captureActiveTex0AsBubble()
        {
            const uint32_t existing = m_bubbleTexHandle.load(std::memory_order_relaxed);
            if (existing != 0u)
                return existing;
            std::lock_guard<std::recursive_mutex> stagingLock(m_stagingMutex);
            std::lock_guard<std::mutex> lock(m_vramMutex);
            if (!m_vram || !m_hasLastTex0)
                return 0u;
            GSDrawState st{};
            st.context.tex0 = m_lastTex0;
            st.textureWidth = static_cast<uint16_t>(1u << std::min<uint32_t>(m_lastTex0.tw, 10u));
            st.textureHeight = static_cast<uint16_t>(1u << std::min<uint32_t>(m_lastTex0.th, 10u));
            st.texa = GSTexaReg{0u, false, 0x80u};
            uint64_t texMeta = 0u, clutMeta = 0u;
            computeTexMeta(st, texMeta, clutMeta);
            const uint32_t handle = resolveTextureUnlocked(
                st, 0xFFFFFFFFu, texMeta, clutMeta, m_eeStaging.texUploads, m_eeStaging.texDeletes);
            if (handle != 0u && (handle & kFboTexFlag) == 0u)
            {
                m_bubbleTexHandle.store(handle, std::memory_order_relaxed);
                return handle;
            }
            return 0u;
        }

        void setCatMaterial(const CithPs2CatMaterial *mat)
        {
            m_catTbpMaskCount = 0u;
            if (mat && (mat->palette != 0u || mat->opacity < 0.999f))
            {
                m_activeCatMat = *mat;
                m_activeCatMatActive = true;
            }
            else
            {
                m_activeCatMat = {};
                m_activeCatMatActive = false;
            }
            m_cachedSubmitVersion = 0u;
            m_lastDrawOpVersion = 0u;
        }

        void setCatSectionMaskForTbp(uint32_t tbp0, uint32_t mask)
        {
            for (uint32_t i = 0u; i < m_catTbpMaskCount; ++i)
            {
                if (m_catTbpMasks[i].first == tbp0)
                {
                    m_catTbpMasks[i].second = mask;
                    m_cachedSubmitVersion = 0u;
                    m_lastDrawOpVersion = 0u;
                    return;
                }
            }
            if (m_catTbpMaskCount < m_catTbpMasks.size())
            {
                m_catTbpMasks[m_catTbpMaskCount++] = {tbp0, mask};
            }
            else
            {
                m_catTbpMasks[m_catTbpMasks.size() - 1u] = {tbp0, mask};
            }
            m_cachedSubmitVersion = 0u;
            m_lastDrawOpVersion = 0u;
        }

        void submitNativeVu1(const uint8_t *data, uint32_t size)
        {
            if (!m_vram || !data || size < sizeof(CithPs2NativeVu1Header))
                return;
            CithPs2NativeVu1Header hdr{};
            std::memcpy(&hdr, data, sizeof(hdr));
            if (hdr.vertCount == 0u ||
                size < sizeof(CithPs2NativeVu1Header) + static_cast<size_t>(hdr.vertCount) * sizeof(CithPs2NativeVu1Vert))
                return;

            GSDrawState gsState{};
            if (!ps2_gs_apply_native_prim_and_get_state(hdr.hasPre != 0u, hdr.primReg, gsState))
                return;

            std::lock_guard<std::recursive_mutex> stagingLock(m_stagingMutex);
            const GSPrimType primType = gsState.prim.type;
            GLenum primMode = 0u;
            if (primType == GS_PRIM_TRISTRIP)
                primMode = GL_TRIANGLE_STRIP;
            else if (primType == GS_PRIM_TRIANGLE)
                primMode = GL_TRIANGLES;
            else
                return;

            ps2_bench::Scope benchZone(ps2_bench::Backend);
            hashCheckFlip();

            const GlDrawState &glState = prepareDrawState(gsState);
            const CithPs2NativeVu1Vert *inVerts =
                reinterpret_cast<const CithPs2NativeVu1Vert *>(data + sizeof(CithPs2NativeVu1Header));

            if (hdr.hasPre != 0u)
                m_nativeStripTailCount = 0;

            const uint32_t firstV = static_cast<uint32_t>(m_eeStaging.nativeVerts.size());
            uint32_t emitCount = hdr.vertCount;
            const bool prependTail = (hdr.hasPre == 0u && primType == GS_PRIM_TRISTRIP && m_nativeStripTailCount == 2);
            if (prependTail)
                emitCount += 2u;

            m_eeStaging.nativeVerts.resize(static_cast<size_t>(firstV) + emitCount);
            CithPs2NativeVu1Vert *dst = m_eeStaging.nativeVerts.data() + firstV;
            if (prependTail)
            {
                dst[0] = m_nativeStripTail[0];
                dst[1] = m_nativeStripTail[1];
                dst += 2;
            }
            std::memcpy(dst, inVerts, static_cast<size_t>(hdr.vertCount) * sizeof(CithPs2NativeVu1Vert));

            if (primType == GS_PRIM_TRISTRIP)
            {
                if (hdr.vertCount >= 2u)
                {
                    m_nativeStripTail[0] = inVerts[hdr.vertCount - 2u];
                    m_nativeStripTail[1] = inVerts[hdr.vertCount - 1u];
                    m_nativeStripTailCount = 2;
                }
                else if (hdr.vertCount == 1u)
                {
                    if (m_nativeStripTailCount >= 1)
                        m_nativeStripTail[0] = m_nativeStripTail[m_nativeStripTailCount - 1];
                    m_nativeStripTail[1] = inVerts[0];
                    m_nativeStripTailCount = std::min(m_nativeStripTailCount + 1, 2);
                }
            }
            else
            {
                m_nativeStripTailCount = 0;
            }

            GlNativeVu1DrawParams params{};
            std::memcpy(params.mat, hdr.mat, sizeof(params.mat));
            params.ofx = m_cachedOfx;
            params.ofy = m_cachedOfy;
            // XYZF2 (r2=0x04) shifts VU1's FTOI4 Z right by 4 in GS unpack; XYZ2 (r2=0x05) keeps it *16.
            params.invZMax = static_cast<float>((hdr.flags & 2u) != 0u ? m_cachedInvZMax : (m_cachedInvZMax * 16.0));
            params.primMode = static_cast<uint32_t>(primMode);

            const uint32_t slot = static_cast<uint32_t>(m_eeStaging.nativeDraws.size());
            m_eeStaging.nativeDraws.push_back(params);

            GlOp op{};
            op.kind = GlOp::Kind::NativeVu1Draw;
            op.state = glState;
            op.firstVertex = firstV;
            op.vertexCount = emitCount;
            op.nativeDrawSlot = slot;
            m_eeStaging.ops.push_back(op);
            m_lastDrawOpVersion = 0u;
            m_fbGpuWriteSeq[glState.fbp] = ++m_fbSeqCounter;

            if (m_eeStaging.nativeVerts.size() >= kStagingHandOffVerts)
                flushStagingToShared();
        }

        void applyVirtualTexBatch(CithPs2VirtualTexBatch &&batch)
        {
            ps2_bench::Scope benchZone(ps2_bench::Backend);
            hashCheckFlip();

            std::lock_guard<std::mutex> lock(m_vramMutex);
            if (!m_vram)
                return;

            auto applyFastClut = [&](uint32_t dbp, uint32_t rrw, uint32_t rrh, const uint32_t *pixels)
            {
                const uint32_t total = rrw * rrh;
                if (total == 0u || total > 256u)
                    return;
                RawClutSlot &cs = m_rawClutSlots[dbp];
                cs.valid = true;
                cs.dbp = dbp;
                cs.dbw = 1u;
                cs.dpsm = GS_PSM_CT32;
                cs.rrw = rrw;
                cs.rrh = rrh;
                cs.page = (dbp / 32u) % kVramPageCount;
                std::memcpy(cs.pixels.data(), pixels, total * 4u);
                m_l1Valid = false;
                m_cachedSubmitVersion = 0u;
                m_lastDrawOpVersion = 0u;
                markVramUploadUnlocked(dbp, 1u, GS_PSM_CT32, 0u, 0u, rrw, rrh);
            };

            auto applySlowCt32 = [&](uint32_t dbp, uint32_t dbw, uint32_t rrw, uint32_t rrh, const uint8_t *data, uint32_t byteSize)
            {
                if (rrw == 0u || rrh == 0u || !data || byteSize < rrw * rrh * 4u)
                    return;
                const PageSpan span = pageSpan(dbp, dbw, GS_PSM_CT32, 0u, 0u, rrw - 1u, rrh - 1u);
                if (!m_rawClutSlots.empty())
                {
                    for (auto cit = m_rawClutSlots.begin(); cit != m_rawClutSlots.end(); )
                    {
                        bool overlaps = (cit->first == dbp);
                        if (!overlaps)
                        {
                            const uint32_t cpage = cit->second.page;
                            for (uint32_t i = 0; i < span.count; ++i)
                            {
                                if (((span.first + i) % kVramPageCount) == cpage)
                                {
                                    overlaps = true;
                                    break;
                                }
                            }
                        }
                        if (overlaps)
                            cit = m_rawClutSlots.erase(cit);
                        else
                            ++cit;
                    }
                }
                materializePagesUnlocked(span);
                materializeClutsInSpanUnlocked(span);
                // Write directly without using writeLinearToVramUnlocked(), which depends on m_transferState
                // (stale after a prior PATH3 transfer, causing every pixel to hit one coord).
                const auto writeFn = m_writeVram[GS_PSM_CT32];
                for (uint32_t y = 0; y < rrh; ++y)
                {
                    const uint8_t *row = data + y * rrw * 4u;
                    for (uint32_t x = 0; x < rrw; ++x)
                    {
                        uint32_t value = 0u;
                        std::memcpy(&value, row + x * 4u, 4);
                        writeFn(m_vram, dbp, dbw, x, y, value);
                    }
                }
                markPagesDirtyUnlocked(span);
                markVramUploadUnlocked(dbp, dbw, GS_PSM_CT32, 0u, 0u, rrw, rrh);
                for (uint32_t i = 0; i < span.count; ++i)
                {
                    const uint32_t p = (span.first + i) % kVramPageCount;
                    if (m_fbGpuWriteSeq[p] != 0u)
                        m_fbVramUploadSeq[p] = ++m_fbSeqCounter;
                }
                m_l1Valid = false;
                m_cachedSubmitVersion = 0u;
                m_lastDrawOpVersion = 0u;
            };

            if (batch.hasClut)
            {
                const uint32_t totalClut = batch.clutRrw * batch.clutRrh;
                if (batch.clutRrw <= 16u && batch.clutRrh <= 16u && totalClut > 0u && totalClut <= 256u &&
                    m_rawSlots.find(batch.clutDbp) == m_rawSlots.end())
                {
                    applyFastClut(batch.clutDbp, batch.clutRrw, batch.clutRrh, batch.clutPixels);
                }
                else
                {
                    applySlowCt32(batch.clutDbp, 1u, batch.clutRrw, batch.clutRrh,
                                  reinterpret_cast<const uint8_t *>(batch.clutPixels), totalClut * 4u);
                }
            }

            for (uint32_t mi = 0; mi < batch.mipCount; ++mi)
            {
                auto &mip = batch.mips[mi];
                if (!mip.bytes || mip.rrw == 0u || mip.rrh == 0u)
                    continue;
                const uint32_t dbp = mip.dbp;
                const uint32_t dbw = std::max<uint32_t>(mip.dbw, 1u);
                const uint32_t rrw = mip.rrw;
                const uint32_t rrh = mip.rrh;
                const uint32_t totalPixels = rrw * rrh;
                const uint32_t expectedBytes = totalPixels * 4u;
                if (mip.bytes->size() < expectedBytes)
                    continue;

                if (totalPixels > 256u)
                {
                    const PageSpan span = pageSpan(dbp, dbw, GS_PSM_CT32, 0u, 0u, rrw - 1u, rrh - 1u);
                    if (!m_rawClutSlots.empty())
                    {
                        for (auto cit = m_rawClutSlots.begin(); cit != m_rawClutSlots.end(); )
                        {
                            bool overlaps = (cit->first == dbp);
                            if (!overlaps)
                            {
                                const uint32_t cpage = cit->second.page;
                                for (uint32_t i = 0; i < span.count; ++i)
                                {
                                    if (((span.first + i) % kVramPageCount) == cpage)
                                    {
                                        overlaps = true;
                                        break;
                                    }
                                }
                            }
                            if (overlaps)
                                cit = m_rawClutSlots.erase(cit);
                            else
                                ++cit;
                        }
                    }

                    for (uint32_t i = 0; i < span.count; ++i)
                    {
                        const uint32_t p = (span.first + i) % kVramPageCount;
                        const uint32_t prevDbp = m_pageSlotDbp[p];
                        if (prevDbp != kNoSlot && prevDbp != dbp)
                        {
                            auto pit = m_rawSlots.find(prevDbp);
                            if (pit != m_rawSlots.end() && !pit->second.materialized)
                                materializeSlotUnlocked(pit->second);
                        }
                    }

                    RawUploadSlot &slot = m_rawSlots[dbp];
                    if (slot.valid)
                    {
                        if (!slot.materialized && (slot.span.first != span.first || slot.span.count > span.count))
                            materializeSlotUnlocked(slot);
                        for (uint32_t i = 0; i < slot.span.count; ++i)
                        {
                            const uint32_t p = (slot.span.first + i) % kVramPageCount;
                            if (m_pageSlotDbp[p] == dbp)
                                m_pageSlotDbp[p] = kNoSlot;
                        }
                    }

                    slot.valid = true;
                    slot.materialized = false;
                    slot.dbp = dbp;
                    slot.dbw = dbw;
                    slot.dpsm = GS_PSM_CT32;
                    slot.rrw = rrw;
                    slot.rrh = rrh;
                    slot.span = span;
                    slot.rawHash = mip.rawHash;
                    slot.rawBytes.clear();
                    slot.rawBytesShared = std::move(mip.bytes);

                    for (uint32_t i = 0; i < span.count; ++i)
                    {
                        const uint32_t p = (span.first + i) % kVramPageCount;
                        if (m_fbGpuWriteSeq[p] != 0u)
                            m_fbVramUploadSeq[p] = ++m_fbSeqCounter;
                    }

                    m_l1Valid = false;
                    m_cachedSubmitVersion = 0u;
                    m_lastDrawOpVersion = 0u;
                    for (uint32_t i = 0; i < span.count; ++i)
                    {
                        const uint32_t p = (span.first + i) % kVramPageCount;
                        m_pageSlotDbp[p] = dbp;
                        ++m_pageGen[p];
                        m_pageHashDirty[p] = true;
                    }
                    markVramUploadUnlocked(dbp, dbw, GS_PSM_CT32, 0u, 0u, rrw, rrh);
                }
                else
                {
                    applySlowCt32(dbp, dbw, rrw, rrh, mip.bytes->data(), expectedBytes);
                }
            }
        }

        void drawMenuQuads2D(const PalMenuVertex *verts, unsigned count)
        {
            if (!verts || count < 3u)
                return;
            std::lock_guard<std::recursive_mutex> stagingLock(m_stagingMutex);
            const bool wide = g_desiredWidescreen.load(std::memory_order_relaxed) &&
                              !cith::bridge().inFmv.load(std::memory_order_relaxed);
            const CithPs2TwoDPlacement mode = (m_twoDPlacement == CithPs2TwoDPlacement::Auto)
                                                  ? CithPs2TwoDPlacement::Centre
                                                  : m_twoDPlacement;
            const uint32_t firstV = static_cast<uint32_t>(m_eeStaging.verts.size());
            m_eeStaging.verts.reserve(firstV + count);
            for (unsigned i = 0; i < count; ++i)
            {
                const PalMenuVertex &src = verts[i];
                GlVertex gv{};
                gv.x = wide ? mapTwoDX(src.x, mode) : src.x;
                gv.y = src.y;
                gv.z = 1.0f;
                gv.s = 0.0f;
                gv.t = 0.0f;
                gv.q = 1.0f;
                gv.r = static_cast<uint8_t>((src.color >> 16) & 0xFFu);
                gv.g = static_cast<uint8_t>((src.color >> 8) & 0xFFu);
                gv.b = static_cast<uint8_t>(src.color & 0xFFu);
                gv.a = static_cast<uint8_t>((src.color >> 24) & 0xFFu);
                gv.fog = 1.0f;
                m_eeStaging.verts.push_back(gv);
            }
            GlOp op{};
            op.kind = GlOp::Kind::MenuQuads2D;
            op.state.fbp = m_activeSceneFbp;
            op.state.zbp = m_activeSceneZbp;
            op.firstVertex = firstV;
            op.vertexCount = count;
            m_eeStaging.ops.push_back(op);
            dumpLine("HOST MenuQuads2D fb=0x%03X verts=%u", op.state.fbp, count);
            m_lastDrawOpVersion = 0u;
            m_fbGpuWriteSeq[op.state.fbp] = ++m_fbSeqCounter;
        }

        void drawMovieFrame(const CithPs2MovieFrame &f)
        {
            const int w = f.width & ~1;
            const int h = f.height & ~1;
            if (w <= 0 || h <= 0 || w > 2048 || h > 2048 || f.x < 0 || f.y < 0)
                return;
            if (f.upload && (!f.planeY || !f.planeU || !f.planeV))
                return;
            std::lock_guard<std::recursive_mutex> stagingLock(m_stagingMutex);
            hashCheckFlip(); // movie frames issue few GS ops of their own; keep one hash line per flip
            GlOp op{};
            op.kind = GlOp::Kind::MovieYuv;
            op.state.fbp = f.fbp & 0x1FFu;
            op.blitX = static_cast<uint32_t>(f.x);
            op.blitY = static_cast<uint32_t>(f.y);
            op.blitW = static_cast<uint32_t>(w);
            op.blitH = static_cast<uint32_t>(h);
            op.movieUpload = f.upload;
            if (f.upload)
            {
                const size_t ySize = static_cast<size_t>(w) * h;
                const size_t cSize = static_cast<size_t>(w / 2) * (h / 2);
                op.blitDataOffset = static_cast<uint32_t>(m_eeStaging.blitPixels.size());
                m_eeStaging.blitPixels.insert(m_eeStaging.blitPixels.end(), f.planeY, f.planeY + ySize);
                m_eeStaging.blitPixels.insert(m_eeStaging.blitPixels.end(), f.planeU, f.planeU + cSize);
                m_eeStaging.blitPixels.insert(m_eeStaging.blitPixels.end(), f.planeV, f.planeV + cSize);
            }
            m_eeStaging.ops.push_back(op);
            dumpLine("HOST MovieYuv fb=0x%03X %dx%d at %d,%d upload=%d", op.state.fbp, w, h, f.x, f.y, f.upload ? 1 : 0);
            m_lastDrawOpVersion = 0u;
            m_fbGpuWriteSeq[op.state.fbp] = ++m_fbSeqCounter;
        }

        void setSpriteShader(CithPs2SpriteShader shader, float rescueSeconds)
        {
            m_activeSpriteShader = shader;
            m_activeRescueSeconds = rescueSeconds;
        }

        bool drawSprites3D(uint32_t texHandle, const float viewToScreen[16],
                           float depthBias, const PalSpriteQuad *quads,
                           unsigned count, bool overlay)
        {
            if (!viewToScreen || !quads || count == 0u)
                return false;
            std::lock_guard<std::recursive_mutex> stagingLock(m_stagingMutex);
            const float ofx = m_activeSceneOfx;
            const float ofy = m_activeSceneOfy;
            const float invZMax = (m_activeSceneZMax > 1.0f) ? (1.0f / m_activeSceneZMax) : (1.0f / 16777215.0f);
            const float ySign = (viewToScreen[5] > 0.0f) ? -1.0f : 1.0f;

            const uint32_t firstV = static_cast<uint32_t>(m_eeStaging.verts.size());
            uint32_t emitted = 0u;
            for (unsigned qi = 0; qi < count; ++qi)
            {
                GlVertex qv[4]{};
                bool visible = true;
                for (unsigned vi = 0; vi < 4; ++vi)
                {
                    const PalSpriteVertex &sv = quads[qi].vertex[vi];
                    const float vx = sv.x;
                    const float vy = sv.y * ySign;
                    const float vz = sv.z;
                    const float cx = vx * viewToScreen[0] + vy * viewToScreen[4] + vz * viewToScreen[8] + viewToScreen[12];
                    const float cy = vx * viewToScreen[1] + vy * viewToScreen[5] + vz * viewToScreen[9] + viewToScreen[13];
                    const float cz = vx * viewToScreen[2] + vy * viewToScreen[6] + vz * viewToScreen[10] + viewToScreen[14];
                    const float cw = vx * viewToScreen[3] + vy * viewToScreen[7] + vz * viewToScreen[11] + viewToScreen[15];
                    if (!(cw > 1.0f) || !std::isfinite(cw))
                    {
                        visible = false;
                        break;
                    }
                    const float q = 1.0f / cw;
                    const float gsX = cx * q;
                    const float gsY = cy * q;
                    const float gsZ = (cz * q) * 16.0f;
                    GlVertex &gv = qv[vi];
                    gv.x = gsX - ofx;
                    gv.y = gsY - ofy;
                    gv.z = std::clamp(gsZ * invZMax + depthBias, 0.0f, 1.0f);
                    gv.s = sv.u * q;
                    gv.t = sv.v * q;
                    gv.q = q;
                    gv.r = static_cast<uint8_t>((sv.color >> 16) & 0xFFu);
                    gv.g = static_cast<uint8_t>((sv.color >> 8) & 0xFFu);
                    gv.b = static_cast<uint8_t>(sv.color & 0xFFu);
                    gv.a = static_cast<uint8_t>((sv.color >> 24) & 0xFFu);
                    gv.fog = 1.0f;
                }
                if (!visible)
                    continue;
                m_eeStaging.verts.push_back(qv[0]);
                m_eeStaging.verts.push_back(qv[1]);
                m_eeStaging.verts.push_back(qv[2]);
                m_eeStaging.verts.push_back(qv[0]);
                m_eeStaging.verts.push_back(qv[2]);
                m_eeStaging.verts.push_back(qv[3]);
                emitted += 6u;
            }
            if (emitted == 0u)
                return false;

            GlOp op{};
            op.kind = GlOp::Kind::CustomSprite3D;
            op.state.fbp = m_activeSceneFbp;
            op.state.zbp = m_activeSceneZbp;
            op.state.texHandle = texHandle;
            op.spriteShader = m_activeSpriteShader;
            op.spriteOverlay = overlay;
            op.rescueTime = m_activeRescueSeconds;
            op.firstVertex = firstV;
            op.vertexCount = emitted;
            m_eeStaging.ops.push_back(op);
            dumpLine("HOST CustomSprite3D fb=0x%03X tex=%s%u shader=%u overlay=%u verts=%u",
                     op.state.fbp, (texHandle & kFboTexFlag) ? "FBO:" : "h=", texHandle & ~(kFboTexFlag | kFboSelfFlag),
                     static_cast<unsigned>(op.spriteShader), overlay ? 1u : 0u, emitted);
            m_lastDrawOpVersion = 0u;
            m_fbGpuWriteSeq[op.state.fbp] = ++m_fbSeqCounter;
            return true;
        }

        bool previewBegin()
        {
            std::lock_guard<std::recursive_mutex> stagingLock(m_stagingMutex);
            m_inPreview = true;
            m_previewScale = cithGlGsPreviewScale();
            m_cachedSubmitVersion = 0u;
            m_lastDrawOpVersion = 0u;

            GlOp op{};
            op.kind = GlOp::Kind::ClearFb;
            op.state.fbp = kPreviewFbp;
            op.state.zbp = kPreviewZbp;
            op.state.fpsm = GS_PSM_CT32;
            op.state.fbmsk = 0u;
            op.state.sx0 = 0u;
            op.state.sy0 = 0u;
            op.state.sx1 = 639u;
            op.state.sy1 = 511u;
            op.clearRgba = 0x00000000u;
            op.clearDepth = true;
            m_eeStaging.ops.push_back(op);
            return true;
        }

        bool previewEnd(float centerX, float bottomY, float height)
        {
            std::lock_guard<std::recursive_mutex> stagingLock(m_stagingMutex);
            m_inPreview = false;
            m_cachedSubmitVersion = 0u;
            m_lastDrawOpVersion = 0u;
            if (!(height > 0.0f))
                return false;

            const bool wide = g_desiredWidescreen.load(std::memory_order_relaxed) &&
                              !cith::bridge().inFmv.load(std::memory_order_relaxed);
            const CithPs2TwoDPlacement mode = (m_twoDPlacement == CithPs2TwoDPlacement::Auto)
                                                  ? CithPs2TwoDPlacement::Centre
                                                  : m_twoDPlacement;
            const float cx = wide ? mapTwoDX(centerX, mode) : centerX;
            const float w = wide ? (height * 0.75f) : height;
            const float left = cx - w * 0.5f;
            const float right = cx + w * 0.5f;
            const float bottom = bottomY;
            const float top = bottom - height;
            const float uMax = m_previewScale;
            const float vMax = m_previewScale * (480.0f / 512.0f);

            const GlVertex tl{left, top, 1.0f, 0.0f, 0.0f, 1.0f, 255, 255, 255, 255, 1.0f};
            const GlVertex tr{right, top, 1.0f, uMax, 0.0f, 1.0f, 255, 255, 255, 255, 1.0f};
            const GlVertex br{right, bottom, 1.0f, uMax, vMax, 1.0f, 255, 255, 255, 255, 1.0f};
            const GlVertex bl{left, bottom, 1.0f, 0.0f, vMax, 1.0f, 255, 255, 255, 255, 1.0f};
            const uint32_t firstV = static_cast<uint32_t>(m_eeStaging.verts.size());
            m_eeStaging.verts.push_back(tl);
            m_eeStaging.verts.push_back(tr);
            m_eeStaging.verts.push_back(br);
            m_eeStaging.verts.push_back(tl);
            m_eeStaging.verts.push_back(br);
            m_eeStaging.verts.push_back(bl);

            GlOp op{};
            op.kind = GlOp::Kind::CompositePreview2D;
            op.state.fbp = m_activeSceneFbp;
            op.state.zbp = m_activeSceneZbp;
            op.firstVertex = firstV;
            op.vertexCount = 6u;
            m_eeStaging.ops.push_back(op);
            dumpLine("HOST CompositePreview2D fb=0x%03X", op.state.fbp);
            m_fbGpuWriteSeq[op.state.fbp] = ++m_fbSeqCounter;
            return true;
        }

        // ---- GL-op hash per game frame (differential tests, CITH_PS2_GLHASH_FILE) ----------
        // Hashes what the backend records for the render thread, cut at DISPFB flips (counted on the EE
        // thread, so a frame here is a game frame, not a host present). Independent of how the stream
        // is split into hand-off batches: an op whose state equals the previous draw's adds only its
        // vertices, so draws merged in one run and split by a hand-off in another hash the same.
        // catMatSlot (a batch-relative index) is left out.

        static uint64_t mixHash(uint64_t h, uint64_t v)
        {
            h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
            return h * 0xFF51AFD7ED558CCDull;
        }

        uint64_t hashDrawState(uint64_t h, const GlDrawState &s) const
        {
            const uint64_t w0 = static_cast<uint64_t>(s.fbp) | (static_cast<uint64_t>(s.zbp) << 16) |
                                (static_cast<uint64_t>(s.fbmsk) << 32);
            const uint64_t w1 = static_cast<uint64_t>(s.fpsm) | (static_cast<uint64_t>(s.zpsm) << 8) |
                                (static_cast<uint64_t>(s.zmask) << 16) | (static_cast<uint64_t>(s.ztst) << 24) |
                                (static_cast<uint64_t>(s.ate) << 32) | (static_cast<uint64_t>(s.atst) << 40) |
                                (static_cast<uint64_t>(s.aref) << 48) | (static_cast<uint64_t>(s.afail) << 56);
            const uint64_t w2 = static_cast<uint64_t>(s.abe) | (static_cast<uint64_t>(s.pabe) << 8) |
                                (static_cast<uint64_t>(s.fba) << 16) | (static_cast<uint64_t>(s.fge) << 24) |
                                (static_cast<uint64_t>(s.fogR) << 32) | (static_cast<uint64_t>(s.fogG) << 40) |
                                (static_cast<uint64_t>(s.fogB) << 48) | (static_cast<uint64_t>(s.tme) << 56);
            const uint64_t w3 = static_cast<uint64_t>(s.fst) | (static_cast<uint64_t>(s.tfx) << 8) |
                                (static_cast<uint64_t>(s.tcc) << 16) | (static_cast<uint64_t>(s.linear) << 24) |
                                (static_cast<uint64_t>(s.wrapU) << 32) | (static_cast<uint64_t>(s.wrapV) << 40);
            const uint64_t w4 = static_cast<uint64_t>(s.minU) | (static_cast<uint64_t>(s.maxU) << 16) |
                                (static_cast<uint64_t>(s.minV) << 32) | (static_cast<uint64_t>(s.maxV) << 48);
            const uint64_t w5 = static_cast<uint64_t>(s.texW) | (static_cast<uint64_t>(s.texH) << 16) |
                                (static_cast<uint64_t>(s.sx0) << 32) | (static_cast<uint64_t>(s.sy0) << 48);
            const uint64_t w6 = static_cast<uint64_t>(s.sx1) | (static_cast<uint64_t>(s.sy1) << 16) |
                                (static_cast<uint64_t>(s.texHandle) << 32);
            for (uint64_t w : {w0, w1, w2, w3, w4, w5, w6, s.alphaReg})
                h = mixHash(h, w);
            return h;
        }

        // Word-sequential fold with no length or finalizer, so a run of vertices hashes the same
        // whether it arrives in one op or split across two.
        static uint64_t hashVertexStream(uint64_t h, const GlVertex *v, uint32_t n)
        {
            static_assert(sizeof(GlVertex) % 8u == 0u, "GlVertex must be whole 64-bit words");
            const uint8_t *p = reinterpret_cast<const uint8_t *>(v);
            const size_t words = static_cast<size_t>(n) * (sizeof(GlVertex) / 8u);
            for (size_t i = 0; i < words; ++i)
            {
                uint64_t w;
                std::memcpy(&w, p + i * 8u, 8);
                h = (h ^ w) * 0x9E3779B185EBCA87ull;
                h ^= h >> 29;
            }
            return h;
        }

        // CITH_PS2_GLHASH_DETAIL=<flip>[,<verts>]: per-draw lines (#D, and #V for the first <verts>
        // vertices) for that game frame, to find what differs between two runs.
        static uint64_t hashDetailFlip()
        {
            static const uint64_t s_flip = [] {
                const char *v = std::getenv("CITH_PS2_GLHASH_DETAIL");
                return (v && v[0] != '\0') ? static_cast<uint64_t>(std::strtoull(v, nullptr, 10)) : ~0ull;
            }();
            return s_flip;
        }
        static uint32_t hashDetailVerts()
        {
            static const uint32_t s_n = [] {
                const char *v = std::getenv("CITH_PS2_GLHASH_DETAIL");
                const char *c = v ? std::strchr(v, ',') : nullptr;
                return c ? static_cast<uint32_t>(std::strtoul(c + 1, nullptr, 10)) : 0u;
            }();
            return s_n;
        }

        // Folds everything recorded into m_eeStaging since the last call into the frame hash.
        void hashStagingTail()
        {
            const auto &ops = m_eeStaging.ops;
            for (size_t i = m_hashOp; i < ops.size(); ++i)
            {
                const GlOp &op = ops[i];
                const bool resumed = (i == m_hashOp) && m_hashOpStarted;
                if (op.kind == GlOp::Kind::Draw)
                {
                    if (!resumed && !(m_hashHaveState && op.state == m_hashState &&
                                      op.state.catMatSlot == m_hashState.catMatSlot))
                    {
                        GlDrawState s = op.state;
                        s.catMatSlot = 0u;
                        m_hash = hashDrawState(mixHash(m_hash, 0xD0u), s);
                        m_hashState = op.state;
                        m_hashHaveState = true;
                        ++m_hashDraws;
                    }
                    const uint32_t from = resumed ? m_hashOpVerts : 0u;
                    if (op.vertexCount > from)
                    {
                        const GlVertex *v = m_eeStaging.verts.data() + op.firstVertex + from;
                        const uint32_t n = op.vertexCount - from;
                        m_hash = hashVertexStream(m_hash, v, n);
                        m_hashVerts += n;
                        if (m_hashFlip == hashDetailFlip())
                        {
                            GlDrawState s = op.state;
                            s.catMatSlot = 0u;
                            std::lock_guard<std::mutex> lock(g_glHashFileMutex);
                            std::fprintf(g_glHashFile, "#D draw state=%016llx tex=%u fbp=%03X n=%u verts=%016llx\n",
                                         static_cast<unsigned long long>(hashDrawState(0u, s)), s.texHandle, s.fbp, n,
                                         static_cast<unsigned long long>(hashBytes64(reinterpret_cast<const uint8_t *>(v), n * sizeof(GlVertex))));
                            for (uint32_t k = 0; k < std::min<uint32_t>(n, hashDetailVerts()); ++k)
                                std::fprintf(g_glHashFile, "#V %a %a %a | %a %a %a | %02X%02X%02X%02X | %a\n",
                                             v[k].x, v[k].y, v[k].z, v[k].s, v[k].t, v[k].q, v[k].r, v[k].g, v[k].b, v[k].a, v[k].fog);
                        }
                    }
                }
                else if (!resumed)
                {
                    m_hashHaveState = false;
                    GlDrawState s = op.state;
                    s.catMatSlot = 0u;
                    m_hash = mixHash(m_hash, 0xE0u + static_cast<uint64_t>(op.kind));
                    m_hash = hashDrawState(m_hash, s);
                    m_hash = mixHash(m_hash, static_cast<uint64_t>(op.clearRgba) | (static_cast<uint64_t>(op.clearDepth) << 32));
                    m_hash = mixHash(m_hash, static_cast<uint64_t>(op.blitX) | (static_cast<uint64_t>(op.blitY) << 16) |
                                                 (static_cast<uint64_t>(op.blitW) << 32) | (static_cast<uint64_t>(op.blitH) << 48));
                    if (op.kind == GlOp::Kind::BlitVramToFb)
                    {
                        const size_t bytes = static_cast<size_t>(op.blitW) * op.blitH * 4u;
                        if (op.blitDataOffset + bytes <= m_eeStaging.blitPixels.size())
                            m_hash = hashBytes64(m_eeStaging.blitPixels.data() + op.blitDataOffset, bytes, m_hash);
                    }
                    else if (op.kind == GlOp::Kind::MovieYuv)
                    {
                        // Position and size are in the blit fields above; a frame without upload repeats the last picture.
                        // The picture depends on host timing (decoder vs. vblank), so movie frames are not deterministic.
                        m_hash = mixHash(m_hash, op.movieUpload ? 1u : 0u);
                        const size_t bytes = static_cast<size_t>(op.blitW) * op.blitH * 3u / 2u;
                        if (op.movieUpload && op.blitDataOffset + bytes <= m_eeStaging.blitPixels.size())
                            m_hash = hashBytes64(m_eeStaging.blitPixels.data() + op.blitDataOffset, bytes,
                                                 mixHash(m_hash, static_cast<uint64_t>(op.blitW) | (static_cast<uint64_t>(op.blitH) << 16)));
                    }
                    else if (op.vertexCount != 0u &&
                             op.firstVertex + op.vertexCount <= m_eeStaging.verts.size())
                    {
                        m_hash = hashVertexStream(m_hash, m_eeStaging.verts.data() + op.firstVertex, op.vertexCount);
                        m_hashVerts += op.vertexCount;
                    }
                    ++m_hashDraws;
                }
            }
            if (!ops.empty())
            {
                m_hashOp = ops.size() - 1u;
                m_hashOpVerts = ops.back().vertexCount;
                m_hashOpStarted = true;
            }
            for (size_t i = m_hashTexUp; i < m_eeStaging.texUploads.size(); ++i)
            {
                const GlTexUpload &u = m_eeStaging.texUploads[i];
                // Own accumulator: uploads interleave with ops differently depending on where
                // the hand-off batches are cut.
                m_hashTex = mixHash(m_hashTex, 0xF0u | (static_cast<uint64_t>(u.handle) << 8) |
                                                   (static_cast<uint64_t>(u.width) << 40));
                m_hashTex = hashBytes64(u.rgba.data(), u.rgba.size(), mixHash(m_hashTex, u.height));
                ++m_hashTexUploads;
            }
            m_hashTexUp = m_eeStaging.texUploads.size();
        }

        // m_eeStaging is about to be emptied (handed to the render thread).
        void hashBeforeStagingClear()
        {
            if (!g_glHashFile)
                return;
            hashStagingTail();
            m_hashOp = 0u;
            m_hashOpVerts = 0u;
            m_hashOpStarted = false;
            m_hashTexUp = 0u;
        }

        // Called at every backend entry on the GS-stream side: a DISPFB flip since the last entry
        // closes the frame.
        void hashCheckFlip()
        {
            if (!g_glHashFile)
                return;
            const uint64_t flip = ps2_get_gs_stream_flip_count();
            if (flip == m_hashFlip)
                return;
            hashStagingTail();
            {
                std::lock_guard<std::mutex> lock(g_glHashFileMutex);
                std::fprintf(g_glHashFile, "%llu %016llx draws=%u verts=%u tex=%u\n",
                             static_cast<unsigned long long>(m_hashFlip), static_cast<unsigned long long>(mixHash(m_hash, m_hashTex)),
                             m_hashDraws, m_hashVerts, m_hashTexUploads);
            }
            m_hashFlip = flip;
            m_hash = 0xCBF29CE484222325ull;
            m_hashTex = 0u;
            m_hashDraws = m_hashVerts = m_hashTexUploads = 0u;
            m_hashHaveState = false;
        }

        // ---- F11 frame dump (diagnostics) -------------------------------------------------
        // Records every GS-stream event of the next two presented frames in submission order
        // (draw ops with full GS state and texture source, VRAM transfers, clears, host-injected
        // draws) to gs_ops.txt, and reads back render targets around each draw that samples a
        // render target as a texture. Images are written by a background thread.

        void requestFrameDump(const std::string &dir, const std::string &scene)
        {
            std::lock_guard<std::mutex> lock(m_dumpMutex);
            if (m_dumpPhase != 0)
                return;
            m_dumpDir = dir;
            m_dumpScene = scene;
            m_dumpPhase = 1;
        }

        static const char *dumpPsmName(uint32_t psm)
        {
            switch (psm)
            {
            case GS_PSM_CT32: return "CT32";
            case GS_PSM_CT24: return "CT24";
            case GS_PSM_CT16: return "CT16";
            case GS_PSM_CT16S: return "CT16S";
            case GS_PSM_T8: return "T8";
            case GS_PSM_T4: return "T4";
            case GS_PSM_T8H: return "T8H";
            case GS_PSM_T4HL: return "T4HL";
            case GS_PSM_T4HH: return "T4HH";
            case GS_PSM_Z32: return "Z32";
            case GS_PSM_Z24: return "Z24";
            case GS_PSM_Z16: return "Z16";
            case GS_PSM_Z16S: return "Z16S";
            default: return "?";
            }
        }

        static const char *dumpPrimName(uint32_t type)
        {
            static const char *kNames[8] = {"POINT", "LINE", "LSTRIP", "TRI", "TSTRIP", "TFAN", "SPRITE", "INV"};
            return kNames[type & 7u];
        }

        void dumpLineUnlocked(const char *fmt, ...) __attribute__((format(printf, 2, 3)))
        {
            char buf[1024];
            va_list ap;
            va_start(ap, fmt);
            std::vsnprintf(buf, sizeof(buf), fmt, ap);
            va_end(ap);
            DumpRec rec{};
            rec.text = buf;
            m_dumpRecs.push_back(std::move(rec));
            m_dumpLastDrawRec = -1;
        }

        template <typename... Args>
        void dumpLine(const char *fmt, Args... args)
        {
            if (!m_dumpActive.load(std::memory_order_relaxed))
                return;
            std::lock_guard<std::mutex> lock(m_dumpMutex);
            if (m_dumpPhase != 2)
                return;
            dumpLineUnlocked(fmt, args...);
        }

        void dumpUpload(const char *path, uint32_t dbp, uint32_t dbw, uint32_t dpsm, uint32_t dsax, uint32_t dsay,
                        uint32_t rrw, uint32_t rrh, uint32_t bytes, const PageSpan &span, bool bumps)
        {
            if (!m_dumpActive.load(std::memory_order_relaxed))
                return;
            std::string fboPages;
            for (uint32_t i = 0; i < span.count; ++i)
            {
                const uint32_t p = (span.first + i) % kVramPageCount;
                if (m_fbGpuWriteSeq[p] != 0u)
                {
                    char b[48];
                    std::snprintf(b, sizeof(b), " 0x%03X(gpu=%llu up=%llu)", p,
                                  static_cast<unsigned long long>(m_fbGpuWriteSeq[p]),
                                  static_cast<unsigned long long>(m_fbVramUploadSeq[p]));
                    fboPages += b;
                }
            }
            dumpLine("UPLOAD %s dbp=0x%04X(pg 0x%03X) dbw=%u %s dsa=(%u,%u) rr=%ux%u bytes=%u pages=0x%03X+%u bump=%s rtPages:%s",
                     path, dbp, (dbp >> 5u) & 0x1FFu, dbw, dumpPsmName(dpsm), dsax, dsay, rrw, rrh, bytes,
                     span.first, span.count, bumps ? "yes" : "NO", fboPages.empty() ? " -" : fboPages.c_str());
        }

        void dumpRecordDraw(const GSDrawState &state, const GlDrawState &gl,
                            uint32_t firstV, uint32_t count, bool merged)
        {
            std::lock_guard<std::mutex> lock(m_dumpMutex);
            if (m_dumpPhase != 2 || m_eeStaging.ops.empty())
                return;
            GlOp &op = m_eeStaging.ops.back();
            const GlVertex *v = m_eeStaging.verts.data() + firstV;
            if (!merged || m_dumpLastDrawRec < 0)
            {
                const auto &c = state.context;
                const auto &t = c.tex0;
                const uint32_t texPage = (t.tbp0 >> 5u) & 0x1FFu;
                char src[96];
                if (!state.prim.tme)
                    std::snprintf(src, sizeof(src), "-");
                else if ((gl.texHandle & kFboTexFlag) != 0u)
                    std::snprintf(src, sizeof(src), (gl.texHandle & kFboSelfFlag) ? "FBO-self(0x%03X)" : "FBO(0x%03X)",
                                  gl.texHandle & 0x1FFu);
                else
                    std::snprintf(src, sizeof(src), "VRAM(h=%u)", gl.texHandle);
                const uint64_t a = c.alpha;
                char head[1024];
                std::snprintf(head, sizeof(head),
                              "DRAW %-6s ctx=%u fb=0x%03X fbw=%u %s fbmsk=%08X z=0x%03X %s zmsk=%u ztst=%u ofs=(%u,%u) sc=(%u,%u)-(%u,%u)"
                              " | tme=%u fst=%u tex0=[tbp=0x%04X(pg 0x%03X) tbw=%u %s %ux%u tcc=%u tfx=%u cbp=0x%04X %s csm=%u csa=%u] texa=(%02X,%u,%02X)"
                              " src=%s seq(gpu=%llu up=%llu) clamp=%llX tex1=%llX"
                              " | abe=%u alpha=(A%u B%u C%u D%u fix=%02X) pabe=%u fba=%u fge=%u colclamp=%llu"
                              " test=(ate=%u atst=%u aref=%02X afail=%u date=%u) iip=%u",
                              dumpPrimName(state.prim.type), state.prim.ctxt ? 2u : 1u,
                              c.frame.fbp, c.frame.fbw, dumpPsmName(c.frame.psm), c.frame.fbmsk,
                              c.zbuf.zbp, dumpPsmName(c.zbuf.psm), c.zbuf.zmask ? 1u : 0u, gl.ztst,
                              c.xyoffset.ofx >> 4, c.xyoffset.ofy >> 4,
                              c.scissor.x0, c.scissor.y0, c.scissor.x1, c.scissor.y1,
                              state.prim.tme ? 1u : 0u, state.prim.fst ? 1u : 0u,
                              t.tbp0, texPage, t.tbw, dumpPsmName(t.psm),
                              static_cast<unsigned>(state.textureWidth), static_cast<unsigned>(state.textureHeight),
                              t.tcc, t.tfx, t.cbp, dumpPsmName(t.cpsm), t.csm, t.csa,
                              state.texa.ta0, state.texa.aem ? 1u : 0u, state.texa.ta1,
                              src,
                              static_cast<unsigned long long>(m_fbGpuWriteSeq[texPage]),
                              static_cast<unsigned long long>(m_fbVramUploadSeq[texPage]),
                              static_cast<unsigned long long>(c.clamp), static_cast<unsigned long long>(c.tex1),
                              state.prim.abe ? 1u : 0u,
                              static_cast<unsigned>(a & 3u), static_cast<unsigned>((a >> 2) & 3u),
                              static_cast<unsigned>((a >> 4) & 3u), static_cast<unsigned>((a >> 6) & 3u),
                              static_cast<unsigned>((a >> 32) & 0xFFu),
                              state.pabe ? 1u : 0u, gl.fba, state.prim.fge ? 1u : 0u,
                              static_cast<unsigned long long>(state.colclamp),
                              gl.ate, gl.atst, gl.aref, gl.afail,
                              static_cast<unsigned>((c.test >> 14) & 1u), state.prim.iip ? 1u : 0u);
                DumpRec rec{};
                rec.id = m_dumpNextId++;
                rec.text = head;
                rec.geom = true;
                m_dumpRecs.push_back(std::move(rec));
                m_dumpLastDrawRec = static_cast<int64_t>(m_dumpRecs.size() - 1u);
                if (op.dumpId == 0u)
                    op.dumpId = m_dumpRecs.back().id;
                if (state.prim.tme && (gl.texHandle & kFboTexFlag) != 0u && m_dumpSnapBudget > 0u && !op.dumpSnap)
                {
                    op.dumpSnap = true;
                    --m_dumpSnapBudget;
                    m_dumpRecs.back().snap = true;
                }
            }
            DumpRec &r = m_dumpRecs[static_cast<size_t>(m_dumpLastDrawRec)];
            for (uint32_t i = 0; i < count; ++i)
            {
                const GlVertex &gv = v[i];
                r.x0 = std::min(r.x0, gv.x); r.x1 = std::max(r.x1, gv.x);
                r.y0 = std::min(r.y0, gv.y); r.y1 = std::max(r.y1, gv.y);
                r.s0 = std::min(r.s0, gv.s); r.s1 = std::max(r.s1, gv.s);
                r.t0 = std::min(r.t0, gv.t); r.t1 = std::max(r.t1, gv.t);
                r.q0 = std::min(r.q0, gv.q); r.q1 = std::max(r.q1, gv.q);
                r.a0 = std::min<uint32_t>(r.a0, gv.a); r.a1 = std::max<uint32_t>(r.a1, gv.a);
                r.c0 = std::min<uint32_t>(r.c0, (static_cast<uint32_t>(gv.r) + gv.g + gv.b) / 3u);
                r.c1 = std::max<uint32_t>(r.c1, (static_cast<uint32_t>(gv.r) + gv.g + gv.b) / 3u);
            }
            r.verts += count;
            ++r.prims;
        }

        // Called from Sync(Presentation) on the GS-stream side, before staging is flushed.
        void dumpOnPresentation()
        {
            std::lock_guard<std::mutex> lock(m_dumpMutex);
            if (m_dumpPhase == 1)
            {
                m_dumpPhase = 2;
                m_dumpPresentsLeft = 2;
                m_dumpRecs.clear();
                m_dumpNextId = 1u;
                m_dumpSnapBudget = 64u;
                m_dumpLastDrawRec = -1;
                m_dumpGlDir = m_dumpDir;
                m_dumpActive.store(true, std::memory_order_relaxed);
                dumpLineUnlocked("=== PRESENT (capture start) internal=%ux%u msaa=%d",
                                 m_internalW.load(std::memory_order_relaxed),
                                 m_internalH.load(std::memory_order_relaxed),
                                 m_msaaSamples.load(std::memory_order_relaxed));
                return;
            }
            if (m_dumpPhase != 2)
                return;
            dumpLineUnlocked("=== PRESENT");
            if (--m_dumpPresentsLeft > 0)
                return;

            m_dumpActive.store(false, std::memory_order_relaxed);
            m_dumpPhase = 0;
            GlOp op{};
            op.kind = GlOp::Kind::DumpReadback;
            m_eeStaging.ops.push_back(op);
            m_lastDrawOpVersion = 0u;
            m_cachedSubmitVersion = 0u;

            std::error_code ec;
            std::filesystem::create_directories(m_dumpDir, ec);
            const std::string path = m_dumpDir + "/gs_ops.txt";
            if (FILE *f = std::fopen(path.c_str(), "w"))
            {
                std::fprintf(f,
                             "# GS stream of two presented frames, in submission order.\n"
                             "# DRAW lines: one GL op (consecutive primitives with identical state are merged).\n"
                             "#   xy = bbox in GS window coords (after XYOFFSET), st/q = raw texcoord range\n"
                             "#   (fst=1: texels; fst=0: S,T,Q floats), src = texture source chosen by the backend\n"
                             "#   (FBO(fbp) = render-target texture, VRAM(h) = uploaded texture cache handle),\n"
                             "#   seq = m_fbGpuWriteSeq / m_fbVramUploadSeq of the texture's base page.\n"
                             "#   [snap] = op_<id>_before/after.png (target) and op_<id>_src.png (FBO source) exist.\n"
                             "# UPLOAD/TRX lines: host->local / local->local transfers; bump = page upload seq advanced.\n"
                             "# SYNC lines: blocks written by transfers since the target's last draw, copied from VRAM\n"
                             "#   into that render target before the next draw (render target / transfer coherency).\n"
                             "# final_fbp<xxx>.png = every render target at the end of the capture.\n");
                std::fprintf(f, "# scene: %s\n", m_dumpScene.empty() ? "?" : m_dumpScene.c_str());
                for (const DumpRec &r : m_dumpRecs)
                {
                    if (!r.geom)
                    {
                        std::fprintf(f, "%s\n", r.text.c_str());
                        continue;
                    }
                    std::fprintf(f, "#%05u %s | prims=%u verts=%u xy=(%.1f,%.1f)-(%.1f,%.1f) st=(%.3f,%.3f)-(%.3f,%.3f) q=%.4f..%.4f a=%u..%u lum=%u..%u%s\n",
                                 r.id, r.text.c_str(), r.prims, r.verts, r.x0, r.y0, r.x1, r.y1,
                                 r.s0, r.t0, r.s1, r.t1, r.q0, r.q1, r.a0, r.a1, r.c0, r.c1,
                                 r.snap ? " [snap]" : "");
                }
                std::fclose(f);
            }
            m_dumpRecs.clear();
            m_dumpRecs.shrink_to_fit();
        }

        // ---- F11 frame dump: GL side ----
        void dumpReadTarget(uint32_t fbp, std::vector<uint8_t> &out)
        {
            out.clear();
            fbp &= 0x1FFu;
            resolveMsaaColor(fbp);
            if (m_colorTexByFbp.find(fbp) == m_colorTexByFbp.end())
                return;
            const GLuint colorTex = getOrCreateColorTex(fbp);
            if (m_dumpFbo == 0u)
            {
                glGenTextures(1, &m_dumpTex);
                glBindTexture(GL_TEXTURE_2D, m_dumpTex);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(kHostFrameWidth), static_cast<GLsizei>(kHostFrameHeight), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glGenFramebuffers(1, &m_dumpFbo);
                glBindFramebuffer(GL_FRAMEBUFFER, m_dumpFbo);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_dumpTex, 0);
            }
            GLboolean mask[4];
            glGetBooleanv(GL_COLOR_WRITEMASK, mask);
            const GLboolean scissorOn = glIsEnabled(GL_SCISSOR_TEST);
            glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, m_readFbo);
            glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colorTex, 0);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_dumpFbo);
            glBlitFramebuffer(0, 0, static_cast<GLint>(m_internalW), static_cast<GLint>(m_internalH),
                              0, 0, static_cast<GLint>(kHostFrameWidth), static_cast<GLint>(kHostFrameHeight),
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, m_dumpFbo);
            out.resize(static_cast<size_t>(kHostFrameWidth) * kHostFrameHeight * 4u);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glPixelStorei(GL_PACK_ROW_LENGTH, 0);
            glReadPixels(0, 0, static_cast<GLsizei>(kHostFrameWidth), static_cast<GLsizei>(kHostFrameHeight),
                         GL_RGBA, GL_UNSIGNED_BYTE, out.data());
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glColorMask(mask[0], mask[1], mask[2], mask[3]);
            if (scissorOn)
                glEnable(GL_SCISSOR_TEST);
        }

        void dumpQueueImage(const std::string &name, uint32_t fbp)
        {
            std::string dir;
            {
                std::lock_guard<std::mutex> lock(m_dumpMutex);
                dir = m_dumpGlDir;
            }
            DumpImage img{};
            img.path = dir + "/" + name;
            dumpReadTarget(fbp, img.rgba);
            if (!img.rgba.empty())
                m_dumpImages.push_back(std::move(img));
        }

        void dumpFlushImagesAsync()
        {
            if (m_dumpImages.empty())
                return;
            auto imgs = std::move(m_dumpImages);
            m_dumpImages.clear();
            std::lock_guard<std::mutex> lock(m_dumpThreadsMutex);
            m_dumpThreads.emplace_back([imgs = std::move(imgs)]() mutable {
                for (auto &img : imgs)
                    writeDumpPng(img.path, img.rgba, kHostFrameWidth, kHostFrameHeight);
            });
        }

    private:
        // ---- OpenGL 3.3 (Main Thread Only) ------------------------------------------------

        static GLuint linkProgramWithVert(GLuint vs, const char *fragSrc, const char *label)
        {
            GLuint fs = compileShader(GL_FRAGMENT_SHADER, fragSrc);
            GLuint prog = glCreateProgram();
            glAttachShader(prog, vs);
            glAttachShader(prog, fs);
            glLinkProgram(prog);
            GLint ok = 0;
            glGetProgramiv(prog, GL_LINK_STATUS, &ok);
            if (!ok)
            {
                char buf[1024];
                glGetProgramInfoLog(prog, sizeof(buf), nullptr, buf);
                std::cerr << "[cith-ps2-gl] " << label << " link error: " << buf << std::endl;
            }
            glDeleteShader(fs);
            return prog;
        }

        void ensureGlInitialized()
        {
            if (m_glReady)
                return;
            m_glReady = true;

            GLuint vs = compileShader(GL_VERTEX_SHADER, kVertShaderSrc);
            m_prog = linkProgramWithVert(vs, kFragShaderSrc, "main");
            m_worldTextProg = linkProgramWithVert(vs, kWorldTextFragSrc, "world_text");
            m_stockSpriteProg = linkProgramWithVert(vs, kStockSpriteFragSrc, "stock_sprite");
            m_rescueProg = linkProgramWithVert(vs, kRescueFragSrc, "rescue");
            m_uiProg = linkProgramWithVert(vs, kUiOverlayFragSrc, "ui_overlay");
            glDeleteShader(vs);

            GLuint nativeVs = compileShader(GL_VERTEX_SHADER, kNativeVu1VertShaderSrc);
            m_nativeVu1Prog = linkProgramWithVert(nativeVs, kFragShaderSrc, "native_vu1");
            glDeleteShader(nativeVs);

            GLuint presentVs = compileShader(GL_VERTEX_SHADER, kPresentVertSrc);
            m_presentProg = linkProgramWithVert(presentVs, kPresentFragSrc, "present");
            glDeleteShader(presentVs);

            GLuint vramBlitVs = compileShader(GL_VERTEX_SHADER, kVramBlitVertSrc);
            m_vramBlitProg = linkProgramWithVert(vramBlitVs, kVramBlitFragSrc, "vram_blit");
            m_movieProg = linkProgramWithVert(vramBlitVs, kMovieYuvFragSrc, "movie_yuv");
            glDeleteShader(vramBlitVs);
            m_uMovieDstRect = glGetUniformLocation(m_movieProg, "u_dstRect");
            m_uMovieSrcRect = glGetUniformLocation(m_movieProg, "u_srcRect");
            glUseProgram(m_movieProg);
            glUniform1i(glGetUniformLocation(m_movieProg, "u_texY"), 0);
            glUniform1i(glGetUniformLocation(m_movieProg, "u_texU"), 1);
            glUniform1i(glGetUniformLocation(m_movieProg, "u_texV"), 2);
            glUseProgram(0);
            glGenTextures(3, m_movieTex);
            for (GLuint tex : m_movieTex)
            {
                glBindTexture(GL_TEXTURE_2D, tex);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            }
            glBindTexture(GL_TEXTURE_2D, 0);
            m_uVramBlitTex = glGetUniformLocation(m_vramBlitProg, "u_tex");
            m_uVramBlitDstRect = glGetUniformLocation(m_vramBlitProg, "u_dstRect");
            m_uVramBlitSrcRect = glGetUniformLocation(m_vramBlitProg, "u_srcRect");
            m_uVramBlitInvTexSize = glGetUniformLocation(m_vramBlitProg, "u_invTexSize");

            auto loadDrawLocs = [](GLuint prog, DrawProgLocs &L)
            {
                L.tex = glGetUniformLocation(prog, "u_tex");
                L.tme = glGetUniformLocation(prog, "u_tme");
                L.isFboTex = glGetUniformLocation(prog, "u_isFboTex");
                L.fst = glGetUniformLocation(prog, "u_fst");
                L.tfx = glGetUniformLocation(prog, "u_tfx");
                L.tcc = glGetUniformLocation(prog, "u_tcc");
                L.linear = glGetUniformLocation(prog, "u_linear");
                L.texSize = glGetUniformLocation(prog, "u_texSize");
                L.wrapMode = glGetUniformLocation(prog, "u_wrapMode");
                L.region = glGetUniformLocation(prog, "u_region");
                L.fge = glGetUniformLocation(prog, "u_fge");
                L.fogColor = glGetUniformLocation(prog, "u_fogColor");
                L.ate = glGetUniformLocation(prog, "u_ate");
                L.atst = glGetUniformLocation(prog, "u_atst");
                L.aref = glGetUniformLocation(prog, "u_aref");
                L.alphaInvert = glGetUniformLocation(prog, "u_alphaInvert");
                L.fba = glGetUniformLocation(prog, "u_fba");
                L.rgbPremulMode = glGetUniformLocation(prog, "u_rgbPremulMode");
                L.fixFactor = glGetUniformLocation(prog, "u_fixFactor");
                L.pabe = glGetUniformLocation(prog, "u_pabe");
                L.hasCoat = glGetUniformLocation(prog, "u_hasCoat");
                L.invPartToScreen = glGetUniformLocation(prog, "u_invPartToScreen");
                L.gsUnpack = glGetUniformLocation(prog, "u_gsUnpack");
                L.coatPalette = glGetUniformLocation(prog, "u_coatPalette");
                L.coatMask = glGetUniformLocation(prog, "u_coatMask");
                L.coatTime = glGetUniformLocation(prog, "u_coatTime");
                L.coatHeight = glGetUniformLocation(prog, "u_coatHeight");
                L.coatEye = glGetUniformLocation(prog, "u_coatEye");
                L.avatarOpacity = glGetUniformLocation(prog, "u_avatarOpacity");
                L.vu1Matrix = glGetUniformLocation(prog, "u_vu1Matrix");
                L.vu1Screen = glGetUniformLocation(prog, "u_vu1Screen");
            };
            loadDrawLocs(m_prog, m_mainLocs);
            loadDrawLocs(m_nativeVu1Prog, m_nativeLocs);

            m_uTex = m_mainLocs.tex;
            m_uTme = m_mainLocs.tme;
            m_uIsFboTex = m_mainLocs.isFboTex;
            m_uFst = m_mainLocs.fst;
            m_uTfx = m_mainLocs.tfx;
            m_uTcc = m_mainLocs.tcc;
            m_uLinear = m_mainLocs.linear;
            m_uTexSize = m_mainLocs.texSize;
            m_uWrapMode = m_mainLocs.wrapMode;
            m_uRegion = m_mainLocs.region;
            m_uFge = m_mainLocs.fge;
            m_uFogColor = m_mainLocs.fogColor;
            m_uAte = m_mainLocs.ate;
            m_uAtst = m_mainLocs.atst;
            m_uAref = m_mainLocs.aref;
            m_uAlphaInvert = m_mainLocs.alphaInvert;
            m_uFba = m_mainLocs.fba;
            m_uRgbPremulMode = m_mainLocs.rgbPremulMode;
            m_uFixFactor = m_mainLocs.fixFactor;
            m_uPabe = m_mainLocs.pabe;
            m_uHasCoat = m_mainLocs.hasCoat;
            m_uInvPartToScreen = m_mainLocs.invPartToScreen;
            m_uGsUnpack = m_mainLocs.gsUnpack;
            m_uCoatPalette = m_mainLocs.coatPalette;
            m_uCoatMask = m_mainLocs.coatMask;
            m_uCoatTime = m_mainLocs.coatTime;
            m_uCoatHeight = m_mainLocs.coatHeight;
            m_uCoatEye = m_mainLocs.coatEye;
            m_uAvatarOpacity = m_mainLocs.avatarOpacity;

            m_uWorldTextTex = glGetUniformLocation(m_worldTextProg, "u_tex");
            m_uWorldTextHasCoat = glGetUniformLocation(m_worldTextProg, "u_hasCoat");
            m_uStockSpriteTex = glGetUniformLocation(m_stockSpriteProg, "u_tex");
            m_uStockSpriteHasCoat = glGetUniformLocation(m_stockSpriteProg, "u_hasCoat");
            m_uRescueTime = glGetUniformLocation(m_rescueProg, "u_rescueTime");
            m_uRescueHasCoat = glGetUniformLocation(m_rescueProg, "u_hasCoat");
            m_uUiTex = glGetUniformLocation(m_uiProg, "u_tex");
            m_uUiTextured = glGetUniformLocation(m_uiProg, "u_uiTextured");
            m_uUiHasCoat = glGetUniformLocation(m_uiProg, "u_hasCoat");
            m_uPresentTex = glGetUniformLocation(m_presentProg, "u_tex");
            m_uPresentUvRect = glGetUniformLocation(m_presentProg, "u_uvRect");
            m_uPresentTexelStep = glGetUniformLocation(m_presentProg, "u_texelStep");

            glGenVertexArrays(1, &m_presentVao);
            glGenVertexArrays(1, &m_vao);
            glGenBuffers(1, &m_vbo);
            glBindVertexArray(m_vao);
            glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(GlVertex), reinterpret_cast<const void *>(offsetof(GlVertex, x)));
            glEnableVertexAttribArray(1);
            glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(GlVertex), reinterpret_cast<const void *>(offsetof(GlVertex, s)));
            glEnableVertexAttribArray(2);
            glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(GlVertex), reinterpret_cast<const void *>(offsetof(GlVertex, r)));
            glEnableVertexAttribArray(3);
            glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, sizeof(GlVertex), reinterpret_cast<const void *>(offsetof(GlVertex, fog)));
            glBindVertexArray(0);

            glGenVertexArrays(1, &m_nativeVu1Vao);
            glGenBuffers(1, &m_nativeVu1Vbo);
            glBindVertexArray(m_nativeVu1Vao);
            glBindBuffer(GL_ARRAY_BUFFER, m_nativeVu1Vbo);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(CithPs2NativeVu1Vert), reinterpret_cast<const void *>(offsetof(CithPs2NativeVu1Vert, px)));
            glEnableVertexAttribArray(1);
            glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(CithPs2NativeVu1Vert), reinterpret_cast<const void *>(offsetof(CithPs2NativeVu1Vert, u)));
            glEnableVertexAttribArray(2);
            glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(CithPs2NativeVu1Vert), reinterpret_cast<const void *>(offsetof(CithPs2NativeVu1Vert, r)));
            glBindVertexArray(0);

            glGenFramebuffers(1, &m_readFbo);
            glGenFramebuffers(1, &m_msaaResolveReadFbo);
            glGenFramebuffers(1, &m_resolveWriteFbo);
            // Native-resolution staging for framebuffer uploads; each upload keeps its GS position.
            // A small ring, so a new frame's strips never overwrite a texture that an earlier,
            // still queued draw reads (Apple's GL-on-Metal stalls in finishResource otherwise).
            glGenTextures(static_cast<GLsizei>(kVramBlitRing), m_vramBlitTex);
            for (GLuint tex : m_vramBlitTex)
            {
                glBindTexture(GL_TEXTURE_2D, tex);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kHostFrameWidth, kHostFrameHeight, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            }
            glBindTexture(GL_TEXTURE_2D, 0);
            glGetIntegerv(GL_MAX_TEXTURE_SIZE, &m_maxTexSize);
            if (m_maxTexSize < 2048)
                m_maxTexSize = 2048;
            GLint maxSamples = 1;
            glGetIntegerv(GL_MAX_SAMPLES, &maxSamples);
            m_msaaSamples.store((maxSamples >= 4) ? 4 : (maxSamples >= 2 ? 2 : 0), std::memory_order_relaxed);
            while (glGetError() != GL_NO_ERROR) {}
            GLfloat maxAniso = 1.0f;
            glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &maxAniso);
            if (glGetError() != GL_NO_ERROR)
                maxAniso = 1.0f;
            m_maxAniso = std::clamp(maxAniso, 1.0f, 16.0f);
            syncRenderResolution();
        }

        void syncRenderResolution()
        {
            const int wantW = std::clamp(g_desiredRenderW.load(std::memory_order_relaxed), 640, m_maxTexSize);
            const int wantH = std::clamp(g_desiredRenderH.load(std::memory_order_relaxed), 448, m_maxTexSize);
            if (wantW == m_appliedRenderW && wantH == m_appliedRenderH && m_internalW > 0u)
                return;

            for (auto &kv : m_fboByPair)
                glDeleteFramebuffers(1, &kv.second);
            m_fboByPair.clear();
            for (auto &kv : m_colorTexByFbp)
                glDeleteTextures(1, &kv.second);
            m_colorTexByFbp.clear();
            for (auto &kv : m_depthRbByZbp)
                glDeleteRenderbuffers(1, &kv.second);
            m_depthRbByZbp.clear();
            for (auto &kv : m_msaaFboByPair)
                glDeleteFramebuffers(1, &kv.second);
            m_msaaFboByPair.clear();
            for (auto &kv : m_msaaColorRbByFbp)
                glDeleteRenderbuffers(1, &kv.second);
            m_msaaColorRbByFbp.clear();
            for (auto &kv : m_msaaDepthRbByZbp)
                glDeleteRenderbuffers(1, &kv.second);
            m_msaaDepthRbByZbp.clear();
            m_msaaDirtyByFbp.fill(false);
            m_texNewerThanMsaaByFbp.fill(false);
            m_latchedColorTex = 0u;
            m_latchedTexW = 0u;
            m_latchedTexH = 0u;

            m_appliedRenderW = wantW;
            m_appliedRenderH = wantH;
            m_scaleX = static_cast<double>(wantW) / static_cast<double>(kHostFrameWidth);
            m_scaleY = static_cast<double>(wantH) / static_cast<double>(kDefaultDisplayHeight);
            m_internalW.store(static_cast<uint32_t>(std::clamp(wantW, 640, m_maxTexSize)), std::memory_order_relaxed);
            const int scaledFullH = static_cast<int>(std::ceil(static_cast<double>(kHostFrameHeight) * m_scaleY));
            const uint32_t clampedH = static_cast<uint32_t>(std::clamp(scaledFullH, 512, m_maxTexSize));
            m_internalH.store(clampedH, std::memory_order_relaxed);
            m_scaleY = static_cast<double>(clampedH) / static_cast<double>(kHostFrameHeight);
        }

        void applyScaledScissor(uint32_t sx0, uint32_t sy0, uint32_t sx1, uint32_t sy1) const
        {
            if (sx1 < sx0 || sy1 < sy0)
            {
                glScissor(0, 0, 0, 0);
                return;
            }
            const GLint x0 = std::clamp<GLint>(static_cast<GLint>(std::floor(static_cast<double>(sx0) * m_scaleX)),
                                               0, static_cast<GLint>(m_internalW));
            const GLint y0 = std::clamp<GLint>(static_cast<GLint>(std::floor(static_cast<double>(sy0) * m_scaleY)),
                                               0, static_cast<GLint>(m_internalH));
            const GLint x1 = std::clamp<GLint>(static_cast<GLint>(std::ceil(static_cast<double>(sx1 + 1u) * m_scaleX)),
                                               x0, static_cast<GLint>(m_internalW));
            const GLint y1 = std::clamp<GLint>(static_cast<GLint>(std::ceil(static_cast<double>(sy1 + 1u) * m_scaleY)),
                                               y0, static_cast<GLint>(m_internalH));
            glScissor(x0, y0, x1 - x0, y1 - y0);
        }

        GLuint getOrCreateColorTex(uint32_t fbp)
        {
            auto it = m_colorTexByFbp.find(fbp);
            if (it != m_colorTexByFbp.end())
                return it->second;
            GLuint tex = 0;
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(m_internalW), static_cast<GLsizei>(m_internalH), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            GLuint tmpFbo = 0;
            glGenFramebuffers(1, &tmpFbo);
            glBindFramebuffer(GL_FRAMEBUFFER, tmpFbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
            glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glDeleteFramebuffers(1, &tmpFbo);
            glEnable(GL_SCISSOR_TEST);
            m_colorTexByFbp[fbp] = tex;
            return tex;
        }

        GLuint getOrCreateDepthRb(uint32_t zbp)
        {
            auto it = m_depthRbByZbp.find(zbp);
            if (it != m_depthRbByZbp.end())
                return it->second;
            GLuint rb = 0;
            glGenRenderbuffers(1, &rb);
            glBindRenderbuffer(GL_RENDERBUFFER, rb);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, static_cast<GLsizei>(m_internalW), static_cast<GLsizei>(m_internalH));
            GLuint tmpFbo = 0;
            glGenFramebuffers(1, &tmpFbo);
            glBindFramebuffer(GL_FRAMEBUFFER, tmpFbo);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb);
            glDisable(GL_SCISSOR_TEST);
            glDepthMask(GL_TRUE);
            glClearDepth(0.0);
            glClear(GL_DEPTH_BUFFER_BIT);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glDeleteFramebuffers(1, &tmpFbo);
            glEnable(GL_SCISSOR_TEST);
            m_depthRbByZbp[zbp] = rb;
            return rb;
        }

        GLuint getOrCreateFbo(uint32_t fbp, uint32_t zbp)
        {
            const uint64_t key = (static_cast<uint64_t>(fbp) << 32u) | zbp;
            auto it = m_fboByPair.find(key);
            if (it != m_fboByPair.end())
                return it->second;
            GLuint colorTex = getOrCreateColorTex(fbp);
            GLuint depthRb = getOrCreateDepthRb(zbp);
            GLuint fbo = 0;
            glGenFramebuffers(1, &fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colorTex, 0);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depthRb);
            m_fboByPair[key] = fbo;
            return fbo;
        }

        GLuint getOrCreateMsaaColorRb(uint32_t fbp)
        {
            fbp &= 0x1FFu;
            auto it = m_msaaColorRbByFbp.find(fbp);
            if (it != m_msaaColorRbByFbp.end())
                return it->second;
            GLuint rb = 0;
            glGenRenderbuffers(1, &rb);
            glBindRenderbuffer(GL_RENDERBUFFER, rb);
            glRenderbufferStorageMultisample(GL_RENDERBUFFER, m_msaaSamples, GL_RGBA8,
                                             static_cast<GLsizei>(m_internalW), static_cast<GLsizei>(m_internalH));
            GLuint tmpFbo = 0;
            glGenFramebuffers(1, &tmpFbo);
            glBindFramebuffer(GL_FRAMEBUFFER, tmpFbo);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
            const GLboolean scissorEnabled = glIsEnabled(GL_SCISSOR_TEST);
            if (scissorEnabled)
                glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glDeleteFramebuffers(1, &tmpFbo);
            if (scissorEnabled)
                glEnable(GL_SCISSOR_TEST);
            m_msaaColorRbByFbp[fbp] = rb;
            return rb;
        }

        GLuint getOrCreateMsaaDepthRb(uint32_t zbp)
        {
            zbp &= 0x1FFu;
            auto it = m_msaaDepthRbByZbp.find(zbp);
            if (it != m_msaaDepthRbByZbp.end())
                return it->second;
            GLuint rb = 0;
            glGenRenderbuffers(1, &rb);
            glBindRenderbuffer(GL_RENDERBUFFER, rb);
            glRenderbufferStorageMultisample(GL_RENDERBUFFER, m_msaaSamples, GL_DEPTH_COMPONENT32F,
                                             static_cast<GLsizei>(m_internalW), static_cast<GLsizei>(m_internalH));
            GLuint tmpFbo = 0;
            glGenFramebuffers(1, &tmpFbo);
            glBindFramebuffer(GL_FRAMEBUFFER, tmpFbo);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb);
            const GLboolean scissorEnabled = glIsEnabled(GL_SCISSOR_TEST);
            if (scissorEnabled)
                glDisable(GL_SCISSOR_TEST);
            glDepthMask(GL_TRUE);
            glClearDepth(0.0);
            glClear(GL_DEPTH_BUFFER_BIT);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glDeleteFramebuffers(1, &tmpFbo);
            if (scissorEnabled)
                glEnable(GL_SCISSOR_TEST);
            m_msaaDepthRbByZbp[zbp] = rb;
            return rb;
        }

        GLuint getOrCreateDrawFbo(uint32_t fbp, uint32_t zbp)
        {
            if (m_msaaSamples < 2)
                return getOrCreateFbo(fbp, zbp);
            const uint64_t key = (static_cast<uint64_t>(fbp) << 32u) | zbp;
            auto it = m_msaaFboByPair.find(key);
            if (it != m_msaaFboByPair.end())
                return it->second;
            GLuint colorRb = getOrCreateMsaaColorRb(fbp);
            GLuint depthRb = getOrCreateMsaaDepthRb(zbp);
            GLuint fbo = 0;
            glGenFramebuffers(1, &fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, colorRb);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depthRb);
            m_msaaFboByPair[key] = fbo;
            return fbo;
        }

        GLuint snapshotColorTex(GLuint colorTex)
        {
            if (m_selfSnapTex == 0u || m_selfSnapW != m_internalW || m_selfSnapH != m_internalH)
            {
                if (m_selfSnapTex == 0u)
                    glGenTextures(1, &m_selfSnapTex);
                glBindTexture(GL_TEXTURE_2D, m_selfSnapTex);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(m_internalW),
                             static_cast<GLsizei>(m_internalH), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                m_selfSnapW = m_internalW;
                m_selfSnapH = m_internalH;
            }
            const GLboolean scissorEnabled = glIsEnabled(GL_SCISSOR_TEST);
            if (scissorEnabled)
                glDisable(GL_SCISSOR_TEST);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, m_msaaResolveReadFbo);
            glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colorTex, 0);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_resolveWriteFbo);
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_selfSnapTex, 0);
            glBlitFramebuffer(0, 0, static_cast<GLint>(m_internalW), static_cast<GLint>(m_internalH),
                              0, 0, static_cast<GLint>(m_internalW), static_cast<GLint>(m_internalH),
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            if (scissorEnabled)
                glEnable(GL_SCISSOR_TEST);
            return m_selfSnapTex;
        }

        bool resolveMsaaColor(uint32_t fbp)
        {
            fbp &= 0x1FFu;
            if (m_msaaSamples < 2 || !m_msaaDirtyByFbp[fbp])
                return false;
            auto rbIt = m_msaaColorRbByFbp.find(fbp);
            if (rbIt == m_msaaColorRbByFbp.end())
            {
                m_msaaDirtyByFbp[fbp] = false;
                return false;
            }
            GLuint colorTex = getOrCreateColorTex(fbp);
            const GLboolean scissorEnabled = glIsEnabled(GL_SCISSOR_TEST);
            if (scissorEnabled)
                glDisable(GL_SCISSOR_TEST);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, m_msaaResolveReadFbo);
            glFramebufferRenderbuffer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rbIt->second);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_resolveWriteFbo);
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colorTex, 0);
            glBlitFramebuffer(0, 0, static_cast<GLint>(m_internalW), static_cast<GLint>(m_internalH),
                              0, 0, static_cast<GLint>(m_internalW), static_cast<GLint>(m_internalH),
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glFramebufferRenderbuffer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, 0);
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            if (scissorEnabled)
                glEnable(GL_SCISSOR_TEST);
            m_msaaDirtyByFbp[fbp] = false;
            m_texNewerThanMsaaByFbp[fbp] = false;
            return true;
        }

        bool syncMsaaFromTex(uint32_t fbp)
        {
            fbp &= 0x1FFu;
            if (m_msaaSamples < 2 || !m_texNewerThanMsaaByFbp[fbp])
                return false;
            auto texIt = m_colorTexByFbp.find(fbp);
            if (texIt == m_colorTexByFbp.end())
            {
                m_texNewerThanMsaaByFbp[fbp] = false;
                return false;
            }
            GLuint msaaRb = getOrCreateMsaaColorRb(fbp);
            const GLboolean scissorEnabled = glIsEnabled(GL_SCISSOR_TEST);
            if (scissorEnabled)
                glDisable(GL_SCISSOR_TEST);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, m_resolveWriteFbo);
            glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texIt->second, 0);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_msaaResolveReadFbo);
            glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, msaaRb);
            glBlitFramebuffer(0, 0, static_cast<GLint>(m_internalW), static_cast<GLint>(m_internalH),
                              0, 0, static_cast<GLint>(m_internalW), static_cast<GLint>(m_internalH),
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
            glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, 0);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            if (scissorEnabled)
                glEnable(GL_SCISSOR_TEST);
            m_texNewerThanMsaaByFbp[fbp] = false;
            return true;
        }

        void prepareDrawFbo(uint32_t fbp, uint32_t zbp, GLuint &boundFbo, GLuint &boundTex, bool &hasPrev)
        {
            const bool synced = syncMsaaFromTex(fbp);
            const size_t prevFboCount = (m_msaaSamples >= 2) ? m_msaaFboByPair.size() : m_fboByPair.size();
            const size_t prevRbCount = (m_msaaSamples >= 2)
                                           ? (m_msaaColorRbByFbp.size() + m_msaaDepthRbByZbp.size())
                                           : (m_colorTexByFbp.size() + m_depthRbByZbp.size());
            GLuint fbo = getOrCreateDrawFbo(fbp, zbp);
            const size_t nowFboCount = (m_msaaSamples >= 2) ? m_msaaFboByPair.size() : m_fboByPair.size();
            const size_t nowRbCount = (m_msaaSamples >= 2)
                                          ? (m_msaaColorRbByFbp.size() + m_msaaDepthRbByZbp.size())
                                          : (m_colorTexByFbp.size() + m_depthRbByZbp.size());
            if (synced || nowFboCount != prevFboCount || nowRbCount != prevRbCount)
            {
                boundFbo = 0u;
                boundTex = 0xFFFFFFFFu;
                hasPrev = false;
            }
            if (fbo != boundFbo)
            {
                glBindFramebuffer(GL_FRAMEBUFFER, fbo);
                boundFbo = fbo;
            }
        }

        void markMsaaDirty(uint32_t fbp)
        {
            if (m_msaaSamples < 2)
                return;
            const uint32_t masked = fbp & 0x1FFu;
            m_msaaDirtyByFbp[masked] = true;
            m_texNewerThanMsaaByFbp[masked] = false;
        }

        void applyBlendState(const GlDrawState &st, int &outPremulMode, float &outFixFactor)
        {
            outPremulMode = 0;
            outFixFactor = 1.0f;
            if (!st.abe)
            {
                glDisable(GL_BLEND);
                return;
            }

            glEnable(GL_BLEND);
            const uint8_t a = static_cast<uint8_t>(st.alphaReg & 3u);
            const uint8_t b = static_cast<uint8_t>((st.alphaReg >> 2u) & 3u);
            const uint8_t c = static_cast<uint8_t>((st.alphaReg >> 4u) & 3u);
            const uint8_t d = static_cast<uint8_t>((st.alphaReg >> 6u) & 3u);
            const uint8_t fix = static_cast<uint8_t>((st.alphaReg >> 32u) & 0xFFu);
            const float fixF = static_cast<float>(fix) / 128.0f;
            outFixFactor = fixF;

            const GLenum cFactor = (c == 0u) ? GL_SRC1_ALPHA : (c == 1u) ? GL_DST_ALPHA : GL_CONSTANT_ALPHA;
            const GLenum invCFactor = (c == 0u) ? GL_ONE_MINUS_SRC1_ALPHA : (c == 1u) ? GL_ONE_MINUS_DST_ALPHA : GL_ONE_MINUS_CONSTANT_ALPHA;
            if (c == 2u)
                glBlendColor(0.0f, 0.0f, 0.0f, std::clamp(fixF, 0.0f, 1.0f));

            GLenum eq = GL_FUNC_ADD;
            GLenum srcF = GL_SRC1_ALPHA;
            GLenum dstF = GL_ONE_MINUS_SRC1_ALPHA;

            if (a == b)
            {
                srcF = (d == 0u) ? GL_ONE : GL_ZERO;
                dstF = (d == 1u) ? GL_ONE : GL_ZERO;
            }
            else if (a == 0u && b == 1u && d == 1u)
            {
                eq = GL_FUNC_ADD; srcF = cFactor; dstF = invCFactor;
            }
            else if (a == 0u && b == 2u && d == 1u)
            {
                eq = GL_FUNC_ADD;
                if (c == 0u) { outPremulMode = 1; srcF = GL_ONE; dstF = GL_ONE; }
                else if (c == 2u) { outPremulMode = 2; srcF = GL_ONE; dstF = GL_ONE; }
                else { srcF = GL_DST_ALPHA; dstF = GL_ONE; }
            }
            else if (a == 2u && b == 0u && d == 1u)
            {
                eq = GL_FUNC_REVERSE_SUBTRACT;
                if (c == 0u) { outPremulMode = 1; srcF = GL_ONE; dstF = GL_ONE; }
                else if (c == 2u) { outPremulMode = 2; srcF = GL_ONE; dstF = GL_ONE; }
                else { srcF = GL_DST_ALPHA; dstF = GL_ONE; }
            }
            else if (a == 0u && b == 2u && d == 2u)
            {
                eq = GL_FUNC_ADD;
                if (c == 0u) { outPremulMode = 1; srcF = GL_ONE; dstF = GL_ZERO; }
                else if (c == 2u) { outPremulMode = 2; srcF = GL_ONE; dstF = GL_ZERO; }
                else { srcF = GL_DST_ALPHA; dstF = GL_ZERO; }
            }
            else if (a == 1u && b == 2u && d == 2u) { eq = GL_FUNC_ADD; srcF = GL_ZERO; dstF = cFactor; }
            else if (a == 1u && b == 2u && d == 0u) { eq = GL_FUNC_ADD; srcF = GL_ONE; dstF = cFactor; }
            else if (a == 1u && b == 0u && d == 0u) { eq = GL_FUNC_ADD; srcF = invCFactor; dstF = cFactor; }
            else if (a == 2u && b == 1u && d == 1u) { eq = GL_FUNC_ADD; srcF = GL_ZERO; dstF = invCFactor; }
            else if (a == 2u && b == 1u && d == 0u) { eq = GL_FUNC_SUBTRACT; srcF = GL_ONE; dstF = cFactor; }
            else if (a == 0u && b == 1u && d == 2u) { eq = GL_FUNC_SUBTRACT; srcF = cFactor; dstF = cFactor; }
            else if (a == 1u && b == 0u && d == 2u) { eq = GL_FUNC_REVERSE_SUBTRACT; srcF = cFactor; dstF = cFactor; }
            else if (a == 0u && b == 2u && d == 0u) { eq = GL_FUNC_ADD; srcF = GL_ONE; dstF = GL_ZERO; }

            glBlendEquationSeparate(eq, GL_FUNC_ADD);
            glBlendFuncSeparate(srcF, dstF, GL_ONE, GL_ZERO);
        }

        void executeGlBatch()
        {
            if (!m_glBatch.texUploads.empty())
            {
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                for (const GlTexUpload &u : m_glBatch.texUploads)
                {
                    GLuint tex = 0;
                    glGenTextures(1, &tex);
                    glBindTexture(GL_TEXTURE_2D, tex);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, u.width, u.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, u.rgba.data());
                    glGenerateMipmap(GL_TEXTURE_2D);
                    if (m_maxAniso > 1.0f)
                        glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, m_maxAniso);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
                    m_glTexByHandle[u.handle] = GlTexObj{tex, 1u, 0u, 0u};
                }
            }

            if (m_glBatch.ops.empty())
            {
                for (uint32_t handle : m_glBatch.texDeletes)
                {
                    auto it = m_glTexByHandle.find(handle);
                    if (it != m_glTexByHandle.end())
                    {
                        glDeleteTextures(1, &it->second.id);
                        m_glTexByHandle.erase(it);
                    }
                }
                return;
            }

            if (!m_glBatch.nativeVerts.empty())
            {
                glBindVertexArray(m_nativeVu1Vao);
                glBindBuffer(GL_ARRAY_BUFFER, m_nativeVu1Vbo);
                glBufferData(GL_ARRAY_BUFFER,
                             static_cast<GLsizeiptr>(m_glBatch.nativeVerts.size() * sizeof(CithPs2NativeVu1Vert)),
                             m_glBatch.nativeVerts.data(),
                             GL_STREAM_DRAW);
            }
            glBindVertexArray(m_vao);
            glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
            if (!m_glBatch.verts.empty())
            {
                glBufferData(GL_ARRAY_BUFFER,
                             static_cast<GLsizeiptr>(m_glBatch.verts.size() * sizeof(GlVertex)),
                             m_glBatch.verts.data(),
                             GL_STREAM_DRAW);
            }

            syncRenderResolution();

            glUseProgram(m_prog);
            glUniform1i(m_uTex, 0);
            glUniform1i(m_uHasCoat, 0);
            glUniform1ui(m_uCoatPalette, 0u);
            glUniform1f(m_uAvatarOpacity, 1.0f);
            glViewport(0, 0, static_cast<GLsizei>(m_internalW), static_cast<GLsizei>(m_internalH));
            glDisable(GL_CULL_FACE);
            glEnable(GL_SCISSOR_TEST);
            glEnable(GL_DEPTH_TEST);
            if (m_msaaSamples >= 2)
                glEnable(GL_MULTISAMPLE);
            else
                glDisable(GL_MULTISAMPLE);
            glActiveTexture(GL_TEXTURE0);

            GLuint boundProg = m_prog;
            GLuint boundVao = m_vao;
            GLuint boundFbo = 0u;
            GLuint boundTex = 0xFFFFFFFFu;
            bool hasPrev = false;
            GlDrawState prev{};
            int prevPremul = -1;
            float prevFix = -1.0f;
            int prevIsFboTex = -1;
            uint32_t prevCatMatSlot = 0u;

            for (size_t opIndex = 0; opIndex < m_glBatch.ops.size(); ++opIndex)
            {
                const GlOp &op = m_glBatch.ops[opIndex];
                if (op.kind == GlOp::Kind::DumpReadback)
                {
                    std::vector<uint32_t> fbps;
                    for (const auto &kv : m_colorTexByFbp)
                        fbps.push_back(kv.first);
                    for (const auto &kv : m_msaaColorRbByFbp)
                        fbps.push_back(kv.first);
                    std::sort(fbps.begin(), fbps.end());
                    fbps.erase(std::unique(fbps.begin(), fbps.end()), fbps.end());
                    for (uint32_t fbp : fbps)
                    {
                        char name[48];
                        std::snprintf(name, sizeof(name), "final_fbp%03X.png", fbp);
                        dumpQueueImage(name, fbp);
                    }
                    dumpFlushImagesAsync();
                    boundFbo = 0u;
                    boundTex = 0xFFFFFFFFu;
                    hasPrev = false;
                    continue;
                }

                if (op.kind == GlOp::Kind::BlitVramToFb)
                {
                    // FMV frames arrive as a run of back-to-back uploads into one framebuffer
                    // (16 px wide strips or 16x16 macroblocks). Handle the whole run at once.
                    size_t runEnd = opIndex + 1u;
                    while (runEnd < m_glBatch.ops.size() &&
                           m_glBatch.ops[runEnd].kind == GlOp::Kind::BlitVramToFb &&
                           m_glBatch.ops[runEnd].state.fbp == op.state.fbp)
                        ++runEnd;

                    GLuint colorTex = 0u;
                    for (size_t i = opIndex; i < runEnd; ++i)
                    {
                        const GlOp &blit = m_glBatch.ops[i];
                        const bool partialUpload = (blit.blitX != 0u || blit.blitY != 0u ||
                                                    blit.blitW < kHostFrameWidth || blit.blitH < kHostFrameHeight);
                        if (partialUpload && resolveMsaaColor(blit.state.fbp))
                        {
                            boundFbo = 0u;
                            boundTex = 0xFFFFFFFFu;
                            hasPrev = false;
                        }
                        const size_t prevTexCount = m_colorTexByFbp.size();
                        colorTex = getOrCreateColorTex(blit.state.fbp);
                        if (m_colorTexByFbp.size() != prevTexCount)
                        {
                            boundFbo = 0u;
                            boundTex = 0xFFFFFFFFu;
                            hasPrev = false;
                        }
                    }

                    const bool native = (m_internalW == kHostFrameWidth && m_internalH == kHostFrameHeight);
                    const GLuint uploadTex = native ? colorTex : m_vramBlitTex[m_vramBlitRingPos];
                    if (!native)
                        m_vramBlitRingPos = (m_vramBlitRingPos + 1u) % kVramBlitRing;
                    glBindTexture(GL_TEXTURE_2D, uploadTex);
                    boundTex = uploadTex;
                    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                    uint32_t bx0 = kHostFrameWidth, by0 = kHostFrameHeight, bx1 = 0u, by1 = 0u;
                    uint64_t runArea = 0u;
                    for (size_t i = opIndex; i < runEnd; ++i)
                    {
                        const GlOp &blit = m_glBatch.ops[i];
                        glTexSubImage2D(GL_TEXTURE_2D, 0,
                                        static_cast<GLint>(blit.blitX), static_cast<GLint>(blit.blitY),
                                        static_cast<GLsizei>(blit.blitW), static_cast<GLsizei>(blit.blitH),
                                        GL_RGBA, GL_UNSIGNED_BYTE,
                                        m_glBatch.blitPixels.data() + blit.blitDataOffset);
                        bx0 = std::min(bx0, blit.blitX);
                        by0 = std::min(by0, blit.blitY);
                        bx1 = std::max(bx1, blit.blitX + blit.blitW);
                        by1 = std::max(by1, blit.blitY + blit.blitH);
                        runArea += static_cast<uint64_t>(blit.blitW) * blit.blitH;
                    }

                    if (!native)
                    {
                        // The run tiles its bounding box exactly (no overlap, no hole): one draw
                        // filters across the strip seams like a single full-frame upload would.
                        // Otherwise draw each upload clamped to its own rectangle.
                        bool tiled = (runEnd - opIndex) > 1u && (runEnd - opIndex) <= 4096u &&
                                     runArea == static_cast<uint64_t>(bx1 - bx0) * (by1 - by0);
                        for (size_t i = opIndex; tiled && i < runEnd; ++i)
                        {
                            const GlOp &a = m_glBatch.ops[i];
                            for (size_t j = i + 1u; j < runEnd; ++j)
                            {
                                const GlOp &b = m_glBatch.ops[j];
                                if (a.blitX < b.blitX + b.blitW && b.blitX < a.blitX + a.blitW &&
                                    a.blitY < b.blitY + b.blitH && b.blitY < a.blitY + a.blitH)
                                {
                                    tiled = false;
                                    break;
                                }
                            }
                        }

                        glDisable(GL_SCISSOR_TEST);
                        glDisable(GL_DEPTH_TEST);
                        glDisable(GL_BLEND);
                        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                        glBindFramebuffer(GL_FRAMEBUFFER, m_readFbo);
                        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colorTex, 0);
                        glViewport(0, 0, static_cast<GLsizei>(m_internalW), static_cast<GLsizei>(m_internalH));
                        glUseProgram(m_vramBlitProg);
                        boundProg = m_vramBlitProg;
                        glUniform1i(m_uVramBlitTex, 0);
                        glUniform2f(m_uVramBlitInvTexSize, 1.0f / static_cast<float>(kHostFrameWidth),
                                    1.0f / static_cast<float>(kHostFrameHeight));
                        glBindVertexArray(m_presentVao);
                        const float ndcX = 2.0f * static_cast<float>(m_scaleX) / static_cast<float>(m_internalW);
                        const float ndcY = 2.0f * static_cast<float>(m_scaleY) / static_cast<float>(m_internalH);
                        auto drawRect = [&](uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
                            glUniform4f(m_uVramBlitSrcRect, static_cast<float>(x0), static_cast<float>(y0),
                                        static_cast<float>(x1), static_cast<float>(y1));
                            glUniform4f(m_uVramBlitDstRect,
                                        static_cast<float>(x0) * ndcX - 1.0f, static_cast<float>(y0) * ndcY - 1.0f,
                                        static_cast<float>(x1) * ndcX - 1.0f, static_cast<float>(y1) * ndcY - 1.0f);
                            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
                        };
                        if (tiled)
                        {
                            drawRect(bx0, by0, bx1, by1);
                        }
                        else
                        {
                            for (size_t i = opIndex; i < runEnd; ++i)
                            {
                                const GlOp &blit = m_glBatch.ops[i];
                                drawRect(blit.blitX, blit.blitY, blit.blitX + blit.blitW, blit.blitY + blit.blitH);
                            }
                        }
                        glBindVertexArray(m_vao);
                        glBindFramebuffer(GL_FRAMEBUFFER, 0);
                        boundFbo = 0u;
                        glEnable(GL_SCISSOR_TEST);
                        glEnable(GL_DEPTH_TEST);
                        hasPrev = false;
                    }
                    const uint32_t maskedFbp = op.state.fbp & 0x1FFu;
                    m_msaaDirtyByFbp[maskedFbp] = false;
                    m_texNewerThanMsaaByFbp[maskedFbp] = (m_msaaSamples >= 2);
                    opIndex = runEnd - 1u;
                    continue;
                }

                if (op.kind == GlOp::Kind::MovieYuv)
                {
                    // Native movie picture: written straight into the target's colour texture like an
                    // FMV framebuffer upload (the picture covers only part of the 640x512 target).
                    if (resolveMsaaColor(op.state.fbp))
                    {
                        boundFbo = 0u;
                        boundTex = 0xFFFFFFFFu;
                        hasPrev = false;
                    }
                    const size_t prevTexCount = m_colorTexByFbp.size();
                    const GLuint colorTex = getOrCreateColorTex(op.state.fbp);
                    if (m_colorTexByFbp.size() != prevTexCount)
                    {
                        boundFbo = 0u;
                        boundTex = 0xFFFFFFFFu;
                        hasPrev = false;
                    }
                    const int w = static_cast<int>(op.blitW);
                    const int h = static_cast<int>(op.blitH);
                    const size_t ySize = static_cast<size_t>(w) * h;
                    const size_t cSize = static_cast<size_t>(w / 2) * (h / 2);
                    if (op.movieUpload && op.blitDataOffset + ySize + 2u * cSize <= m_glBatch.blitPixels.size())
                    {
                        const uint8_t *planes[3] = {
                            m_glBatch.blitPixels.data() + op.blitDataOffset,
                            m_glBatch.blitPixels.data() + op.blitDataOffset + ySize,
                            m_glBatch.blitPixels.data() + op.blitDataOffset + ySize + cSize};
                        const bool resize = (w != m_movieTexW || h != m_movieTexH);
                        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                        for (int p = 0; p < 3; ++p)
                        {
                            const int pw = p == 0 ? w : w / 2;
                            const int ph = p == 0 ? h : h / 2;
                            glBindTexture(GL_TEXTURE_2D, m_movieTex[p]);
                            if (resize)
                                glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, pw, ph, 0, GL_RED, GL_UNSIGNED_BYTE, planes[p]);
                            else
                                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, pw, ph, GL_RED, GL_UNSIGNED_BYTE, planes[p]);
                        }
                        m_movieTexW = w;
                        m_movieTexH = h;
                    }
                    if (m_movieTexW == w && m_movieTexH == h)
                    {
                        glDisable(GL_SCISSOR_TEST);
                        glDisable(GL_DEPTH_TEST);
                        glDisable(GL_BLEND);
                        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                        glBindFramebuffer(GL_FRAMEBUFFER, m_readFbo);
                        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colorTex, 0);
                        glViewport(0, 0, static_cast<GLsizei>(m_internalW), static_cast<GLsizei>(m_internalH));
                        glUseProgram(m_movieProg);
                        boundProg = m_movieProg;
                        for (int p = 0; p < 3; ++p)
                        {
                            glActiveTexture(GL_TEXTURE0 + p);
                            glBindTexture(GL_TEXTURE_2D, m_movieTex[p]);
                        }
                        const float ndcX = 2.0f * static_cast<float>(m_scaleX) / static_cast<float>(m_internalW);
                        const float ndcY = 2.0f * static_cast<float>(m_scaleY) / static_cast<float>(m_internalH);
                        const float x0 = static_cast<float>(op.blitX);
                        const float y0 = static_cast<float>(op.blitY);
                        const float x1 = std::min(x0 + static_cast<float>(w), static_cast<float>(kHostFrameWidth));
                        const float y1 = std::min(y0 + static_cast<float>(h), static_cast<float>(kHostFrameHeight));
                        glUniform4f(m_uMovieSrcRect, 0.0f, 0.0f, (x1 - x0) / static_cast<float>(w),
                                    (y1 - y0) / static_cast<float>(h));
                        glUniform4f(m_uMovieDstRect, x0 * ndcX - 1.0f, y0 * ndcY - 1.0f, x1 * ndcX - 1.0f,
                                    y1 * ndcY - 1.0f);
                        glBindVertexArray(m_presentVao);
                        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
                        for (int p = 2; p >= 0; --p)
                        {
                            glActiveTexture(GL_TEXTURE0 + p);
                            glBindTexture(GL_TEXTURE_2D, 0);
                        }
                        glBindVertexArray(m_vao);
                        glBindFramebuffer(GL_FRAMEBUFFER, 0);
                        glEnable(GL_SCISSOR_TEST);
                        glEnable(GL_DEPTH_TEST);
                        const uint32_t maskedFbp = op.state.fbp & 0x1FFu;
                        m_msaaDirtyByFbp[maskedFbp] = false;
                        m_texNewerThanMsaaByFbp[maskedFbp] = (m_msaaSamples >= 2);
                    }
                    boundFbo = 0u;
                    boundTex = 0xFFFFFFFFu;
                    hasPrev = false;
                    continue;
                }

                if (op.kind == GlOp::Kind::ClearFb)
                {
                    prepareDrawFbo(op.state.fbp, op.state.zbp, boundFbo, boundTex, hasPrev);
                    applyScaledScissor(op.state.sx0, op.state.sy0, op.state.sx1, op.state.sy1);
                    const bool maskR = (op.state.fbmsk & 0x000000FFu) != 0x000000FFu;
                    const bool maskG = (op.state.fbmsk & 0x0000FF00u) != 0x0000FF00u;
                    const bool maskB = (op.state.fbmsk & 0x00FF0000u) != 0x00FF0000u;
                    const bool maskA = (op.state.fpsm != GS_PSM_CT24) && ((op.state.fbmsk & 0xFF000000u) != 0xFF000000u);
                    glColorMask(maskR, maskG, maskB, maskA);
                    glClearColor((op.clearRgba & 0xFFu) / 255.0f,
                                 ((op.clearRgba >> 8u) & 0xFFu) / 255.0f,
                                 ((op.clearRgba >> 16u) & 0xFFu) / 255.0f,
                                 ((op.clearRgba >> 24u) & 0xFFu) / 255.0f);
                    if (op.clearDepth)
                    {
                        glDepthMask(GL_TRUE);
                        glClearDepth(0.0);
                        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
                    }
                    else
                    {
                        glClear(GL_COLOR_BUFFER_BIT);
                    }
                    markMsaaDirty(op.state.fbp);
                    hasPrev = false;
                    continue;
                }

                if (op.kind == GlOp::Kind::MenuQuads2D || op.kind == GlOp::Kind::CompositePreview2D)
                {
                    GLuint previewTex = 0u;
                    if (op.kind == GlOp::Kind::CompositePreview2D)
                    {
                        if (resolveMsaaColor(kPreviewFbp))
                        {
                            boundFbo = 0u;
                            boundTex = 0xFFFFFFFFu;
                            hasPrev = false;
                        }
                        const size_t prevTexCount = m_colorTexByFbp.size();
                        previewTex = getOrCreateColorTex(kPreviewFbp);
                        if (m_colorTexByFbp.size() != prevTexCount)
                        {
                            boundFbo = 0u;
                            boundTex = 0xFFFFFFFFu;
                            hasPrev = false;
                        }
                    }
                    prepareDrawFbo(op.state.fbp, op.state.zbp, boundFbo, boundTex, hasPrev);
                    applyScaledScissor(0u, 0u, 639u, 511u);
                    glDepthFunc(GL_ALWAYS);
                    glDepthMask(GL_FALSE);
                    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
                    glEnable(GL_BLEND);
                    glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
                    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
                    if (boundProg != m_uiProg)
                    {
                        glUseProgram(m_uiProg);
                        boundProg = m_uiProg;
                        glUniform1i(m_uUiTex, 0);
                        glUniform1i(m_uUiHasCoat, 0);
                    }
                    if (op.kind == GlOp::Kind::CompositePreview2D)
                    {
                        glUniform1i(m_uUiTextured, 1);
                        glBindTexture(GL_TEXTURE_2D, previewTex);
                        boundTex = previewTex;
                    }
                    else
                    {
                        glUniform1i(m_uUiTextured, 0);
                    }
                    if (boundVao != m_vao)
                    {
                        glBindVertexArray(m_vao);
                        boundVao = m_vao;
                    }
                    glDrawArrays(GL_TRIANGLES, static_cast<GLint>(op.firstVertex), static_cast<GLsizei>(op.vertexCount));
                    markMsaaDirty(op.state.fbp);
                    hasPrev = false;
                    continue;
                }

                if (op.kind == GlOp::Kind::CustomSprite3D)
                {
                    prepareDrawFbo(op.state.fbp, op.state.zbp, boundFbo, boundTex, hasPrev);
                    applyScaledScissor(0u, 0u, 639u, 511u);
                    glDepthFunc(op.spriteOverlay ? GL_ALWAYS : GL_GEQUAL);
                    glDepthMask(GL_FALSE);
                    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
                    glEnable(GL_BLEND);

                    auto bindLinearSpriteTex = [&](bool clampEdges) {
                        auto it = m_glTexByHandle.find(op.state.texHandle);
                        if (it == m_glTexByHandle.end())
                            return;
                        const GLuint glTex = it->second.id;
                        if (glTex != boundTex)
                        {
                            glBindTexture(GL_TEXTURE_2D, glTex);
                            boundTex = glTex;
                        }
                        if (it->second.linear != 1u)
                        {
                            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                            it->second.linear = 1u;
                        }
                        if (clampEdges)
                        {
                            if (it->second.wrapU != 1u)
                            {
                                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                                it->second.wrapU = 1u;
                            }
                            if (it->second.wrapV != 1u)
                            {
                                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                                it->second.wrapV = 1u;
                            }
                        }
                    };

                    if (op.spriteShader == CithPs2SpriteShader::Rescue)
                    {
                        if (boundProg != m_rescueProg)
                        {
                            glUseProgram(m_rescueProg);
                            boundProg = m_rescueProg;
                            glUniform1i(m_uRescueHasCoat, 0);
                        }
                        glUniform1f(m_uRescueTime, op.rescueTime);
                        glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
                        glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
                    }
                    else if (op.spriteShader == CithPs2SpriteShader::Stock)
                    {
                        if (boundProg != m_stockSpriteProg)
                        {
                            glUseProgram(m_stockSpriteProg);
                            boundProg = m_stockSpriteProg;
                            glUniform1i(m_uStockSpriteTex, 0);
                            glUniform1i(m_uStockSpriteHasCoat, 0);
                        }
                        bindLinearSpriteTex(true);
                        glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
                        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
                    }
                    else
                    {
                        if (boundProg != m_worldTextProg)
                        {
                            glUseProgram(m_worldTextProg);
                            boundProg = m_worldTextProg;
                            glUniform1i(m_uWorldTextTex, 0);
                            glUniform1i(m_uWorldTextHasCoat, 0);
                        }
                        bindLinearSpriteTex(false);
                        glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
                        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
                    }
                    if (boundVao != m_vao)
                    {
                        glBindVertexArray(m_vao);
                        boundVao = m_vao;
                    }
                    glDrawArrays(GL_TRIANGLES, static_cast<GLint>(op.firstVertex), static_cast<GLsizei>(op.vertexCount));
                    markMsaaDirty(op.state.fbp);
                    hasPrev = false;
                    continue;
                }

                const bool isNative = (op.kind == GlOp::Kind::NativeVu1Draw);
                const GLuint wantProg = isNative ? m_nativeVu1Prog : m_prog;
                const GLuint wantVao = isNative ? m_nativeVu1Vao : m_vao;
                const DrawProgLocs &L = isNative ? m_nativeLocs : m_mainLocs;
                GLenum primMode = GL_TRIANGLES;

                if (boundProg != wantProg || boundVao != wantVao)
                {
                    glUseProgram(wantProg);
                    boundProg = wantProg;
                    glBindVertexArray(wantVao);
                    boundVao = wantVao;
                    glUniform1i(L.tex, 0);
                    prevPremul = -1;
                    prevFix = -1.0f;
                    prevIsFboTex = -1;
                    prevCatMatSlot = 0xFFFFFFFFu;
                    hasPrev = false;
                }

                if (isNative)
                {
                    if (op.nativeDrawSlot >= m_glBatch.nativeDraws.size())
                        continue;
                    const GlNativeVu1DrawParams &np = m_glBatch.nativeDraws[op.nativeDrawSlot];
                    glUniformMatrix4fv(L.vu1Matrix, 1, GL_FALSE, np.mat);
                    glUniform3f(L.vu1Screen, np.ofx, np.ofy, np.invZMax);
                    primMode = static_cast<GLenum>(np.primMode);
                }

                const GlDrawState &st = op.state;
                if (op.dumpSnap)
                {
                    char name[64];
                    std::snprintf(name, sizeof(name), "op%05u_before.png", op.dumpId);
                    dumpQueueImage(name, st.fbp);
                    if (st.tme && (st.texHandle & kFboTexFlag) != 0u)
                    {
                        std::snprintf(name, sizeof(name), "op%05u_src_fbp%03X.png", op.dumpId, st.texHandle & 0x1FFu);
                        dumpQueueImage(name, st.texHandle & 0x1FFu);
                    }
                    boundFbo = 0u;
                    boundTex = 0xFFFFFFFFu;
                    hasPrev = false;
                }
                if (st.tme && (st.texHandle & kFboTexFlag) != 0u)
                {
                    if (resolveMsaaColor(st.texHandle & 0x1FFu))
                    {
                        boundFbo = 0u;
                        boundTex = 0xFFFFFFFFu;
                        hasPrev = false;
                    }
                }
                prepareDrawFbo(st.fbp, st.zbp, boundFbo, boundTex, hasPrev);

                if (!hasPrev || st.sx0 != prev.sx0 || st.sy0 != prev.sy0 || st.sx1 != prev.sx1 || st.sy1 != prev.sy1)
                {
                    applyScaledScissor(st.sx0, st.sy0, st.sx1, st.sy1);
                }

                if (!hasPrev || st.ztst != prev.ztst)
                {
                    GLenum depthFunc = GL_ALWAYS;
                    switch (st.ztst)
                    {
                    case 0: depthFunc = GL_NEVER;   break;
                    case 1: depthFunc = GL_ALWAYS;  break;
                    case 2: depthFunc = GL_GEQUAL;  break;
                    case 3: depthFunc = GL_GREATER; break;
                    }
                    glDepthFunc(depthFunc);
                }

                const bool writeZ = (st.zmask == 0u);
                if (!hasPrev || st.zmask != prev.zmask)
                    glDepthMask(writeZ ? GL_TRUE : GL_FALSE);

                const bool maskR = (st.fbmsk & 0x000000FFu) != 0x000000FFu;
                const bool maskG = (st.fbmsk & 0x0000FF00u) != 0x0000FF00u;
                const bool maskB = (st.fbmsk & 0x00FF0000u) != 0x00FF0000u;
                const bool maskA = (st.fpsm != GS_PSM_CT24) && ((st.fbmsk & 0xFF000000u) != 0xFF000000u);
                if (!hasPrev || st.fbmsk != prev.fbmsk || st.fpsm != prev.fpsm)
                    glColorMask(maskR, maskG, maskB, maskA);

                int premulMode = prevPremul;
                float fixFactor = prevFix;
                float catOpacity = 1.0f;
                if (st.catMatSlot != 0u && st.catMatSlot <= m_glBatch.catMaterials.size())
                {
                    catOpacity = m_glBatch.catMaterials[st.catMatSlot - 1u].mat.opacity;
                }
                const bool fadeOverride = (catOpacity < 0.999f);
                if (fadeOverride)
                {
                    glEnable(GL_BLEND);
                    glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
                    glBlendFuncSeparate(GL_SRC1_ALPHA, GL_ONE_MINUS_SRC1_ALPHA, GL_ZERO, GL_ONE);
                    if (prevPremul != 0)
                    {
                        glUniform1i(L.rgbPremulMode, 0);
                        prevPremul = 0;
                    }
                }
                else if (!hasPrev || prevCatMatSlot != st.catMatSlot || st.abe != prev.abe || (st.abe && st.alphaReg != prev.alphaReg))
                {
                    applyBlendState(st, premulMode, fixFactor);
                    if (premulMode != prevPremul)
                    {
                        glUniform1i(L.rgbPremulMode, premulMode);
                        prevPremul = premulMode;
                    }
                    if (fixFactor != prevFix)
                    {
                        glUniform1f(L.fixFactor, fixFactor);
                        prevFix = fixFactor;
                    }
                }

                if (st.catMatSlot != prevCatMatSlot)
                {
                    prevCatMatSlot = st.catMatSlot;
                    if (st.catMatSlot != 0u && st.catMatSlot <= m_glBatch.catMaterials.size())
                    {
                        const GlCatMaterialParams &cm = m_glBatch.catMaterials[st.catMatSlot - 1u];
                        const bool hasCoat = (cm.mat.palette != 0u && cm.mat.mask != 0u);
                        glUniform1i(L.hasCoat, hasCoat ? 1 : 0);
                        glUniform1ui(L.coatPalette, hasCoat ? cm.mat.palette : 0u);
                        if (hasCoat)
                        {
                            glUniform1ui(L.coatMask, cm.mat.mask);
                            glUniform1f(L.coatTime, cm.mat.time);
                            const float h = (cm.mat.height > 0.0f) ? cm.mat.height : static_cast<float>(m_appliedRenderH > 0 ? m_appliedRenderH : 480);
                            glUniform1f(L.coatHeight, h);
                            glUniform4fv(L.coatEye, 1, cm.mat.eye);
                            glUniformMatrix4fv(L.invPartToScreen, 1, GL_FALSE, cm.mat.invPartToScreen);
                            // VU1_OBJECT runs FTOI4 (z * 16) and emits XYZ2 (0x05, unshifted 32-bit Z),
                            // so a_pos.z * (zMax * 0.0625f) reconstructs exact GS screen Z = cz / cw.
                            if (!isNative)
                                glUniform3f(L.gsUnpack, cm.ofx, cm.ofy, cm.zMax * 0.0625f);
                        }
                        glUniform1f(L.avatarOpacity, cm.mat.opacity);
                    }
                    else
                    {
                        glUniform1i(L.hasCoat, 0);
                        glUniform1ui(L.coatPalette, 0u);
                        glUniform1f(L.avatarOpacity, 1.0f);
                    }
                }

                if (!hasPrev || st.tme != prev.tme)
                    glUniform1i(L.tme, st.tme);

                if (st.tme)
                {
                    GLuint glTex = 0u;
                    GlTexObj *texObj = nullptr;
                    if ((st.texHandle & kFboTexFlag) != 0u)
                    {
                        const size_t prevFboTexCount = m_colorTexByFbp.size();
                        glTex = getOrCreateColorTex(st.texHandle & 0x1FFu);
                        if (m_colorTexByFbp.size() != prevFboTexCount)
                        {
                            glBindFramebuffer(GL_FRAMEBUFFER, boundFbo);
                            boundTex = 0xFFFFFFFFu;
                        }
                        // Without MSAA the target's colour texture is attached to the bound draw FBO; sampling it
                        // would be a feedback loop, so read a snapshot. With MSAA the draw goes to the multisampled
                        // renderbuffer and the resolved texture above already is that snapshot.
                        if ((st.texHandle & kFboSelfFlag) != 0u && m_msaaSamples < 2)
                        {
                            glTex = snapshotColorTex(glTex);
                            glBindFramebuffer(GL_FRAMEBUFFER, boundFbo);
                            boundTex = 0xFFFFFFFFu;
                        }
                    }
                    else
                    {
                        auto it = m_glTexByHandle.find(st.texHandle);
                        if (it != m_glTexByHandle.end())
                        {
                            texObj = &it->second;
                            glTex = texObj->id;
                        }
                    }
                    const int isFboTex = ((st.texHandle & kFboTexFlag) != 0u) ? 1 : 0;
                    if (isFboTex != prevIsFboTex)
                    {
                        glUniform1i(L.isFboTex, isFboTex);
                        prevIsFboTex = isFboTex;
                    }
                    if (glTex != boundTex)
                    {
                        glBindTexture(GL_TEXTURE_2D, glTex);
                        boundTex = glTex;
                    }
                    if (texObj)
                    {
                        const uint8_t wantFilter = !st.linear
                                                       ? 0u
                                                       : ((!st.fst && st.wrapU < 2u && st.wrapV < 2u) ? 2u : 1u);
                        if (texObj->linear != wantFilter)
                        {
                            const GLint minFilter = (wantFilter == 2u)
                                                        ? GL_LINEAR_MIPMAP_LINEAR
                                                        : ((wantFilter == 1u) ? GL_LINEAR : GL_NEAREST);
                            const GLint magFilter = (wantFilter == 0u) ? GL_NEAREST : GL_LINEAR;
                            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minFilter);
                            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, magFilter);
                            texObj->linear = wantFilter;
                        }
                        const uint8_t wu = (st.wrapU == 0u) ? 0u : 1u;
                        const uint8_t wv = (st.wrapV == 0u) ? 0u : 1u;
                        if (texObj->wrapU != wu)
                        {
                            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wu == 0u ? GL_REPEAT : GL_CLAMP_TO_EDGE);
                            texObj->wrapU = wu;
                        }
                        if (texObj->wrapV != wv)
                        {
                            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wv == 0u ? GL_REPEAT : GL_CLAMP_TO_EDGE);
                            texObj->wrapV = wv;
                        }
                    }
                    else if (glTex != 0u)
                    {
                        const GLint filter = st.linear ? GL_LINEAR : GL_NEAREST;
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
                    }

                    if (!hasPrev || !prev.tme || st.fst != prev.fst) glUniform1i(L.fst, st.fst);
                    if (!hasPrev || !prev.tme || st.tfx != prev.tfx) glUniform1i(L.tfx, st.tfx);
                    if (!hasPrev || !prev.tme || st.tcc != prev.tcc) glUniform1i(L.tcc, st.tcc);
                    if (!hasPrev || !prev.tme || st.linear != prev.linear) glUniform1i(L.linear, st.linear);
                    if (!hasPrev || !prev.tme || st.texW != prev.texW || st.texH != prev.texH)
                        glUniform2f(L.texSize, static_cast<float>(st.texW), static_cast<float>(st.texH));
                    if (!hasPrev || !prev.tme || st.wrapU != prev.wrapU || st.wrapV != prev.wrapV)
                        glUniform2i(L.wrapMode, st.wrapU, st.wrapV);
                    if ((st.wrapU >= 2u || st.wrapV >= 2u) &&
                        (!hasPrev || !prev.tme || st.minU != prev.minU || st.maxU != prev.maxU || st.minV != prev.minV || st.maxV != prev.maxV))
                        glUniform4i(L.region, st.minU, st.maxU, st.minV, st.maxV);
                }

                if (!hasPrev || st.fge != prev.fge)
                    glUniform1i(L.fge, st.fge);
                if (st.fge && (!hasPrev || !prev.fge || st.fogR != prev.fogR || st.fogG != prev.fogG || st.fogB != prev.fogB))
                    glUniform3f(L.fogColor, st.fogR / 255.0f, st.fogG / 255.0f, st.fogB / 255.0f);

                if (!hasPrev || st.ate != prev.ate) glUniform1i(L.ate, st.ate);
                if (st.ate)
                {
                    if (!hasPrev || !prev.ate || st.atst != prev.atst) glUniform1i(L.atst, st.atst);
                    if (!hasPrev || !prev.ate || st.aref != prev.aref) glUniform1i(L.aref, st.aref);
                }
                if (!hasPrev)
                    glUniform1i(L.alphaInvert, 0);
                if (!hasPrev || st.fba != prev.fba) glUniform1i(L.fba, st.fba);
                if (!hasPrev || st.pabe != prev.pabe) glUniform1i(L.pabe, st.pabe);

                glDrawArrays(primMode, static_cast<GLint>(op.firstVertex), static_cast<GLsizei>(op.vertexCount));

                if (st.ate && st.afail != 0u)
                {
                    glUniform1i(L.alphaInvert, 1);
                    if (st.afail == 1u)
                    {
                        glDepthMask(GL_FALSE);
                        glDrawArrays(primMode, static_cast<GLint>(op.firstVertex), static_cast<GLsizei>(op.vertexCount));
                        glDepthMask(writeZ ? GL_TRUE : GL_FALSE);
                    }
                    else if (st.afail == 2u && writeZ)
                    {
                        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
                        glDrawArrays(primMode, static_cast<GLint>(op.firstVertex), static_cast<GLsizei>(op.vertexCount));
                        glColorMask(maskR, maskG, maskB, maskA);
                    }
                    else if (st.afail == 3u)
                    {
                        glDepthMask(GL_FALSE);
                        glColorMask(maskR, maskG, maskB, (st.fpsm == GS_PSM_CT32) ? GL_FALSE : maskA);
                        glDrawArrays(primMode, static_cast<GLint>(op.firstVertex), static_cast<GLsizei>(op.vertexCount));
                        glDepthMask(writeZ ? GL_TRUE : GL_FALSE);
                        glColorMask(maskR, maskG, maskB, maskA);
                    }
                    glUniform1i(L.alphaInvert, 0);
                }

                markMsaaDirty(st.fbp);
                prev = st;
                hasPrev = true;
                if (op.dumpSnap)
                {
                    char name[64];
                    std::snprintf(name, sizeof(name), "op%05u_after.png", op.dumpId);
                    dumpQueueImage(name, st.fbp);
                    boundFbo = 0u;
                    boundTex = 0xFFFFFFFFu;
                    hasPrev = false;
                }
            }

            // Delete evicted GL textures AFTER all draw ops in this batch finish referencing them.
            for (uint32_t handle : m_glBatch.texDeletes)
            {
                auto it = m_glTexByHandle.find(handle);
                if (it != m_glTexByHandle.end())
                {
                    glDeleteTextures(1, &it->second.id);
                    m_glTexByHandle.erase(it);
                }
            }
        }

        bool readFboOrVram(const GSFrameReg &frame,
                           uint32_t width,
                           uint32_t height,
                           std::vector<uint8_t> &outPixels,
                           bool preserveAlpha,
                           uint32_t originX,
                           uint32_t originY)
        {
            constexpr size_t kFrameBytes = static_cast<size_t>(kHostFrameWidth) * kHostFrameHeight * 4u;
            if (outPixels.empty())
                ps2_acquire_recycled_presentation_pixels(outPixels);
            outPixels.resize(kFrameBytes);

            const uint32_t fbp = frame.fbp & 0x1FFu;
            resolveMsaaColor(fbp);
            auto it = m_colorTexByFbp.find(fbp);
            if (it != m_colorTexByFbp.end())
            {
                const uint32_t clampedW = (originX < kHostFrameWidth) ? std::min<uint32_t>(width, kHostFrameWidth - originX) : 0u;
                const uint32_t clampedH = (originY < kHostFrameHeight) ? std::min<uint32_t>(height, kHostFrameHeight - originY) : 0u;
                if (originX == 0u && originY == 0u && clampedW == kHostFrameWidth)
                {
                    const size_t writtenBytes = static_cast<size_t>(clampedH) * kHostFrameWidth * 4u;
                    if (writtenBytes < kFrameBytes)
                        std::memset(outPixels.data() + writtenBytes, 0, kFrameBytes - writtenBytes);
                }
                else
                {
                    std::memset(outPixels.data(), 0, kFrameBytes);
                }
                if (clampedW > 0u && clampedH > 0u)
                {
                    glBindFramebuffer(GL_FRAMEBUFFER, m_readFbo);
                    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, it->second, 0);
                    glPixelStorei(GL_PACK_ALIGNMENT, 1);
                    glPixelStorei(GL_PACK_ROW_LENGTH, static_cast<GLint>(kHostFrameWidth));
                    glReadPixels(static_cast<GLint>(originX), static_cast<GLint>(originY),
                                 static_cast<GLsizei>(clampedW), static_cast<GLsizei>(clampedH),
                                 GL_RGBA, GL_UNSIGNED_BYTE, outPixels.data());
                    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
                }
                if (!preserveAlpha)
                    normalizePresentationAlpha(outPixels, width, height);
                return true;
            }

            std::memset(outPixels.data(), 0, kFrameBytes);

            std::lock_guard<std::mutex> vlock(m_vramMutex);
            if (!m_vram)
                return false;
            materializeAllSlotsUnlocked();
            const uint32_t basePtr = GSInternal::framePageBaseToBlock(fbp);
            const uint32_t fbw = frame.fbw ? frame.fbw : (kHostFrameWidth / 64u);
            const auto readFn = m_readVram[frame.psm & 0x3Fu];
            for (uint32_t y = 0; y < height; ++y)
            {
                uint8_t *dst = outPixels.data() + y * kHostFrameWidth * 4u;
                for (uint32_t x = 0; x < width; ++x)
                {
                    uint32_t c = readFn(m_vram, basePtr, fbw, originX + x, originY + y);
                    if (frame.psm == GS_PSM_CT16 || frame.psm == GS_PSM_CT16S)
                    {
                        const uint32_t r = c & 31u;
                        const uint32_t g = (c >> 5u) & 31u;
                        const uint32_t b = (c >> 10u) & 31u;
                        dst[x * 4u + 0u] = static_cast<uint8_t>((r << 3u) | (r >> 2u));
                        dst[x * 4u + 1u] = static_cast<uint8_t>((g << 3u) | (g >> 2u));
                        dst[x * 4u + 2u] = static_cast<uint8_t>((b << 3u) | (b >> 2u));
                        dst[x * 4u + 3u] = preserveAlpha ? ((c & 0x8000u) ? 0x80u : 0u) : 255u;
                    }
                    else
                    {
                        dst[x * 4u + 0u] = static_cast<uint8_t>(c);
                        dst[x * 4u + 1u] = static_cast<uint8_t>(c >> 8u);
                        dst[x * 4u + 2u] = static_cast<uint8_t>(c >> 16u);
                        dst[x * 4u + 3u] = (preserveAlpha && frame.psm != GS_PSM_CT24) ? static_cast<uint8_t>(c >> 24u) : 255u;
                    }
                }
            }
            return true;
        }

        PresentationFrame readPresentationFrame(const GSPresentationRequest &request)
        {
            PresentationFrame result{};
            const GSPmodeState pmode = decodePmode(request.pmode);
            const GSFrameReg displayFrame1 = decodeDisplayFrame(request.dispfb1);
            const GSFrameReg displayFrame2 = decodeDisplayFrame(request.dispfb2);
            const GSDisplayReadOrigin origin1 = decodeDisplayReadOrigin(request.dispfb1);
            const GSDisplayReadOrigin origin2 = decodeDisplayReadOrigin(request.dispfb2);
            uint32_t width1 = 0u, height1 = 0u, width2 = 0u, height2 = 0u;
            decodeDisplaySize(request.display1, width1, height1);
            decodeDisplaySize(request.display2, width2, height2);
            const bool valid1 = pmode.enableCrt1 && hasDisplaySetup(request.display1, displayFrame1);
            const bool valid2 = pmode.enableCrt2 && hasDisplaySetup(request.display2, displayFrame2);
            if (!valid1 && !valid2)
                return result;

            if (valid1 && valid2)
            {
                constexpr size_t kFrameBytes = static_cast<size_t>(kHostFrameWidth) * kHostFrameHeight * 4u;
                const bool sameFbAndSize = !pmode.slbg &&
                                           (displayFrame1.fbp & 0x1FFu) == (displayFrame2.fbp & 0x1FFu) &&
                                           displayFrame1.psm == displayFrame2.psm &&
                                           origin1.x == origin2.x &&
                                           width1 == width2 &&
                                           height1 == height2;
                if (sameFbAndSize && origin1.y == origin2.y)
                {
                    // Identical CRT1/CRT2 source rect: blending crt1 onto crt2 is an exact identity!
                }
                else if (sameFbAndSize && std::max(origin1.y, origin2.y) - std::min(origin1.y, origin2.y) <= 4u)
                {
                    const uint32_t minY = std::min(origin1.y, origin2.y);
                    const uint32_t dy1 = origin1.y - minY;
                    const uint32_t dy2 = origin2.y - minY;
                    const uint32_t spanH = std::min<uint32_t>(kHostFrameHeight - minY, height1 + std::max(dy1, dy2));
                    if (readFboOrVram(displayFrame1, width1, spanH, m_scratchCrt1, true, origin1.x, minY))
                    {
                        result.width = width1;
                        result.height = height1;
                        ps2_acquire_recycled_presentation_pixels(result.pixels);
                        result.pixels.resize(kFrameBytes);
                        const size_t writtenBytes = static_cast<size_t>(height1) * kHostFrameWidth * 4u;
                        if (writtenBytes < kFrameBytes)
                            std::memset(result.pixels.data() + writtenBytes, 0, kFrameBytes - writtenBytes);

                        for (uint32_t y = 0u; y < height1; ++y)
                        {
                            const uint32_t y1 = std::min<uint32_t>(y + dy1, spanH - 1u);
                            const uint32_t y2 = std::min<uint32_t>(y + dy2, spanH - 1u);
                            const uint8_t *row1 = m_scratchCrt1.data() + static_cast<size_t>(y1) * kHostFrameWidth * 4u;
                            const uint8_t *row2 = m_scratchCrt1.data() + static_cast<size_t>(y2) * kHostFrameWidth * 4u;
                            uint8_t *dstRow = result.pixels.data() + static_cast<size_t>(y) * kHostFrameWidth * 4u;
                            if (width1 < kHostFrameWidth)
                                std::memset(dstRow + static_cast<size_t>(width1) * 4u, 0, (kHostFrameWidth - width1) * 4u);
                            for (uint32_t x = 0u; x < width1; ++x)
                            {
                                const uint8_t *s = row1 + x * 4u;
                                const uint8_t *d = row2 + x * 4u;
                                uint8_t *o = dstRow + x * 4u;
                                const int factor = static_cast<int>(pmode.mmod ? pmode.alp : std::min<uint32_t>(255u, static_cast<uint32_t>(s[3]) * 2u));
                                o[0] = static_cast<uint8_t>(static_cast<int>(d[0]) + (((static_cast<int>(s[0]) - static_cast<int>(d[0])) * factor * 0x8081) >> 23));
                                o[1] = static_cast<uint8_t>(static_cast<int>(d[1]) + (((static_cast<int>(s[1]) - static_cast<int>(d[1])) * factor * 0x8081) >> 23));
                                o[2] = static_cast<uint8_t>(static_cast<int>(d[2]) + (((static_cast<int>(s[2]) - static_cast<int>(d[2])) * factor * 0x8081) >> 23));
                                o[3] = 255u;
                            }
                        }
                        result.displayFbp = displayFrame1.fbp;
                        result.sourceFbp = displayFrame1.fbp;
                        return result;
                    }
                }
                else if (readFboOrVram(displayFrame1, width1, height1, m_scratchCrt1, true, origin1.x, origin1.y) &&
                         readFboOrVram(displayFrame2, width2, height2, m_scratchCrt2, true, origin2.x, origin2.y))
                {
                    result.width = std::max(width1, width2);
                    result.height = std::max(height1, height2);
                    ps2_acquire_recycled_presentation_pixels(result.pixels);
                    result.pixels.resize(kFrameBytes);
                    std::memset(result.pixels.data(), 0, kFrameBytes);
                    if (pmode.slbg || width2 < result.width || height2 < result.height)
                    {
                        const uint32_t bgPx = static_cast<uint32_t>(request.bgcolor & 0x00FFFFFFu) | (static_cast<uint32_t>(pmode.alp) << 24u);
                        for (uint32_t y = 0; y < result.height; ++y)
                        {
                            uint32_t *dst32 = reinterpret_cast<uint32_t *>(result.pixels.data() + y * kHostFrameWidth * 4u);
                            for (uint32_t x = 0; x < result.width; ++x)
                                dst32[x] = bgPx;
                        }
                    }
                    if (!pmode.slbg)
                        for (uint32_t y = 0; y < height2; ++y)
                            std::memcpy(result.pixels.data() + y * kHostFrameWidth * 4u, m_scratchCrt2.data() + y * kHostFrameWidth * 4u, width2 * 4u);
                    for (uint32_t y = 0; y < height1; ++y)
                        for (uint32_t x = 0; x < width1; ++x)
                        {
                            const uint8_t *src = m_scratchCrt1.data() + (y * kHostFrameWidth + x) * 4u;
                            uint8_t *dst = result.pixels.data() + (y * kHostFrameWidth + x) * 4u;
                            const int factor = static_cast<int>(pmode.mmod ? pmode.alp : std::min<uint32_t>(255u, static_cast<uint32_t>(src[3]) * 2u));
                            dst[0] = static_cast<uint8_t>(static_cast<int>(dst[0]) + (((static_cast<int>(src[0]) - static_cast<int>(dst[0])) * factor * 0x8081) >> 23));
                            dst[1] = static_cast<uint8_t>(static_cast<int>(dst[1]) + (((static_cast<int>(src[1]) - static_cast<int>(dst[1])) * factor * 0x8081) >> 23));
                            dst[2] = static_cast<uint8_t>(static_cast<int>(dst[2]) + (((static_cast<int>(src[2]) - static_cast<int>(dst[2])) * factor * 0x8081) >> 23));
                            dst[3] = 255u;
                        }
                    if (height1 < result.height || width1 < result.width)
                        normalizePresentationAlpha(result.pixels, result.width, result.height);
                    result.displayFbp = displayFrame1.fbp;
                    result.sourceFbp = displayFrame1.fbp;
                    return result;
                }
            }

            const GSFrameReg &displayFrame = valid1 ? displayFrame1 : displayFrame2;
            const GSDisplayReadOrigin &origin = valid1 ? origin1 : origin2;
            result.width = valid1 ? width1 : width2;
            result.height = valid1 ? height1 : height2;
            if (!readFboOrVram(displayFrame, result.width, result.height, result.pixels, false, origin.x, origin.y))
                return {};
            result.displayFbp = displayFrame.fbp;
            result.sourceFbp = displayFrame.fbp;
            return result;
        }

        const GSRegisters *m_displayRegs = nullptr;
        std::vector<uint8_t> m_scratchCrt1;
        std::vector<uint8_t> m_scratchCrt2;

        mutable std::mutex m_vramMutex;
        uint8_t *m_vram = nullptr;
        uint32_t m_vramSize = 0u;
        std::array<ReadVramFunc, 64> m_readVram{};
        std::array<WriteVramFunc, 64> m_writeVram{};
        std::array<uint16_t, 512> m_clut{};
        std::array<uint32_t, 2> m_clutCbp{};
        uint64_t m_clutGen = 1u;
        GSTransferCommand m_transfer{};
        GSTransferSnapshot m_transferState{};
        std::vector<uint8_t> m_localToHostBuffer;
        size_t m_localToHostReadPos = 0u;
        std::array<uint8_t, 4> m_uploadCarry{};
        uint32_t m_uploadCarryBytes = 0u;

        // Deferred linear upload slots + 2-level content-hashed texture cache
        std::unordered_map<uint32_t, RawUploadSlot> m_rawSlots;
        std::unordered_map<uint32_t, RawClutSlot> m_rawClutSlots;
        std::array<uint32_t, kVramPageCount> m_pageSlotDbp{};
        std::array<uint64_t, kVramPageCount> m_pageGen{};
        std::array<uint64_t, kVramPageCount> m_pageHash{};
        std::array<bool, kVramPageCount> m_pageHashDirty{};
        std::array<uint32_t, 256> m_expandedClut{};
        uint64_t m_expandedClutGen = 0u;
        uint64_t m_expandedClutMeta = 0u;
        uint8_t m_expandedClutPsm = 0xFFu;
        uint64_t m_expandedClutHash = 0u;
        // F11 frame dump state (see requestFrameDump).
        struct DumpRec
        {
            uint32_t id = 0;
            std::string text;
            bool geom = false;
            bool snap = false;
            uint32_t prims = 0, verts = 0;
            float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
            float s0 = 1e30f, t0 = 1e30f, s1 = -1e30f, t1 = -1e30f;
            float q0 = 1e30f, q1 = -1e30f;
            uint32_t a0 = 255u, a1 = 0u, c0 = 255u, c1 = 0u;
        };
        struct DumpImage
        {
            std::string path;
            std::vector<uint8_t> rgba;
        };
        std::mutex m_dumpMutex;
        std::mutex m_dumpThreadsMutex;
        std::vector<std::thread> m_dumpThreads;
        std::atomic<bool> m_dumpActive{false};
        int m_dumpPhase = 0; // 0 idle, 1 armed (waits for next present), 2 recording
        int m_dumpPresentsLeft = 0;
        std::string m_dumpDir;
        std::string m_dumpScene;
        std::string m_dumpGlDir;
        std::vector<DumpRec> m_dumpRecs;
        uint32_t m_dumpNextId = 1u;
        uint32_t m_dumpSnapBudget = 0u;
        int64_t m_dumpLastDrawRec = -1;
        std::vector<DumpImage> m_dumpImages;
        GLuint m_dumpFbo = 0;
        GLuint m_dumpTex = 0;

        bool m_l1Valid = false;
        uint64_t m_l1TexMeta = 0u;
        uint64_t m_l1ClutMeta = 0u;
        uint64_t m_l1ClutGen = 0u;
        uint32_t m_l1Handle = 0u;
        uint64_t m_cachedSubmitVersion = 0u;
        GSPrimType m_cachedPrimType = GS_PRIM_POINT;
        uint64_t m_lastDrawOpVersion = 0u;
        GlDrawState m_cachedGlState{};
        float m_cachedOfx = 0.0f;
        float m_cachedOfy = 0.0f;
        double m_cachedInvZMax = 1.0;
        uint32_t m_nextTexHandle = 1u;
        uint64_t m_texUseTick = 0u;
        std::unordered_map<uint64_t, CachedTex> m_texCache;

        // Producer staging + thread hand-off
        bool m_hasProducerTid = false;
        std::thread::id m_producerTid{};
        std::recursive_mutex m_stagingMutex;
        GlCommandBatch m_eeStaging;
        // GL-op hash state (see hashStagingTail).
        uint64_t m_hash = 0xCBF29CE484222325ull;
        uint64_t m_hashTex = 0u;
        uint64_t m_hashFlip = 0u;
        size_t m_hashOp = 0u;
        uint32_t m_hashOpVerts = 0u;
        bool m_hashOpStarted = false;
        size_t m_hashTexUp = 0u;
        bool m_hashHaveState = false;
        GlDrawState m_hashState{};
        uint32_t m_hashDraws = 0u, m_hashVerts = 0u, m_hashTexUploads = 0u;
        std::mutex m_queueMutex;
        std::atomic<bool> m_shuttingDown{false};
        std::array<uint64_t, 512> m_fbGpuWriteSeq{};
        std::array<uint64_t, 512> m_fbVramUploadSeq{};
        uint64_t m_fbSeqCounter = 1u;
        // Render target <-> transfer coherency (see markVramUploadUnlocked / syncRenderTargetFromVram).
        std::vector<uint64_t> m_blockUploadSeq = std::vector<uint64_t>(kVramBlockCount, 0u);
        std::array<uint64_t, 512> m_pageUploadMax{};
        std::array<uint64_t, 512> m_fbVramSyncSeq{};
        uint64_t m_lastVramUploadSeq = 0u;
        std::vector<uint8_t> m_seedTileMask;
        GlCommandBatch m_eeBatch;
        // Set by the render thread when it takes m_eeBatch (now empty); see flushStagingToShared.
        std::atomic<bool> m_eeBatchTaken{true};
        GlCommandBatch m_glBatch;

        void latchDirectPresentation(const GSPresentationRequest &request)
        {
            const GSPmodeState pmode = decodePmode(request.pmode);
            const GSFrameReg displayFrame1 = decodeDisplayFrame(request.dispfb1);
            const GSFrameReg displayFrame2 = decodeDisplayFrame(request.dispfb2);
            const GSDisplayReadOrigin origin1 = decodeDisplayReadOrigin(request.dispfb1);
            const GSDisplayReadOrigin origin2 = decodeDisplayReadOrigin(request.dispfb2);
            uint32_t width1 = 0u, height1 = 0u, width2 = 0u, height2 = 0u;
            decodeDisplaySize(request.display1, width1, height1);
            decodeDisplaySize(request.display2, width2, height2);
            const bool valid1 = pmode.enableCrt1 && hasDisplaySetup(request.display1, displayFrame1);
            const bool valid2 = pmode.enableCrt2 && hasDisplaySetup(request.display2, displayFrame2);
            if (!valid1 && !valid2)
                return;

            const GSFrameReg &activeFrame = valid1 ? displayFrame1 : displayFrame2;
            const GSDisplayReadOrigin &origin = valid1 ? origin1 : origin2;
            const uint32_t width = valid1 ? width1 : width2;
            const uint32_t height = valid1 ? height1 : height2;
            const uint32_t fbp = activeFrame.fbp & 0x1FFu;

            resolveMsaaColor(fbp);
            auto it = m_colorTexByFbp.find(fbp);
            if (it != m_colorTexByFbp.end())
            {
                m_latchedColorTex = it->second;
                m_latchedFbp = fbp;
                m_latchedOriginX = origin.x;
                m_latchedOriginY = origin.y;
                m_latchedDispW = width;
                m_latchedDispH = height;
                m_latchedTexW = m_internalW;
                m_latchedTexH = m_internalH;
            }
        }

        // Producer-side Co-op / 2D UI / 3D Sprite / Profile Preview state
        CithPs2TwoDPlacement m_twoDPlacement = CithPs2TwoDPlacement::Auto;
        bool m_captureFont1Tex = false;
        std::atomic<uint32_t> m_font1TexHandle{0u};
        bool m_captureBubbleTex = false;
        std::atomic<uint32_t> m_bubbleTexHandle{0u};
        GSTex0Reg m_lastTex0{};
        bool m_hasLastTex0 = false;
        bool m_inPreview = false;
        float m_previewScale = 1.0f;
        uint32_t m_activeSceneFbp = 0u;
        uint32_t m_activeSceneZbp = 0u;
        float m_activeSceneOfx = 1728.0f;
        float m_activeSceneOfy = 1808.0f;
        float m_activeSceneZMax = 16777215.0f;
        CithPs2CatMaterial m_activeCatMat{};
        bool m_activeCatMatActive = false;
        std::array<std::pair<uint32_t, uint32_t>, 4> m_catTbpMasks{};
        uint32_t m_catTbpMaskCount = 0u;
        CithPs2SpriteShader m_activeSpriteShader = CithPs2SpriteShader::Stock;
        float m_activeRescueSeconds = 0.0f;

        // OpenGL 3.3 resources (Main thread only)
        bool m_glReady = false;
        GLint m_maxTexSize = 4096;
        GLfloat m_maxAniso = 1.0f;
        int m_appliedRenderW = 0;
        int m_appliedRenderH = 0;
        std::atomic<uint32_t> m_internalW{kHostFrameWidth};
        std::atomic<uint32_t> m_internalH{kHostFrameHeight};
        double m_scaleX = 1.0;
        double m_scaleY = 1.0;
        GLuint m_prog = 0;
        GLuint m_nativeVu1Prog = 0;
        GLuint m_worldTextProg = 0;
        GLuint m_stockSpriteProg = 0;
        GLuint m_rescueProg = 0;
        GLuint m_uiProg = 0;
        GLuint m_presentProg = 0;
        GLuint m_presentVao = 0;
        GLuint m_vao = 0;
        GLuint m_vbo = 0;
        GLuint m_nativeVu1Vao = 0;
        GLuint m_nativeVu1Vbo = 0;
        CithPs2NativeVu1Vert m_nativeStripTail[2]{};
        int m_nativeStripTailCount = 0;
        struct DrawProgLocs
        {
            GLint tex = -1, tme = -1, isFboTex = -1, fst = -1, tfx = -1, tcc = -1, linear = -1;
            GLint texSize = -1, wrapMode = -1, region = -1;
            GLint fge = -1, fogColor = -1;
            GLint ate = -1, atst = -1, aref = -1, alphaInvert = -1;
            GLint fba = -1, rgbPremulMode = -1, fixFactor = -1, pabe = -1;
            GLint hasCoat = -1, invPartToScreen = -1, gsUnpack = -1;
            GLint coatPalette = -1, coatMask = -1, coatTime = -1, coatHeight = -1, coatEye = -1, avatarOpacity = -1;
            GLint vu1Matrix = -1, vu1Screen = -1;
        };
        DrawProgLocs m_mainLocs{};
        DrawProgLocs m_nativeLocs{};
        GLuint m_readFbo = 0;
        GLuint m_msaaResolveReadFbo = 0;
        GLuint m_selfSnapTex = 0;
        uint32_t m_selfSnapW = 0, m_selfSnapH = 0;
        GLuint m_resolveWriteFbo = 0;
        static constexpr size_t kVramBlitRing = 3u;
        GLuint m_vramBlitTex[kVramBlitRing] = {};
        size_t m_vramBlitRingPos = 0u;
        GLuint m_vramBlitProg = 0;
        GLint m_uVramBlitTex = -1, m_uVramBlitDstRect = -1, m_uVramBlitSrcRect = -1, m_uVramBlitInvTexSize = -1;
        GLuint m_movieProg = 0;
        GLint m_uMovieDstRect = -1, m_uMovieSrcRect = -1;
        GLuint m_movieTex[3] = {};
        int m_movieTexW = 0, m_movieTexH = 0;
        GLuint m_latchedColorTex = 0;
        uint32_t m_latchedFbp = 0u;
        uint32_t m_latchedOriginX = 0u;
        uint32_t m_latchedOriginY = 0u;
        uint32_t m_latchedDispW = kDefaultDisplayWidth;
        uint32_t m_latchedDispH = kDefaultDisplayHeight;
        uint32_t m_latchedTexW = 0u;
        uint32_t m_latchedTexH = 0u;
        std::atomic<GLint> m_msaaSamples{0};
        GLint m_uTex = -1, m_uTme = -1, m_uIsFboTex = -1, m_uFst = -1, m_uTfx = -1, m_uTcc = -1, m_uLinear = -1;
        GLint m_uTexSize = -1, m_uWrapMode = -1, m_uRegion = -1;
        GLint m_uFge = -1, m_uFogColor = -1;
        GLint m_uAte = -1, m_uAtst = -1, m_uAref = -1, m_uAlphaInvert = -1;
        GLint m_uFba = -1, m_uRgbPremulMode = -1, m_uFixFactor = -1, m_uPabe = -1;
        GLint m_uHasCoat = -1, m_uInvPartToScreen = -1, m_uGsUnpack = -1;
        GLint m_uCoatPalette = -1, m_uCoatMask = -1, m_uCoatTime = -1, m_uCoatHeight = -1, m_uCoatEye = -1, m_uAvatarOpacity = -1;
        GLint m_uWorldTextTex = -1, m_uWorldTextHasCoat = -1;
        GLint m_uStockSpriteTex = -1, m_uStockSpriteHasCoat = -1;
        GLint m_uRescueTime = -1, m_uRescueHasCoat = -1;
        GLint m_uUiTex = -1, m_uUiTextured = -1, m_uUiHasCoat = -1;
        GLint m_uPresentTex = -1, m_uPresentUvRect = -1, m_uPresentTexelStep = -1;
        std::unordered_map<uint32_t, GlTexObj> m_glTexByHandle;
        std::unordered_map<uint32_t, GLuint> m_colorTexByFbp;
        std::unordered_map<uint32_t, GLuint> m_depthRbByZbp;
        std::unordered_map<uint64_t, GLuint> m_fboByPair;
        std::unordered_map<uint32_t, GLuint> m_msaaColorRbByFbp;
        std::unordered_map<uint32_t, GLuint> m_msaaDepthRbByZbp;
        std::unordered_map<uint64_t, GLuint> m_msaaFboByPair;
        std::array<bool, 512> m_msaaDirtyByFbp{};
        std::array<bool, 512> m_texNewerThanMsaaByFbp{};
    };
}

std::unique_ptr<GSRasterBackend> createCithPs2GlBackend(const GSRegisters *displayRegs)
{
    if (const char *path = std::getenv("CITH_PS2_GLHASH_FILE"); path && path[0] != '\0' && !g_glHashFile)
    {
        g_glHashFile = std::fopen(path, "w");
        if (g_glHashFile)
        {
            std::setvbuf(g_glHashFile, nullptr, _IOFBF, 1u << 16);
            std::fprintf(g_glHashFile, "# flip hash draws verts tex (GL op stream per game frame)\n");
        }
    }
    return std::make_unique<CithPs2GlBackend>(displayRegs);
}

void cithGlGsHashMarker(const char *text)
{
    if (!g_glHashFile || !text)
        return;
    std::lock_guard<std::mutex> lock(g_glHashFileMutex);
    std::fprintf(g_glHashFile, "# %s flip=%llu\n", text, static_cast<unsigned long long>(ps2_get_gs_flip_count()));
}

void cithGlGsHashClose()
{
    std::lock_guard<std::mutex> lock(g_glHashFileMutex);
    if (g_glHashFile)
        std::fflush(g_glHashFile);
}

void cithGlGsShutdown()
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    if (backend)
        backend->shutdown();
}

void cithGlGsSetRenderConfig(int renderW, int renderH, bool widescreen16x9)
{
    g_desiredRenderW.store(renderW, std::memory_order_relaxed);
    g_desiredRenderH.store(renderH, std::memory_order_relaxed);
    g_desiredWidescreen.store(widescreen16x9, std::memory_order_relaxed);
}

bool cithGlGsRequestFrameDump(const char *dir, const char *scene)
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    if (!backend || !dir || !dir[0])
        return false;
    backend->requestFrameDump(dir, scene ? scene : "");
    return true;
}

bool cithGlGsPresentToScreen(int screenW, int screenH)
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    const uint64_t t0 = benchNowUs();
    const bool ok = backend ? backend->presentDirectToScreen(screenW, screenH) : false;
    g_benchScreenUs.fetch_add(benchNowUs() - t0, std::memory_order_relaxed);
    return ok;
}

void cithGlGsFormatBench(char *buf, size_t size, double seconds)
{
    const double calls = static_cast<double>(std::max<uint64_t>(g_benchCalls.exchange(0u), 1u));
    const auto ms = [&](std::atomic<uint64_t> &a) { return static_cast<double>(a.exchange(0u)) / 1000.0 / calls; };
    const double lockMs = ms(g_benchLockUs), execMs = ms(g_benchExecUs), presentMs = ms(g_benchPresentUs),
                 screenMs = ms(g_benchScreenUs);
    std::snprintf(buf, size,
                  "batches=%.0f/s per batch: lock=%.2fms exec=%.2fms present=%.2fms screen=%.2fms "
                  "ops=%.0f texUp=%.1f texDel=%.1f blitKB=%.0f",
                  calls / seconds, lockMs, execMs, presentMs, screenMs,
                  static_cast<double>(g_benchOps.exchange(0u)) / calls,
                  static_cast<double>(g_benchTexUploads.exchange(0u)) / calls,
                  static_cast<double>(g_benchTexDeletes.exchange(0u)) / calls,
                  static_cast<double>(g_benchBlitBytes.exchange(0u)) / 1024.0 / calls);
}

void cithGlGsGetPresentRect(int &outX, int &outY, int &outW, int &outH)
{
    outX = g_presentDstX.load(std::memory_order_relaxed);
    outY = g_presentDstY.load(std::memory_order_relaxed);
    outW = g_presentDstW.load(std::memory_order_relaxed);
    outH = g_presentDstH.load(std::memory_order_relaxed);
}

void cithGlGsGetPresentInfo(int &outX, int &outY, int &outW, int &outH,
                            int &outDispW, int &outDispH,
                            int &outOrigX, int &outOrigY)
{
    outX = g_presentDstX.load(std::memory_order_relaxed);
    outY = g_presentDstY.load(std::memory_order_relaxed);
    outW = g_presentDstW.load(std::memory_order_relaxed);
    outH = g_presentDstH.load(std::memory_order_relaxed);
    outDispW = std::max(1, g_presentDispW.load(std::memory_order_relaxed));
    outDispH = std::max(1, g_presentDispH.load(std::memory_order_relaxed));
    outOrigX = g_presentOrigX.load(std::memory_order_relaxed);
    outOrigY = g_presentOrigY.load(std::memory_order_relaxed);
}

// The functions below are called from game-thread hooks. With a GS worker (CITH_PS2_PIPELINE)
// the backend belongs to that worker: commands are posted into the GS stream so they land between
// the same GIF packets as inline, and arguments are copied. Values the hooks read back come from
// a game-side copy where that is exact, otherwise after waiting for the worker.
namespace
{
    std::atomic<CithPs2TwoDPlacement> g_twoDPlacementGame{CithPs2TwoDPlacement::Auto};

    template <class F>
    void postToBackend(F &&fn)
    {
        ps2_pipeline::postGs(std::forward<F>(fn));
    }
}

void cithGlGsSetTwoDPlacement(CithPs2TwoDPlacement mode)
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    if (!backend)
        return;
    g_twoDPlacementGame.store(mode, std::memory_order_relaxed);
    postToBackend([backend, mode]() { backend->setTwoDPlacement(mode); });
}

CithPs2TwoDPlacement cithGlGsGetTwoDPlacement()
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    if (!backend)
        return CithPs2TwoDPlacement::Auto;
    // Only cithGlGsSetTwoDPlacement changes the mode, so the game-side copy is the stream's value.
    if (ps2_pipeline::gsActive())
        return g_twoDPlacementGame.load(std::memory_order_relaxed);
    return backend->getTwoDPlacement();
}

void cithGlGsSetCaptureFont1Texture(bool enable)
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    if (backend)
        postToBackend([backend, enable]() { backend->setCaptureFont1Texture(enable); });
}

uint32_t cithGlGsGetFont1TextureHandle()
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    if (!backend)
        return 0u;
    // Captured once while drawing the font, then kept: wait for the worker only until it exists.
    uint32_t handle = backend->getFont1TextureHandle();
    if (handle == 0u && ps2_pipeline::gsActive())
    {
        ps2_pipeline::barrier(ps2_pipeline::Barrier::BackendQuery);
        handle = backend->getFont1TextureHandle();
    }
    return handle;
}

void cithGlGsSetCaptureBubbleTexture(bool enable)
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    if (backend)
        postToBackend([backend, enable]() { backend->setCaptureBubbleTexture(enable); });
}

uint32_t cithGlGsGetBubbleTextureHandle()
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    if (!backend)
        return 0u;
    uint32_t handle = backend->getBubbleTextureHandle();
    if (handle == 0u && ps2_pipeline::gsActive())
    {
        ps2_pipeline::barrier(ps2_pipeline::Barrier::BackendQuery);
        handle = backend->getBubbleTextureHandle();
    }
    return handle;
}

uint32_t cithGlGsCaptureActiveTex0AsBubble()
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    return backend ? ps2_pipeline::callGs([backend]() { return backend->captureActiveTex0AsBubble(); }) : 0u;
}

void cithGlGsSetCatMaterial(const CithPs2CatMaterial *mat)
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    if (!backend)
        return;
    if (!mat)
    {
        postToBackend([backend]() { backend->setCatMaterial(nullptr); });
        return;
    }
    postToBackend([backend, copy = *mat]() { backend->setCatMaterial(&copy); });
}

void cithGlGsSetCatSectionMaskForTbp(uint32_t tbp0, uint32_t mask)
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    if (backend)
        postToBackend([backend, tbp0, mask]() { backend->setCatSectionMaskForTbp(tbp0, mask); });
}

uint64_t cithGlGsHashBytes64(const uint8_t *data, size_t len)
{
    return hashBytes64(data, len);
}

void cithGlGsVirtualTexUpload(CithPs2VirtualTexBatch &&batch)
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    if (!backend)
        return;
    auto payload = std::make_shared<CithPs2VirtualTexBatch>(std::move(batch));
    postToBackend([backend, payload = std::move(payload)]() {
        backend->applyVirtualTexBatch(std::move(*payload));
    });
}

void cithGlGsDrawMovieFrame(const CithPs2MovieFrame &frame)
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    if (!backend)
        return;
    if (!ps2_pipeline::gsActive())
    {
        backend->drawMovieFrame(frame);
        return;
    }
    // The decoder reuses its planes: copy them (same bounds as drawMovieFrame checks).
    CithPs2MovieFrame f = frame;
    std::vector<uint8_t> planes;
    const int w = f.width & ~1;
    const int h = f.height & ~1;
    if (f.upload && f.planeY && f.planeU && f.planeV && w > 0 && h > 0 && w <= 2048 && h <= 2048)
    {
        const size_t ySize = static_cast<size_t>(w) * h;
        const size_t cSize = static_cast<size_t>(w / 2) * (h / 2);
        planes.resize(ySize + 2u * cSize);
        // Plane strides follow drawMovieFrame: Y is w wide, U/V are w/2 wide.
        std::memcpy(planes.data(), f.planeY, ySize);
        std::memcpy(planes.data() + ySize, f.planeU, cSize);
        std::memcpy(planes.data() + ySize + cSize, f.planeV, cSize);
    }
    postToBackend([backend, f, planes = std::move(planes)]() mutable
                  {
                      if (!planes.empty())
                      {
                          const size_t ySize = static_cast<size_t>(f.width & ~1) * (f.height & ~1);
                          const size_t cSize = static_cast<size_t>((f.width & ~1) / 2) * ((f.height & ~1) / 2);
                          f.planeY = planes.data();
                          f.planeU = planes.data() + ySize;
                          f.planeV = planes.data() + ySize + cSize;
                      }
                      backend->drawMovieFrame(f); });
}

void cithGlGsDrawMenuQuads2D(const PalMenuVertex *verts, unsigned count)
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    if (!backend || !verts || count < 3u)
        return;
    if (!ps2_pipeline::gsActive())
    {
        backend->drawMenuQuads2D(verts, count);
        return;
    }
    std::vector<PalMenuVertex> copy(verts, verts + count);
    postToBackend([backend, copy = std::move(copy)]()
                  { backend->drawMenuQuads2D(copy.data(), static_cast<unsigned>(copy.size())); });
}

void cithGlGsSetSpriteShader(CithPs2SpriteShader shader, float rescueSeconds)
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    if (backend)
        postToBackend([backend, shader, rescueSeconds]() { backend->setSpriteShader(shader, rescueSeconds); });
}

bool cithGlGsDrawSprites3D(uint32_t texHandle, const float viewToScreen[16],
                           float depthBias, const PalSpriteQuad *quads,
                           unsigned count, bool overlay)
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    if (!backend)
        return false;
    if (!ps2_pipeline::gsActive())
        return backend->drawSprites3D(texHandle, viewToScreen, depthBias, quads, count, overlay);
    if (!viewToScreen || !quads || count == 0u)
        return false;
    // drawSprites3D draws something exactly when one quad has all four corners in front of the
    // camera (clip w > 1): that depends only on the arguments, so the answer is known here.
    const float ySign = (viewToScreen[5] > 0.0f) ? -1.0f : 1.0f;
    bool anyVisible = false;
    for (unsigned qi = 0; qi < count && !anyVisible; ++qi)
    {
        bool visible = true;
        for (unsigned vi = 0; vi < 4 && visible; ++vi)
        {
            const PalSpriteVertex &sv = quads[qi].vertex[vi];
            const float vy = sv.y * ySign;
            const float cw = sv.x * viewToScreen[3] + vy * viewToScreen[7] + sv.z * viewToScreen[11] + viewToScreen[15];
            visible = (cw > 1.0f) && std::isfinite(cw);
        }
        anyVisible = visible;
    }
    if (!anyVisible)
        return false;
    std::array<float, 16> m{};
    std::memcpy(m.data(), viewToScreen, sizeof(float) * 16u);
    std::vector<PalSpriteQuad> copy(quads, quads + count);
    postToBackend([backend, texHandle, m, depthBias, copy = std::move(copy), overlay]()
                  { backend->drawSprites3D(texHandle, m.data(), depthBias, copy.data(), static_cast<unsigned>(copy.size()), overlay); });
    return true;
}

float cithGlGsPreviewScale()
{
    // The backend scales GS rows by internalH / 512 = ceil(512 * renderH / 448) / 512, about renderH / 448.
    const int renderH = g_desiredRenderH.load(std::memory_order_relaxed);
    return renderH > static_cast<int>(kDefaultDisplayHeight)
               ? static_cast<float>(kDefaultDisplayHeight) / static_cast<float>(renderH)
               : 1.0f;
}

bool cithGlGsPreviewBegin()
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    if (!backend)
        return false;
    postToBackend([backend]() { backend->previewBegin(); }); // always succeeds
    return true;
}

bool cithGlGsPreviewEnd(float centerX, float bottomY, float height)
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    if (!backend)
        return false;
    postToBackend([backend, centerX, bottomY, height]() { backend->previewEnd(centerX, bottomY, height); });
    return height > 0.0f; // previewEnd fails only for an empty height
}

bool cithGlGsNativeVu1Enabled()
{
    static const bool s_envEnabled = []()
    {
        const char *env = std::getenv("CITH_PS2_NATIVE_VU1");
        return !(env && env[0] == '0' && env[1] == '\0');
    }();
    return s_envEnabled && g_activeGlBackend.load(std::memory_order_acquire) != nullptr;
}

void cithGlGsSubmitNativeVu1(std::vector<uint8_t> &&packet)
{
    CithPs2GlBackend *backend = g_activeGlBackend.load(std::memory_order_acquire);
    if (!backend || packet.empty())
        return;
    ps2_pipeline::postGsData(std::move(packet),
                             [backend](const uint8_t *data, uint32_t size)
                             {
                                 backend->submitNativeVu1(data, size);
                             });
}
