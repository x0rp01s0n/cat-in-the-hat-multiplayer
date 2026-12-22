#ifndef CITH_PAL_GPU_TINT_H
#define CITH_PAL_GPU_TINT_H

#include <stdbool.h>

enum {
    PAL_MATERIAL_FUR = 1,
    PAL_MATERIAL_ACCENT = 2,
    PAL_MATERIAL_BLACK_ACCENT = 4,
};

/* Scoped to one synchronous Cat draw. Use palette 0 to restore stock color. */
void pal_gpu_material_set(unsigned palette, unsigned mask, const float eye[4], float viewport_height);

/* Applies alpha blending to one synchronous replica mesh draw. */
bool pal_gpu_avatar_fade_begin(float opacity);
void pal_gpu_avatar_fade_end(void);

/* Scoped to the synchronous rescue sprite batch. False means to draw the stock shell. */
bool pal_gpu_rescue_begin(float seconds);
void pal_gpu_rescue_end(void);

/* Scoped to one synchronous glyph/plate batch, never to the stock HUD. */
bool pal_gpu_world_text_begin(void);
void pal_gpu_world_text_end(void);

typedef void (*PalShaderPrecompileProgressFn)(unsigned done, unsigned total,
                                              const char *label, void *ctx);

/* Fast disk-cache check (<2 ms): returns how many core & Co-op skin shaders are
 * not yet cached on disk for the active backend. */
unsigned pal_gpu_count_missing_shaders(void);

/* Pre-compiles all missing core & Co-op skin shaders into rhi_shader_cache across
 * multiple CPU cores (no GPU device required), so every skin renders immediately
 * on first launch with zero stutter or wait. */
void pal_gpu_precompile_shaders(PalShaderPrecompileProgressFn cb, void *ctx,
                                volatile int *cancel_flag);

#endif
