#include "pal-gpu-tint.h"
#include "pal-platform.h"
#include "pal-profile-preview.h"
#include "d3d/rhi.h"
#include "rhi_shader_cache.h"
#include "recomp_config.h"

#ifdef _WIN32
#include <d3dcompiler.h>
#else
#include "rhi_vulkan_bindings.h"
int rhi_vk_dxc_compile(uint32_t stage, const RhiShaderSource *src,
                       uint32_t **spirv, size_t *spirv_bytes,
                       char *err, size_t err_len);
#endif

void d3d8_ffp_build_sources(uint32_t ps_sig, const char **vs_out, char *ps_buf, size_t ps_cap);

#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    float time, viewport_height;
    uint32_t palette, mask;
    float eye[4];
} MaterialUniforms;

static RhiBuffer *draw_material;
static MaterialUniforms draw_value;
static RhiBuffer *rescue_time;
static RhiShader *rescue_shader, *world_text_shader, *sprite_shader, *stock_sprite_shader;
static RhiBlendState *rescue_blend, *world_text_blend, *stock_sprite_blend;
static RhiBlendState *avatar_blend, *avatar_stock_blend;
static float avatar_opacity, avatar_stock_factor[4];
static uint32_t avatar_stock_mask;
static float stock_blend_factor[4];
static uint32_t stock_blend_mask;
static bool rescue_tried, world_text_tried;

_Static_assert(sizeof(MaterialUniforms) == 32, "two HLSL register slots");

/* Append after the shared stock PS varyings, before the VS-only outputs. */
static const char material_varyings[] =
    "    float3 cithPosition : TEXCOORD8;\n"
    "    float3 cithNormal : TEXCOORD9;\n";

static const char material_hlsl[] =
#include "pal-player-material.inc"
    "\n#ifndef CITH_FIXED_PALETTE\n"
    "#define CITH_FIXED_PALETTE CithPalette\n"
    "#endif\n"
    "cbuffer CithCoatCB : register(b1) {\n"
    "    float CithTime, CithHeight;\n"
    "    uint CithPalette, CithMask;\n"
    "    float4 CithEye;\n"
    "};\n"
    "float3 cith_coat(float3 stock, float3 rgb, float3 position, float3 normal,\n"
    "                 float2 screen, float4 fog) {\n"
    "    [branch] if (CithPalette == 0u) return stock;\n"
    "    float3 p = position / 650.0;\n"
    "    float3 dx = ddx(p), dy = ddy(p);\n"
    "    float hi = max(rgb.r, max(rgb.g, rgb.b)), lo = min(rgb.r, min(rgb.g, rgb.b));\n"
    "    float red = min(rgb.r - rgb.g, rgb.r - rgb.b);\n"
    "    float fur = (CithMask & 1u) ? (1.0 - smoothstep(0.20, 0.38, hi)) *\n"
    "        (1.0 - smoothstep(0.05, 0.14, hi - lo)) : 0.0;\n"
    "    float accent = (CithMask & 6u) ? smoothstep(0.07, 0.25, red) *\n"
    "        smoothstep(0.20, 0.45, rgb.r) : 0.0;\n"
    "    float coverage = max(fur, accent);\n"
    "    [branch] if (coverage <= 0.002) return stock;\n"
    "    float3 view = normalize(CithEye.xyz - position * CithEye.w);\n"
    "    float3 plane = cross(dy, dx);\n"
    "    if (dot(normal, normal) < 0.001) normal = dot(plane, view) < 0.0 ? -plane : plane;\n"
    "    if (dot(normal, normal) < 1e-14) normal = view;\n"
    "    uint marked = accent > fur ? 1u : 0u;\n"
    "    float3 paint = marked && (CithMask & 4u) ? rgb.r * 0.08 :\n"
    "        cith_material_shade(CITH_FIXED_PALETTE, marked, p, normalize(normal), view,\n"
    "                            screen, CithHeight, CithTime, max(length(dx), length(dy)));\n"
    "    return lerp(stock, lerp(fog.rgb, paint, fog.a), coverage);\n"
    "}\n";

static const char rescue_hlsl[] =
    "cbuffer CithRescueCB : register(b1) { float4 RescueTime; };\n"
    "struct PS_IN {\n"
    "    float4 pos      : SV_POSITION;\n"
    "    float4 color    : COLOR0;\n"
    "    float4 specular : COLOR1;\n"
    "    float4 uv       : TEXCOORD0;\n"
    "};\n"
    "float4 main(PS_IN input) : SV_TARGET {\n"
    "    float4 uv = input.uv;\n"
    "    float4 color = input.color;\n"
    "    if (color.a > 0.99) return color;\n" /* Opaque rescue pointer in the same batch. */
    "    const float radius = 0.72;\n"
    "    float opacity = saturate(color.a * (255.0 / 104.0));\n"
    "    float t = RescueTime.x;\n"
    "    float2 p = (uv.xy * 2.0 - 1.0) * float2(1.0, -1.0);\n"
    "    float r2 = dot(p, p);\n"
    "    [branch] if (r2 >= 1.0) return 0.0;\n"
    "    [branch] if (r2 < radius * radius) {\n"
    "        float br2 = r2 / (radius * radius);\n"
    "        float3 n = float3(p / radius, sqrt(saturate(1.0 - br2)));\n"
    "        float rim = 1.0 - n.z;\n"
    "        float fresnel = rim * rim * sqrt(rim);\n"
    "        float wave = sin(n.x * 5.0 + t * 2.0) * cos(n.y * 5.0 - t * 1.5);\n"
    "        float phase = fresnel * 3.5 + wave * 0.6 + t * 0.5;\n"
    "        float3 rainbow = 0.5 + 0.5 * cos(6.283185 * (phase + float3(0.0, 0.33, 0.67)));\n"
    "        float spec = smoothstep(0.92, 0.96, dot(n, float3(-0.4511, 0.5514, 0.7018)));\n"
    "        float3 shell = saturate(rainbow * (0.8 + fresnel * 1.5) + spec);\n"
    "        float alpha = opacity * clamp(fresnel * 1.15 + spec, 0.06, 1.0) * (1.0 - smoothstep(0.9216, 1.0, br2));\n"
    "        return float4(shell * alpha, alpha);\n"
    "    }\n"
    "    float dist = sqrt(r2) - radius;\n"
    "    float d = dist / (1.0 - radius);\n"
    "    float angle = atan2(p.y, p.x);\n"
    "    float rays = 0.5 + 0.3 * sin(angle * 7.0 + t) + 0.2 * sin(angle * 11.0 - t * 0.7);\n"
    "    rays *= rays;\n"
    "    bool dark = all(color.rgb < (0.5 / 255.0));\n"
    "    float phase = frac(t * 0.5);\n"
    "    float travel = dark ? 1.0 - phase : phase;\n"
    "    float ring = exp(-abs(d - travel) * (dark ? 10.0 : 8.0)) * (dark ? sin(phase * 3.141593) : 1.0 - phase);\n"
    "    float base = (1.0 - d) * (1.0 - d);\n"
    "    float glow = base * (0.35 + 0.65 * rays) + ring * (0.5 + 0.7 * rays);\n"
    "    float fade = smoothstep(-0.005, 0.015, dist) * (1.0 - smoothstep(0.82, 1.0, d));\n"
    "    if (dark) {\n"
    "        float shade = min(glow * 1.5, 0.95) * fade * opacity;\n"
    "        float edge = smoothstep(0.02, 0.12, glow) * (1.0 - smoothstep(0.12, 0.26, glow));\n"
    "        float shimmer = (edge + ring * 0.35) * (0.35 + 0.65 * rays) * 0.22 * fade * opacity;\n"
    "        return float4(float3(0.85, 0.90, 1.0) * shimmer, shade);\n"
    "    }\n"
    "    return float4(color.rgb * saturate(glow * 0.65 * fade) * opacity, 0.0);\n"
    "}\n";

static const char world_text_hlsl[] =
    "Texture2D Glyphs : register(t0);\n"
    "SamplerState GlyphSampler : register(s0);\n"
    "float4 glyph_coverage(float2 uv) {\n"
    "    float2 size; Glyphs.GetDimensions(size.x, size.y);\n"
    "    float2 texel = 1.0 / size;\n"
    "    float2 span = fwidth(uv);\n"
    "    if (all(span <= texel)) return Glyphs.SampleLevel(GlyphSampler, uv, 0);\n"
    /* Its single-level atlas needs wider coverage when several texels share a pixel. */
    "    float2 d = min(max(span - texel, 0.0) * 0.35, texel);\n"
    "    return 0.25 * (Glyphs.SampleLevel(GlyphSampler, uv - d, 0)\n"
    "                 + Glyphs.SampleLevel(GlyphSampler, uv + d, 0)\n"
    "                 + Glyphs.SampleLevel(GlyphSampler, uv + float2(d.x, -d.y), 0)\n"
    "                 + Glyphs.SampleLevel(GlyphSampler, uv + float2(-d.x, d.y), 0));\n"
    "}\n"
    "struct PS_IN {\n"
    "    float4 pos      : SV_POSITION;\n"
    "    float4 color    : COLOR0;\n"
    "    float4 specular : COLOR1;\n"
    "    float4 uv       : TEXCOORD0;\n"
    "};\n"
    "float4 main(PS_IN input) : SV_TARGET {\n"
    "    float4 uv = input.uv;\n"
    "    float4 color = input.color;\n"
    "    if (color.a > 0.5 && color.a < 0.75) {\n" /* Rounded revive plate, not an atlas glyph. */
    "        float2 ext = float2(max(fwidth(uv.y) / max(fwidth(uv.x), 0.00001), 1.0), 1.0);\n"
    "        float2 edge = max((abs(uv.xy * 2.0 - 1.0) - 1.0) * ext + 0.30, 0.0);\n"
    "        float dist = length(edge);\n"
    "        float aa = max(fwidth(dist), 0.002);\n"
    "        return float4(0.16, 0.16, 0.16, 1.0 - smoothstep(0.30 - aa, 0.30, dist));\n"
    "    }\n"
    "    float4 glyph = glyph_coverage(uv.xy);\n"
    "    if (color.a <= 0.35) return float4(0.05, 0.05, 0.06, glyph.a);\n"
    "    if (color.a <= 0.5) return float4(0.0, 0.0, 0.0, smoothstep(0.0, 0.85, glyph.a) * 0.55);\n"
    "    if (color.a < 0.94) {\n"
    "        float top = saturate((color.a * 255.0 - 195.0) / 40.0);\n"
    "        float3 fill = saturate(lerp(color.rgb * 0.7, color.rgb * 1.25 + 0.15, top));\n"
    "        return float4(fill, glyph.a);\n"
    "    }\n"
    "    return float4(color.a < 0.99 ? glyph.rgb : float3(1.0, 1.0, 1.0), glyph.a);\n"
    "}\n";

RhiShader *__real_rhi_shader_create(uint32_t stage, const RhiShaderSource *source,
                                    char *err, size_t err_len);
void __real_rhi_device_destroy(void);
void __real_rhi_set_shader(uint32_t stage, RhiShader *shader);
void __real_rhi_set_blend_state(RhiBlendState *state, const float factor[4], uint32_t mask);
extern int hle_d3d8_interp_rec;
int hle_d3d8_defer_on(void);
void hle_d3d8_push_constants_sync(void);

static bool uses_d3d11(void)
{
    return strcmp(rhi_backend_name(), "d3d11") == 0;
}

static bool supports_material_shader(void)
{
    const char *name = rhi_backend_name();
    return strcmp(name, "vulkan") == 0 || strcmp(name, "d3d11") == 0;
}

/* On Windows D3D11 (FXC), compiling all 9 Shadertoy coats into every NV2A pixel shader
 * stalls FXC. Instead we keep stock pixel shaders untouched and compile per-coat variants
 * asynchronously on a low-priority background worker thread (pre-warmed on startup and cached
 * on disk by rhi_shader_cache) so the render thread never freezes during gameplay or loads. */
enum { D3D11_COAT_PALETTES = 9, D3D11_COAT_SLOTS = 64, D3D11_COAT_MACROS = 15, D3D11_COAT_QUEUE = 512 };

enum { COAT_IDLE = 0, COAT_QUEUED = 1, COAT_READY = 2, COAT_FAILED = 3 };

typedef struct {
    RhiShader *stock;
    char *hlsl;
    size_t len;
    char name[32], entry[32], target[16];
    char macro_names[D3D11_COAT_MACROS][64];
    char macro_vals[D3D11_COAT_MACROS][64];
    RhiMacro macros[D3D11_COAT_MACROS + 1];
    unsigned macro_count;
    RhiShader *coats[D3D11_COAT_PALETTES];
    int state[D3D11_COAT_PALETTES];
} D3d11CoatEntry;

static D3d11CoatEntry d3d11_coats[D3D11_COAT_SLOTS];
static unsigned d3d11_coat_count;
static RhiShader *stock_pixel_shader;
static unsigned active_material_palette;
static bool d3d11_coat_bound;

static char *build_instrumented_hlsl(uint32_t stage, const char *name, const char *h, size_t len,
                                     unsigned fixed_palette, size_t *out_len);

#ifdef _WIN32
#define PAL_D3D11_CACHE_TAG "d3d11-fxc-1"
enum { D3D11_COAT_MAX_WORKERS = 6 };

typedef struct {
    unsigned entry_idx;
    unsigned palette_idx;
} CoatJob;

static struct {
    bool init;
    bool stopping;
    HANDLE threads[D3D11_COAT_MAX_WORKERS];
    unsigned thread_count;
    CRITICAL_SECTION cs;
    CONDITION_VARIABLE cv;
    CoatJob queue[D3D11_COAT_QUEUE];
    unsigned count;
} coat_worker;

static DWORD WINAPI d3d11_coat_worker_proc(LPVOID unused)
{
    (void)unused;
    for (;;) {
        EnterCriticalSection(&coat_worker.cs);
        while (!coat_worker.stopping && coat_worker.count == 0)
            SleepConditionVariableCS(&coat_worker.cv, &coat_worker.cs, INFINITE);
        if (coat_worker.stopping) {
            LeaveCriticalSection(&coat_worker.cs);
            return 0;
        }
        CoatJob job = coat_worker.queue[0];
        if (coat_worker.count > 1)
            memmove(&coat_worker.queue[0], &coat_worker.queue[1],
                    (coat_worker.count - 1) * sizeof coat_worker.queue[0]);
        coat_worker.count--;

        D3d11CoatEntry *e = &d3d11_coats[job.entry_idx];
        if (e->state[job.palette_idx] == COAT_READY || e->state[job.palette_idx] == COAT_FAILED) {
            LeaveCriticalSection(&coat_worker.cs);
            continue;
        }
        unsigned palette = job.palette_idx + 1;
        char name_copy[32], entry_copy[32], target_copy[16];
        snprintf(name_copy, sizeof name_copy, "%s", e->name);
        snprintf(entry_copy, sizeof entry_copy, "%s", e->entry);
        snprintf(target_copy, sizeof target_copy, "%s", e->target);
        size_t out_len = 0;
        char *hlsl = build_instrumented_hlsl(RHI_STAGE_PIXEL, name_copy, e->hlsl, e->len, palette, &out_len);
        RhiMacro macros_copy[D3D11_COAT_MACROS + 1];
        unsigned macro_count = e->macro_count;
        if (macro_count) memcpy(macros_copy, e->macros, (macro_count + 1) * sizeof(RhiMacro));
        LeaveCriticalSection(&coat_worker.cs);

        RhiShader *compiled = NULL;
        char spec_name[48];
        snprintf(spec_name, sizeof spec_name, "%s_cith%u", name_copy, palette);
        if (hlsl) {
            RhiShaderSource spec = {
                .hlsl = hlsl, .len = out_len,
                .name = spec_name, .entry = entry_copy, .target = target_copy,
                .macros = macro_count ? macros_copy : NULL,
                .optimize = 0,
            };
            char err[512] = {0};
            compiled = __real_rhi_shader_create(RHI_STAGE_PIXEL, &spec, err, sizeof err);
            free(hlsl);
            if (!compiled)
                fprintf(stderr, "CITH Co-op: D3D11 coat %u (%s) failed: %s\n",
                        palette, spec_name, err[0] ? err : "unknown");
        }

        EnterCriticalSection(&coat_worker.cs);
        if (coat_worker.stopping || e->state[job.palette_idx] == COAT_READY) {
            LeaveCriticalSection(&coat_worker.cs);
            if (compiled) rhi_shader_destroy(compiled);
            if (coat_worker.stopping) return 0;
            continue;
        }
        e->coats[job.palette_idx] = compiled;
        e->state[job.palette_idx] = compiled ? COAT_READY : COAT_FAILED;
        LeaveCriticalSection(&coat_worker.cs);
    }
}

static void d3d11_coat_worker_ensure(void)
{
    if (coat_worker.init) return;
    InitializeCriticalSection(&coat_worker.cs);
    InitializeConditionVariable(&coat_worker.cv);
    coat_worker.stopping = false;
    coat_worker.count = 0;
    coat_worker.thread_count = 0;

    SYSTEM_INFO si;
    GetSystemInfo(&si);
    unsigned want = si.dwNumberOfProcessors > 1 ? (unsigned)(si.dwNumberOfProcessors - 1) : 1u;
    if (want > D3D11_COAT_MAX_WORKERS) want = D3D11_COAT_MAX_WORKERS;
    for (unsigned i = 0; i < want; ++i) {
        HANDLE h = CreateThread(NULL, 0, d3d11_coat_worker_proc, NULL, 0, NULL);
        if (h) {
            SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL);
            coat_worker.threads[coat_worker.thread_count++] = h;
        }
    }
    coat_worker.init = true;
}

static void d3d11_coat_enqueue_locked(unsigned entry_idx, unsigned palette_idx, bool front)
{
    D3d11CoatEntry *e = &d3d11_coats[entry_idx];
    if (e->state[palette_idx] == COAT_READY || e->state[palette_idx] == COAT_FAILED) return;
    if (e->state[palette_idx] == COAT_QUEUED) {
        if (!front) return;
        for (unsigned q = 0; q < coat_worker.count; ++q) {
            if (coat_worker.queue[q].entry_idx == entry_idx &&
                coat_worker.queue[q].palette_idx == palette_idx) {
                if (q > 0) {
                    CoatJob job = coat_worker.queue[q];
                    memmove(&coat_worker.queue[1], &coat_worker.queue[0], q * sizeof job);
                    coat_worker.queue[0] = job;
                }
                return;
            }
        }
        return;
    }
    if (coat_worker.count >= D3D11_COAT_QUEUE) return;
    e->state[palette_idx] = COAT_QUEUED;
    CoatJob job = {entry_idx, palette_idx};
    if (front && coat_worker.count > 0) {
        memmove(&coat_worker.queue[1], &coat_worker.queue[0], coat_worker.count * sizeof job);
        coat_worker.queue[0] = job;
    } else {
        coat_worker.queue[coat_worker.count] = job;
    }
    coat_worker.count++;
    WakeConditionVariable(&coat_worker.cv);
}

static void d3d11_coat_worker_stop(void)
{
    if (!coat_worker.init) return;
    EnterCriticalSection(&coat_worker.cs);
    coat_worker.stopping = true;
    coat_worker.count = 0;
    WakeAllConditionVariable(&coat_worker.cv);
    LeaveCriticalSection(&coat_worker.cs);
    if (coat_worker.thread_count > 0) {
        WaitForMultipleObjects(coat_worker.thread_count, coat_worker.threads, TRUE, 15000);
        for (unsigned i = 0; i < coat_worker.thread_count; ++i) {
            CloseHandle(coat_worker.threads[i]);
            coat_worker.threads[i] = NULL;
        }
        coat_worker.thread_count = 0;
    }
    DeleteCriticalSection(&coat_worker.cs);
    coat_worker.init = false;
}
#endif

static void d3d11_coats_clear(void)
{
#ifdef _WIN32
    d3d11_coat_worker_stop();
#endif
    for (unsigned i = 0; i < d3d11_coat_count; ++i) {
        free(d3d11_coats[i].hlsl);
        for (unsigned p = 0; p < D3D11_COAT_PALETTES; ++p)
            if (d3d11_coats[i].coats[p]) rhi_shader_destroy(d3d11_coats[i].coats[p]);
    }
    memset(d3d11_coats, 0, sizeof d3d11_coats);
    d3d11_coat_count = 0;
    stock_pixel_shader = NULL;
    active_material_palette = 0;
    d3d11_coat_bound = false;
}

static void d3d11_coats_record(RhiShader *stock, const RhiShaderSource *source)
{
    if (!stock || !source || !source->hlsl || d3d11_coat_count >= D3D11_COAT_SLOTS) return;
    char *copy = malloc(source->len + 1);
    if (!copy) return;
    memcpy(copy, source->hlsl, source->len);
    copy[source->len] = '\0';
#ifdef _WIN32
    d3d11_coat_worker_ensure();
    EnterCriticalSection(&coat_worker.cs);
#endif
    const unsigned entry_idx = d3d11_coat_count++;
    D3d11CoatEntry *e = &d3d11_coats[entry_idx];
    memset(e, 0, sizeof *e);
    e->stock = stock;
    e->hlsl = copy;
    e->len = source->len;
    snprintf(e->name, sizeof e->name, "%s", source->name ? source->name : "ps");
    snprintf(e->entry, sizeof e->entry, "%s", source->entry ? source->entry : "main");
    snprintf(e->target, sizeof e->target, "%s", source->target ? source->target : "ps_5_0");
    if (source->macros) {
        for (unsigned i = 0; i < D3D11_COAT_MACROS && source->macros[i].name; ++i) {
            snprintf(e->macro_names[i], sizeof e->macro_names[i], "%s", source->macros[i].name);
            snprintf(e->macro_vals[i], sizeof e->macro_vals[i], "%s",
                     source->macros[i].value ? source->macros[i].value : "");
            e->macros[i].name = e->macro_names[i];
            e->macros[i].value = e->macro_vals[i];
            e->macro_count = i + 1;
        }
    }
#ifdef _WIN32
    if (strcmp(e->name, "ps_ffp") == 0 || strcmp(e->name, "ps_combiner") == 0 || entry_idx < 4) {
        static const unsigned order[D3D11_COAT_PALETTES] = {1, 8, 7, 4, 2, 3, 6, 0, 5};
        for (unsigned k = 0; k < D3D11_COAT_PALETTES; ++k)
            d3d11_coat_enqueue_locked(entry_idx, order[k], false);
    }
    LeaveCriticalSection(&coat_worker.cs);
#endif
}

static RhiShader *d3d11_coat_for(RhiShader *stock, unsigned palette)
{
    if (!stock || palette < 1 || palette > D3D11_COAT_PALETTES) return NULL;
    const unsigned idx = palette - 1;
#ifdef _WIN32
    d3d11_coat_worker_ensure();
    EnterCriticalSection(&coat_worker.cs);
    RhiShader *result = NULL;
    unsigned found_idx = UINT_MAX;
    char name_copy[32] = {0}, entry_copy[32] = {0}, target_copy[16] = {0};
    char *hlsl_copy = NULL;
    size_t hlsl_len = 0;
    RhiMacro macros_copy[D3D11_COAT_MACROS + 1];
    unsigned macro_count = 0;

    for (unsigned i = 0; i < d3d11_coat_count; ++i) {
        D3d11CoatEntry *e = &d3d11_coats[i];
        if (e->stock != stock) continue;
        if (e->state[idx] == COAT_READY) {
            result = e->coats[idx];
        } else if (e->state[idx] != COAT_FAILED) {
            found_idx = i;
            snprintf(name_copy, sizeof name_copy, "%s", e->name);
            snprintf(entry_copy, sizeof entry_copy, "%s", e->entry);
            snprintf(target_copy, sizeof target_copy, "%s", e->target);
            hlsl_copy = build_instrumented_hlsl(RHI_STAGE_PIXEL, name_copy, e->hlsl, e->len, palette, &hlsl_len);
            macro_count = e->macro_count;
            if (macro_count) memcpy(macros_copy, e->macros, (macro_count + 1) * sizeof(RhiMacro));
        }
        break;
    }
    LeaveCriticalSection(&coat_worker.cs);

    if (result || found_idx == UINT_MAX) {
        free(hlsl_copy);
        return result;
    }

    /* Fast path: if the DXBC blob is already in disk cache (pre-compiled by installer),
     * create the D3D11 pixel shader immediately (<0.2 ms, zero FXC stall) for frame-1 skins. */
    if (hlsl_copy) {
        char spec_name[48];
        snprintf(spec_name, sizeof spec_name, "%s_cith%u", name_copy, palette);
        RhiShaderSource spec = {
            .hlsl = hlsl_copy, .len = hlsl_len,
            .name = spec_name, .entry = entry_copy, .target = target_copy,
            .macros = macro_count ? macros_copy : NULL,
            .optimize = 0,
        };
        void *cached = NULL;
        size_t cached_bytes = 0;
        if (rhi_shader_cache_get(&spec, PAL_D3D11_CACHE_TAG, &cached, &cached_bytes)) {
            free(cached);
            char err[256] = {0};
            RhiShader *compiled = __real_rhi_shader_create(RHI_STAGE_PIXEL, &spec, err, sizeof err);
            free(hlsl_copy);
            if (compiled) {
                EnterCriticalSection(&coat_worker.cs);
                D3d11CoatEntry *e = &d3d11_coats[found_idx];
                if (e->state[idx] == COAT_READY && e->coats[idx]) {
                    result = e->coats[idx];
                    LeaveCriticalSection(&coat_worker.cs);
                    rhi_shader_destroy(compiled);
                } else {
                    e->coats[idx] = compiled;
                    e->state[idx] = COAT_READY;
                    result = compiled;
                    LeaveCriticalSection(&coat_worker.cs);
                }
                return result;
            }
        } else {
            free(hlsl_copy);
        }
    }

    EnterCriticalSection(&coat_worker.cs);
    if (found_idx < d3d11_coat_count) {
        D3d11CoatEntry *e = &d3d11_coats[found_idx];
        if (e->state[idx] == COAT_READY) result = e->coats[idx];
        else if (e->state[idx] != COAT_FAILED) d3d11_coat_enqueue_locked(found_idx, idx, true);
    }
    LeaveCriticalSection(&coat_worker.cs);
    return result;
#else
    for (unsigned i = 0; i < d3d11_coat_count; ++i) {
        D3d11CoatEntry *e = &d3d11_coats[i];
        if (e->stock != stock) continue;
        if (e->state[idx] == COAT_READY) return e->coats[idx];
        if (e->state[idx] == COAT_FAILED) return NULL;
        size_t out_len = 0;
        char *hlsl = build_instrumented_hlsl(RHI_STAGE_PIXEL, e->name, e->hlsl, e->len, palette, &out_len);
        if (!hlsl) { e->state[idx] = COAT_FAILED; return NULL; }
        char spec_name[48];
        snprintf(spec_name, sizeof spec_name, "%s_cith%u", e->name, palette);
        RhiShaderSource spec = {
            .hlsl = hlsl, .len = out_len,
            .name = spec_name, .entry = e->entry, .target = e->target,
            .macros = e->macro_count ? e->macros : NULL,
            .optimize = 0,
        };
        char err[512] = {0};
        e->coats[idx] = __real_rhi_shader_create(RHI_STAGE_PIXEL, &spec, err, sizeof err);
        free(hlsl);
        e->state[idx] = e->coats[idx] ? COAT_READY : COAT_FAILED;
        return e->coats[idx];
    }
    return NULL;
#endif
}

void pal_gpu_material_set(unsigned palette, unsigned mask, const float eye[4], float viewport_height)
{
    if (!supports_material_shader() || !rhi_device_ready()) return;

    RhiBuffer *binding = NULL;
    const unsigned next_palette = (palette && mask) ? palette : 0;
    if (next_palette) {
        static uint64_t start_ns;
        const uint64_t now_ns = pal_monotonic_ns();
        if (!start_ns) start_ns = now_ns;
        const MaterialUniforms value = {.time = (float)((now_ns - start_ns) * 1e-9),
            .viewport_height = viewport_height > 0.f ? viewport_height : 480.f,
            .palette = palette, .mask = mask, .eye = {eye[0], eye[1], eye[2], eye[3]}};
        if (!draw_material) {
            const RhiBufferDesc desc = {sizeof draw_value, RHI_USAGE_DEFAULT, RHI_BIND_UNIFORM, 0};
            draw_material = rhi_buffer_create(&desc, &value);
            if (draw_material) draw_value = value;
        } else if (memcmp(&draw_value, &value, sizeof draw_value) != 0) {
            rhi_buffer_update(draw_material, &value);
            draw_value = value;
        }
        binding = draw_material;
    }
    rhi_set_uniform_buffers(RHI_STAGE_PIXEL, 1, 1, &binding);
    if (uses_d3d11()) {
        active_material_palette = next_palette;
        if (!sprite_shader && stock_pixel_shader) {
            if (next_palette) {
                RhiShader *coat = d3d11_coat_for(stock_pixel_shader, next_palette);
                if (coat) {
                    __real_rhi_set_shader(RHI_STAGE_PIXEL, coat);
                    d3d11_coat_bound = true;
                }
            } else if (d3d11_coat_bound) {
                __real_rhi_set_shader(RHI_STAGE_PIXEL, stock_pixel_shader);
                d3d11_coat_bound = false;
            }
        }
    }
}

bool pal_gpu_avatar_fade_begin(float opacity)
{
    if (!(opacity > 0.f && opacity < 1.f) || !rhi_device_ready() || avatar_opacity) return false;
    if (!avatar_blend) {
        const RhiBlendDesc desc = {.enable = 1, .src = RHI_BLEND_FACTOR, .dst = RHI_BLEND_INV_FACTOR,
            .op = RHI_BLEND_OP_ADD, .src_alpha = RHI_BLEND_ZERO, .dst_alpha = RHI_BLEND_ONE,
            .op_alpha = RHI_BLEND_OP_ADD, .write_mask = 0xf};
        avatar_blend = rhi_blend_state_create(&desc);
        if (!avatar_blend) return false;
    }
    avatar_opacity = opacity;
    return true;
}

void pal_gpu_avatar_fade_end(void)
{
    avatar_opacity = 0.f;
    if (avatar_stock_blend) __real_rhi_set_blend_state(avatar_stock_blend, avatar_stock_factor, avatar_stock_mask);
    avatar_stock_blend = NULL;
}

bool pal_gpu_rescue_begin(float seconds)
{
    /* A deferred/replayed batch can outlive this scope; leave those draws stock. */
    if (sprite_shader || !rhi_device_ready() || hle_d3d8_interp_rec || hle_d3d8_defer_on()) return false;
    const float value[4] = {seconds};
    if (!rescue_tried) {
        const RhiShaderSource source = {.hlsl = rescue_hlsl, .len = sizeof rescue_hlsl - 1,
            .name = "ps_cith_rescue_shell", .entry = "main", .target = "ps_4_0", .optimize = 1};
        char error[512] = {0};
        rescue_tried = true;
        rescue_shader = __real_rhi_shader_create(RHI_STAGE_PIXEL, &source, error, sizeof error);
        if (rescue_shader) {
            const RhiBufferDesc desc = {sizeof value, RHI_USAGE_DEFAULT, RHI_BIND_UNIFORM, 0};
            rescue_time = rhi_buffer_create(&desc, value);
            /* A premultiplied batch can add light or attenuate the scene by varying output alpha. */
            const RhiBlendDesc blend = {.enable = 1, .src = RHI_BLEND_ONE, .dst = RHI_BLEND_INV_SRC_ALPHA,
                .op = RHI_BLEND_OP_ADD, .src_alpha = RHI_BLEND_ZERO, .dst_alpha = RHI_BLEND_ONE,
                .op_alpha = RHI_BLEND_OP_ADD, .write_mask = 0xf};
            rescue_blend = rhi_blend_state_create(&blend);
            if (!rescue_time || !rescue_blend)
                fprintf(stderr, "CITH Co-op: rescue render state unavailable, using stock shell\n");
        } else {
            fprintf(stderr, "CITH Co-op: rescue shader failed, using stock shell: %s\n", error);
        }
    }
    if (!rescue_time || !rescue_blend) return false;
    /* Flush any earlier guest commands before binding the override's clock. */
    hle_d3d8_push_constants_sync();
    rhi_buffer_update(rescue_time, value);
    /* Vulkan reserves pixel b1 for Co-op; the Cat tint scope is already closed. */
    rhi_set_uniform_buffers(RHI_STAGE_PIXEL, 1, 1, &rescue_time);
    sprite_shader = rescue_shader;
    return true;
}

static void restore_sprite_state(void)
{
    sprite_shader = NULL;
    if (stock_sprite_shader) __real_rhi_set_shader(RHI_STAGE_PIXEL, stock_sprite_shader);
    stock_sprite_shader = NULL;
    if (stock_sprite_blend) __real_rhi_set_blend_state(stock_sprite_blend, stock_blend_factor, stock_blend_mask);
    stock_sprite_blend = NULL;
}

void pal_gpu_rescue_end(void)
{
    if (!sprite_shader || sprite_shader != rescue_shader) return;
    restore_sprite_state();
    RhiBuffer *clear = NULL;
    rhi_set_uniform_buffers(RHI_STAGE_PIXEL, 1, 1, &clear);
}

bool pal_gpu_world_text_begin(void)
{
    if (sprite_shader || !rhi_device_ready() || hle_d3d8_interp_rec || hle_d3d8_defer_on()) return false;
    if (!world_text_tried) {
        const RhiShaderSource source = {.hlsl = world_text_hlsl, .len = sizeof world_text_hlsl - 1,
            .name = "ps_cith_world_text", .entry = "main", .target = "ps_4_0", .optimize = 1};
        char error[512] = {0};
        world_text_tried = true;
        world_text_shader = __real_rhi_shader_create(RHI_STAGE_PIXEL, &source, error, sizeof error);
        if (!world_text_shader) fprintf(stderr, "CITH Co-op: world text shader unavailable: %s\n", error);
        if (world_text_shader) {
            const RhiBlendDesc blend = {.enable = 1, .src = RHI_BLEND_SRC_ALPHA, .dst = RHI_BLEND_INV_SRC_ALPHA,
                .op = RHI_BLEND_OP_ADD, .src_alpha = RHI_BLEND_ONE, .dst_alpha = RHI_BLEND_INV_SRC_ALPHA,
                .op_alpha = RHI_BLEND_OP_ADD, .write_mask = 0xf};
            world_text_blend = rhi_blend_state_create(&blend);
        }
    }
    if (!world_text_blend) return false;
    hle_d3d8_push_constants_sync();
    sprite_shader = world_text_shader;
    return true;
}

void pal_gpu_world_text_end(void)
{
    if (!sprite_shader || sprite_shader != world_text_shader) return;
    restore_sprite_state();
}

void __wrap_rhi_set_blend_state(RhiBlendState *state, const float factor[4], uint32_t mask)
{
    if (avatar_opacity && state) {
        avatar_stock_blend = state;
        if (factor) memcpy(avatar_stock_factor, factor, sizeof avatar_stock_factor);
        else for (unsigned i = 0; i < 4; ++i) avatar_stock_factor[i] = 1.f;
        avatar_stock_mask = mask;
        const float blend[4] = {avatar_opacity, avatar_opacity, avatar_opacity, avatar_opacity};
        __real_rhi_set_blend_state(avatar_blend, blend, mask);
        return;
    }
    RhiBlendState *override = NULL;
    if (sprite_shader) override = sprite_shader == rescue_shader ? rescue_blend : world_text_blend;
    if (override && state) {
        stock_sprite_blend = state;
        if (factor) memcpy(stock_blend_factor, factor, sizeof stock_blend_factor);
        else for (unsigned i = 0; i < 4; ++i) stock_blend_factor[i] = 1.f;
        stock_blend_mask = mask;
        state = override;
    }
    __real_rhi_set_blend_state(state, factor, mask);
}

void __wrap_rhi_set_shader(uint32_t stage, RhiShader *shader)
{
    if (stage == RHI_STAGE_PIXEL) {
        if (sprite_shader && shader) {
            stock_sprite_shader = shader;
            shader = sprite_shader;
            d3d11_coat_bound = false;
        } else {
            stock_pixel_shader = shader;
            d3d11_coat_bound = false;
            if (active_material_palette && shader && uses_d3d11()) {
                RhiShader *coat = d3d11_coat_for(shader, active_material_palette);
                if (coat) {
                    shader = coat;
                    d3d11_coat_bound = true;
                }
            }
        }
    }
    __real_rhi_set_shader(stage, shader);
}

void __wrap_rhi_device_destroy(void)
{
    pal_profile_preview_release();
    pal_gpu_avatar_fade_end();
    if (avatar_blend) rhi_blend_state_destroy(avatar_blend);
    avatar_blend = NULL;
    pal_gpu_rescue_end();
    pal_gpu_world_text_end();
    if (world_text_shader) rhi_shader_destroy(world_text_shader);
    world_text_shader = NULL;
    if (world_text_blend) rhi_blend_state_destroy(world_text_blend);
    world_text_blend = NULL;
    world_text_tried = false;
    if (rescue_time) rhi_buffer_destroy(rescue_time);
    rescue_time = NULL;
    if (rescue_shader) rhi_shader_destroy(rescue_shader);
    rescue_shader = NULL;
    if (rescue_blend) rhi_blend_state_destroy(rescue_blend);
    rescue_blend = NULL;
    rescue_tried = false;
    if (draw_material) {
        rhi_buffer_destroy(draw_material);
        draw_material = NULL;
    }
    d3d11_coats_clear();
    __real_rhi_device_destroy();
}

static bool match_material_sites(uint32_t stage, const char *name, const char *h,
                                 const char **varyings_out, const char **insert_out,
                                 const char **statement_out, const char **preamble_out)
{
    const char *varyings = NULL, *insert = NULL, *statement = NULL, *preamble = "";
    if (stage == RHI_STAGE_PIXEL) {
        if (strcmp(name, "ps_ffp") == 0 &&
            strstr(h, "cbuffer PixelCB : register(b0)") &&
            strstr(h, "texels[0] = tex0.Sample(samp0, input.tex0.xy * ")) {
            insert = strstr(h, "    return current;\n");
            statement =
                "    [branch] if (CithPalette != 0u && !AlphaOnly[0]) {\n"
                "        float f = 1.0;\n"
                "        if (PSFlags & 32u) f = program_fog(input.fog);\n"
                "        else if (PSFlags & 2u) f = input.fog;\n"
                "        if (PSFlags & 8u) f *= compute_pfog((PSFlags & 16u) ?\n"
                "                                      length(input.viewpos.xyz) : -input.viewpos.z);\n"
                "        current.rgb = cith_coat(current.rgb, texels[0].rgb, input.cithPosition,\n"
                "                              input.cithNormal, input.pos.xy, float4(FogColor.rgb, f));\n"
                "    }\n";
        } else if (strcmp(name, "ps_combiner") == 0 &&
                   strstr(h, "cbuffer CombinerCB : register(b0)") &&
                   strstr(h, "r_t0 = tex0.Sample(samp0, input.tc0.xy")) {
            insert = strstr(h, "    return result;\n");
            statement =
                "    [branch] if (CithPalette != 0u && !alpha_only[0])\n"
                "        result.rgb = cith_coat(result.rgb, r_t0.rgb, input.cithPosition,\n"
                "         input.cithNormal, input.pos.xy, float4(fog_color.rgb, fog_factor(input)));\n";
        }
        if (insert) {
            varyings = strstr(h, "struct PS_IN {\n");
            preamble = material_hlsl;
        }
    } else if (stage == RHI_STAGE_VERTEX) {
        if (strcmp(name, "vs_ffp") == 0 && strstr(h, "float3 normal   : NORMAL;")) {
            insert = strstr(h, "    o.fog = 1.0;\n");
            statement = "    o.cithPosition = input.pos.xyz;\n    o.cithNormal = input.normal;\n";
        } else if (strcmp(name, "nv2a_vsh") == 0) {
            insert = strstr(h, "    o.oPos = oPos;\n");
            /* The PAL skinned Cat layout is not the conventional Xbox v0/v2 layout. */
            if (strstr(h, "dot(float4(R7.xzwy.xyz, 1.0), c[54])") &&
                strstr(h, "oD0 = (_ilu);") && strstr(h, "v7 : ATTR7")) {
                statement = "    o.cithPosition = R7.xzw;\n    o.cithNormal = 0.0;\n";
            } else if (strstr(h, "float4 v0 = ") && strstr(h, "float4 v2 = ")) {
                statement = "    o.cithPosition = v0.xyz;\n    o.cithNormal = v2.xyz;\n";
            } else {
                statement = "    o.cithPosition = 0.0;\n    o.cithNormal = 0.0;\n";
            }
        }
        if (insert) varyings = strstr(h, "struct VS_OUT {\n");
    }
    if (varyings) varyings = strstr(varyings, ": TEXCOORD5;");
    if (!varyings) return false;
    varyings = strchr(varyings, '\n') + 1;
    *varyings_out = varyings;
    *insert_out = insert;
    *statement_out = statement;
    *preamble_out = preamble;
    return true;
}

static char *build_instrumented_hlsl(uint32_t stage, const char *name, const char *h, size_t len,
                                     unsigned fixed_palette, size_t *out_len)
{
    const char *varyings = NULL, *insert = NULL, *statement = NULL, *preamble = "";
    if (!match_material_sites(stage, name, h, &varyings, &insert, &statement, &preamble))
        return NULL;
    char define_buf[48] = "";
    size_t def_len = 0;
    if (fixed_palette) {
        int n = snprintf(define_buf, sizeof define_buf, "#define CITH_FIXED_PALETTE %uu\n", fixed_palette);
        if (n > 0 && (size_t)n < sizeof define_buf) def_len = (size_t)n;
    }
    const size_t pre = strlen(preamble), var = sizeof material_varyings - 1;
    const size_t prefix = (size_t)(varyings - h), split = (size_t)(insert - h);
    const size_t added = strlen(statement);
    if (prefix > split || split > len || len > SIZE_MAX - def_len - pre - var - added - 1)
        return NULL;
    char *hlsl = malloc(def_len + pre + len + var + added + 1);
    if (!hlsl) return NULL;
    char *p = hlsl;
    if (def_len) { memcpy(p, define_buf, def_len); p += def_len; }
    memcpy(p, preamble, pre); p += pre;
    memcpy(p, h, prefix); p += prefix;
    memcpy(p, material_varyings, var); p += var;
    memcpy(p, varyings, split - prefix); p += split - prefix;
    memcpy(p, statement, added); p += added;
    memcpy(p, insert, len - split); p += len - split;
    *p = '\0';
    *out_len = (size_t)(p - hlsl);
    return hlsl;
}

RhiShader *__wrap_rhi_shader_create(uint32_t stage, const RhiShaderSource *source,
                                    char *err, size_t err_len)
{
    if (!source || !source->name || !source->hlsl || !supports_material_shader())
        return __real_rhi_shader_create(stage, source, err, err_len);

    if (stage == RHI_STAGE_PIXEL && uses_d3d11()) {
        const char *v, *ins, *st, *pre;
        const bool match = match_material_sites(stage, source->name, source->hlsl, &v, &ins, &st, &pre);
        RhiShader *stock = __real_rhi_shader_create(stage, source, err, err_len);
        if (stock && match) d3d11_coats_record(stock, source);
        return stock;
    }

    size_t out_len = 0;
    char *hlsl = build_instrumented_hlsl(stage, source->name, source->hlsl, source->len, 0, &out_len);
    if (!hlsl) return __real_rhi_shader_create(stage, source, err, err_len);

    RhiShaderSource instrumented = *source;
    instrumented.hlsl = hlsl;
    instrumented.len = out_len;
    RhiShader *shader = __real_rhi_shader_create(stage, &instrumented, err, err_len);
    free(hlsl);
    if (shader) return shader;

    static bool warned;
    if (!warned) {
        warned = true;
        fprintf(stderr, "CITH Co-op: %s material shader failed, using stock shading: %s\n",
                source->name, err && err_len ? err : "no compiler log");
    }
    return __real_rhi_shader_create(stage, source, err, err_len);
}

/* ---- First-Run Parallel Shader Pre-Compilation ----------------------------------------- */

#ifndef _WIN32
#define PAL_VK_STR2(x) #x
#define PAL_VK_STR(x)  PAL_VK_STR2(x)
#define PAL_VK_CACHE_TAG "vulkan-dxc-2-b" PAL_VK_STR(RHI_VK_PS_UNIFORM_BASE) \
                         "-t" PAL_VK_STR(RHI_VK_TEXTURE_BASE) "-s" PAL_VK_STR(RHI_VK_SAMPLER_BASE)
#endif

typedef struct {
    uint32_t stage;
    char *hlsl_owned;
    RhiShaderSource src;
    char name_buf[48];
    char label[64];
} PrecompileJob;

static bool precompile_backend_supported(const char **tag_out)
{
    const char *sc = getenv("RECOMP_SHADER_CACHE");
    if (sc && (strcmp(sc, "0") == 0 || strcmp(sc, "off") == 0 || strcmp(sc, "OFF") == 0))
        return false;
#ifdef _WIN32
    const char *rhi = getenv("RECOMP_RHI");
    if (rhi && strcmp(rhi, "vulkan") == 0)
        return false;
    *tag_out = PAL_D3D11_CACHE_TAG;
    return true;
#else
    *tag_out = PAL_VK_CACHE_TAG;
    return true;
#endif
}

static void add_precompile_job(PrecompileJob *jobs, unsigned *count, unsigned cap,
                               uint32_t stage, char *hlsl_owned, const char *hlsl_const,
                               size_t len, const char *name, const char *entry,
                               const char *target, int optimize, const char *label)
{
    if (*count >= cap) {
        free(hlsl_owned);
        return;
    }
    PrecompileJob *j = &jobs[(*count)++];
    memset(j, 0, sizeof *j);
    j->stage = stage;
    j->hlsl_owned = hlsl_owned;
    snprintf(j->name_buf, sizeof j->name_buf, "%s", name);
    snprintf(j->label, sizeof j->label, "%s", label);
    j->src.hlsl = hlsl_owned ? hlsl_owned : hlsl_const;
    j->src.len = len;
    j->src.name = j->name_buf;
    j->src.entry = entry;
    j->src.target = target;
    j->src.optimize = optimize;
}

static unsigned build_precompile_jobs(PrecompileJob *jobs, unsigned cap)
{
    static const uint32_t ffp_sigs[3] = { 0x000u, 0x100u, 0x200u };
    static const char *const sig_names[3] = { "Standard", "Alpha Test", "Alpha Kill" };
    unsigned count = 0;

    const char *vs_raw = NULL;
    d3d8_ffp_build_sources(0, &vs_raw, NULL, 0);

#ifdef _WIN32
    /* Schedule heaviest FXC skins first (coat 2 & 9) for ideal multi-core load balance. */
    static const unsigned coat_order[D3D11_COAT_PALETTES] = { 2, 9, 8, 5, 3, 4, 7, 1, 6 };
    char *ps_raw[3] = { NULL, NULL, NULL };
    size_t ps_len[3] = { 0, 0, 0 };
    for (unsigned s = 0; s < 3; ++s) {
        ps_raw[s] = (char *)malloc(32768);
        if (ps_raw[s]) {
            d3d8_ffp_build_sources(ffp_sigs[s], NULL, ps_raw[s], 32768);
            ps_len[s] = strlen(ps_raw[s]);
        }
    }
    for (unsigned k = 0; k < D3D11_COAT_PALETTES; ++k) {
        unsigned pal = coat_order[k];
        for (unsigned s = 0; s < 3; ++s) {
            if (!ps_raw[s]) continue;
            size_t out_len = 0;
            char *inst = build_instrumented_hlsl(RHI_STAGE_PIXEL, "ps_ffp",
                                                 ps_raw[s], ps_len[s], pal, &out_len);
            if (!inst) continue;
            char nm[48], lbl[64];
            snprintf(nm, sizeof nm, "ps_ffp_cith%u", pal);
            snprintf(lbl, sizeof lbl, "Skin %u Shader (%s)", pal, sig_names[s]);
            add_precompile_job(jobs, &count, cap, RHI_STAGE_PIXEL, inst, NULL, out_len,
                               nm, "main", "ps_5_0", 0, lbl);
        }
    }
    for (unsigned s = 0; s < 3; ++s) {
        if (!ps_raw[s]) continue;
        char lbl[64];
        snprintf(lbl, sizeof lbl, "Core Pixel Shader (%s)", sig_names[s]);
        add_precompile_job(jobs, &count, cap, RHI_STAGE_PIXEL, ps_raw[s], NULL, ps_len[s],
                           "ps_ffp", "main", "ps_5_0", 0, lbl);
    }
#else
    for (unsigned s = 0; s < 3; ++s) {
        char *raw = (char *)malloc(32768);
        if (!raw) continue;
        d3d8_ffp_build_sources(ffp_sigs[s], NULL, raw, 32768);
        size_t rlen = strlen(raw);
        size_t out_len = 0;
        char *inst = build_instrumented_hlsl(RHI_STAGE_PIXEL, "ps_ffp", raw, rlen, 0, &out_len);
        free(raw);
        if (!inst) continue;
        char lbl[64];
        snprintf(lbl, sizeof lbl, "Skin & Core Shader (%s)", sig_names[s]);
        add_precompile_job(jobs, &count, cap, RHI_STAGE_PIXEL, inst, NULL, out_len,
                           "ps_ffp", "main", "ps_5_0", 0, lbl);
    }
#endif

    if (vs_raw) {
        size_t vs_len = 0;
        char *vs_inst = build_instrumented_hlsl(RHI_STAGE_VERTEX, "vs_ffp",
                                                vs_raw, strlen(vs_raw), 0, &vs_len);
        if (vs_inst) {
            add_precompile_job(jobs, &count, cap, RHI_STAGE_VERTEX, vs_inst, NULL, vs_len,
                               "vs_ffp", "main", "vs_5_0", 0, "Core Vertex Shader");
        }
    }
    add_precompile_job(jobs, &count, cap, RHI_STAGE_PIXEL, NULL, rescue_hlsl,
                       sizeof rescue_hlsl - 1, "ps_cith_rescue_shell", "main", "ps_4_0", 1,
                       "Co-op Rescue Bubble Shader");
    add_precompile_job(jobs, &count, cap, RHI_STAGE_PIXEL, NULL, world_text_hlsl,
                       sizeof world_text_hlsl - 1, "ps_cith_world_text", "main", "ps_4_0", 1,
                       "Co-op Nameplate Shader");
    return count;
}

static void free_precompile_jobs(PrecompileJob *jobs, unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        free(jobs[i].hlsl_owned);
}

static bool job_is_cached(const PrecompileJob *j, const char *tag)
{
    void *blob = NULL;
    size_t bytes = 0;
    if (rhi_shader_cache_get(&j->src, tag, &blob, &bytes)) {
        free(blob);
        return true;
    }
    return false;
}

unsigned pal_gpu_count_missing_shaders(void)
{
    const char *tag = NULL;
    if (!precompile_backend_supported(&tag)) return 0;
    recomp_config_set_title(0x56550028u);

    PrecompileJob jobs[48];
    unsigned total = build_precompile_jobs(jobs, 48);
    unsigned missing = 0;
    for (unsigned i = 0; i < total; ++i) {
        if (!job_is_cached(&jobs[i], tag)) missing++;
    }
    free_precompile_jobs(jobs, total);
    return missing;
}

#ifdef _WIN32
typedef struct {
    PrecompileJob *jobs;
    unsigned count;
    const char *tag;
    volatile LONG next_idx;
    volatile LONG done_count;
    volatile int *cancel_flag;
    CRITICAL_SECTION cb_cs;
    PalShaderPrecompileProgressFn cb;
    void *ctx;
} WinPrecompilePool;

static DWORD WINAPI win_precompile_worker(LPVOID userdata)
{
    WinPrecompilePool *pool = (WinPrecompilePool *)userdata;
    for (;;) {
        if (pool->cancel_flag && *pool->cancel_flag) return 0;
        LONG idx = InterlockedIncrement(&pool->next_idx) - 1;
        if (idx < 0 || (unsigned)idx >= pool->count) return 0;

        PrecompileJob *j = &pool->jobs[idx];
        ID3DBlob *code = NULL, *errors = NULL;
        HRESULT hr = D3DCompile(j->src.hlsl, (SIZE_T)j->src.len, j->src.name,
                                NULL, NULL, j->src.entry, j->src.target,
                                j->src.optimize ? D3DCOMPILE_OPTIMIZATION_LEVEL3 : 0, 0,
                                &code, &errors);
        if (errors) errors->lpVtbl->Release(errors);
        if (SUCCEEDED(hr) && code) {
            rhi_shader_cache_put(&j->src, pool->tag,
                                 code->lpVtbl->GetBufferPointer(code),
                                 code->lpVtbl->GetBufferSize(code));
            code->lpVtbl->Release(code);
        }

        LONG done = InterlockedIncrement(&pool->done_count);
        if (pool->cb) {
            EnterCriticalSection(&pool->cb_cs);
            pool->cb((unsigned)done, pool->count, j->label, pool->ctx);
            LeaveCriticalSection(&pool->cb_cs);
        }
    }
}
#endif

void pal_gpu_precompile_shaders(PalShaderPrecompileProgressFn cb, void *ctx,
                                volatile int *cancel_flag)
{
    const char *tag = NULL;
    if (!precompile_backend_supported(&tag)) return;
    recomp_config_set_title(0x56550028u);

    PrecompileJob all_jobs[48];
    unsigned all_count = build_precompile_jobs(all_jobs, 48);

    /* Filter to only shaders not already cached on disk. */
    PrecompileJob todo[48];
    unsigned todo_count = 0;
    for (unsigned i = 0; i < all_count; ++i) {
        if (job_is_cached(&all_jobs[i], tag)) {
            free(all_jobs[i].hlsl_owned);
        } else {
            todo[todo_count++] = all_jobs[i];
        }
    }
    if (todo_count == 0) return;

    if (cb) cb(0, todo_count, todo[0].label, ctx);

#ifdef _WIN32
    WinPrecompilePool pool;
    memset(&pool, 0, sizeof pool);
    pool.jobs = todo;
    pool.count = todo_count;
    pool.tag = tag;
    pool.cancel_flag = cancel_flag;
    pool.cb = cb;
    pool.ctx = ctx;
    InitializeCriticalSection(&pool.cb_cs);

    SYSTEM_INFO si;
    GetSystemInfo(&si);
    unsigned nthreads = si.dwNumberOfProcessors > 0 ? (unsigned)si.dwNumberOfProcessors : 4u;
    if (nthreads > 8u) nthreads = 8u;
    if (nthreads > todo_count) nthreads = todo_count;

    HANDLE workers[8] = {0};
    unsigned spawned = 0;
    for (unsigned t = 0; t < nthreads; ++t) {
        HANDLE h = CreateThread(NULL, 0, win_precompile_worker, &pool, 0, NULL);
        if (h) workers[spawned++] = h;
    }
    if (spawned > 0) {
        WaitForMultipleObjects(spawned, workers, TRUE, INFINITE);
        for (unsigned t = 0; t < spawned; ++t) CloseHandle(workers[t]);
    } else {
        win_precompile_worker(&pool);
    }
    DeleteCriticalSection(&pool.cb_cs);
#else
    for (unsigned i = 0; i < todo_count; ++i) {
        if (cancel_flag && *cancel_flag) break;
        if (cb) cb(i, todo_count, todo[i].label, ctx);
        uint32_t *spirv = NULL;
        size_t bytes = 0;
        char err[256] = {0};
        if (rhi_vk_dxc_compile(todo[i].stage, &todo[i].src, &spirv, &bytes, err, sizeof err) &&
            spirv && bytes >= 20) {
            rhi_shader_cache_put(&todo[i].src, tag, spirv, bytes);
        }
        free(spirv);
        if (cb) cb(i + 1, todo_count, todo[i].label, ctx);
    }
#endif

    free_precompile_jobs(todo, todo_count);
}
