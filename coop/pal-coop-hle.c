/* Cross-platform Co-op hook bridge: replaces ELF-only -Wl,--wrap= with
 * DirectXbox-Recomp native HLE_EXPORT / HLE_ORIGINAL thunks and toolkit hooks.
 *
 * tools.recomp scans this file with a regex for literal HLE_EXPORT(...) and
 * HLE_ORIGINAL(...) declarations, so each wrapped guest routine is listed
 * explicitly rather than generated through a C preprocessor macro.
 */
#include "pal-hooks.h"
#include "hle.h"
#include "rhi.h"

#include <stdint.h>

/* ---- Toolkit hook bridges (RHI, D3D8, menu clicks) ---- */

int recomp_real_menu_take_click(float *x, float *y);
void recomp_set_menu_click_hook(int (*hook)(float *x, float *y, int (*next)(float *, float *)));
void recomp_set_d3d_swap_hook(void (*hook)(void (*next)(void)));
void recomp_set_d3d_draw_indexed_hook(void (*hook)(void (*next)(void)));

RhiShader *__wrap_rhi_shader_create(uint32_t stage, const RhiShaderSource *source, char *err, size_t err_len);
void __wrap_rhi_device_destroy(void);
void __wrap_rhi_set_shader(uint32_t stage, RhiShader *shader);
void __wrap_rhi_set_blend_state(RhiBlendState *state, const float factor[4], uint32_t mask);
int __wrap_recomp_menu_take_click(float *x, float *y);
void __wrap_hle_D3DDevice_Swap(void);
void __wrap_hle_D3DDevice_DrawIndexedVertices(void);

RhiShader *__real_rhi_shader_create(uint32_t stage, const RhiShaderSource *source, char *err, size_t err_len)
{
    return rhi_real_shader_create(stage, source, err, err_len);
}
void __real_rhi_device_destroy(void) { rhi_real_device_destroy(); }
void __real_rhi_set_shader(uint32_t stage, RhiShader *shader) { rhi_real_set_shader(stage, shader); }
void __real_rhi_set_blend_state(RhiBlendState *state, const float factor[4], uint32_t mask)
{
    rhi_real_set_blend_state(state, factor, mask);
}
int __real_recomp_menu_take_click(float *x, float *y) { return recomp_real_menu_take_click(x, y); }

static RECOMP_TLS void (*g_next_d3d_swap)(void);
static RECOMP_TLS void (*g_next_d3d_draw_indexed)(void);

void __real_hle_D3DDevice_Swap(void)
{
    if (g_next_d3d_swap) g_next_d3d_swap();
}

void __real_hle_D3DDevice_DrawIndexedVertices(void)
{
    if (g_next_d3d_draw_indexed) g_next_d3d_draw_indexed();
}

static RhiShader *bridge_rhi_shader_create(uint32_t stage, const RhiShaderSource *src, char *err, size_t err_len,
                                           RhiShader *(*next)(uint32_t, const RhiShaderSource *, char *, size_t))
{
    (void)next;
    return __wrap_rhi_shader_create(stage, src, err, err_len);
}

static void bridge_rhi_device_destroy(void (*next)(void))
{
    (void)next;
    __wrap_rhi_device_destroy();
}

static void bridge_rhi_set_shader(uint32_t stage, RhiShader *shader, void (*next)(uint32_t, RhiShader *))
{
    (void)next;
    __wrap_rhi_set_shader(stage, shader);
}

static void bridge_rhi_set_blend_state(RhiBlendState *state, const float factor[4], uint32_t mask,
                                       void (*next)(RhiBlendState *, const float[4], uint32_t))
{
    (void)next;
    __wrap_rhi_set_blend_state(state, factor, mask);
}

static int bridge_menu_click(float *x, float *y, int (*next)(float *, float *))
{
    (void)next;
    return __wrap_recomp_menu_take_click(x, y);
}

static void bridge_d3d_swap(void (*next)(void))
{
    void (*prev)(void) = g_next_d3d_swap;
    g_next_d3d_swap = next;
    __wrap_hle_D3DDevice_Swap();
    g_next_d3d_swap = prev;
}

static void bridge_d3d_draw_indexed(void (*next)(void))
{
    void (*prev)(void) = g_next_d3d_draw_indexed;
    g_next_d3d_draw_indexed = next;
    __wrap_hle_D3DDevice_DrawIndexedVertices();
    g_next_d3d_draw_indexed = prev;
}

void pal_coop_install_hooks(void)
{
    static const RhiHooks hooks = {
        .shader_create = bridge_rhi_shader_create,
        .device_destroy = bridge_rhi_device_destroy,
        .set_shader = bridge_rhi_set_shader,
        .set_blend_state = bridge_rhi_set_blend_state,
    };
    rhi_set_hooks(&hooks);
    recomp_set_menu_click_hook(bridge_menu_click);
    recomp_set_d3d_swap_hook(bridge_d3d_swap);
    recomp_set_d3d_draw_indexed_hook(bridge_d3d_draw_indexed);
}

/* ---- 51 guest sub_XXXXXXXX hooks via native HLE_EXPORT / HLE_ORIGINAL ----
 *
 * Each generated thunk runs `hle_CITH_Coop_sub_XXXXXXXX(); g_esp += 4;`.
 * Meanwhile, the existing __wrap_sub_XXXXXXXX() implementations expect lifted
 * sub_XXXXXXXX ABI where __real_sub_XXXXXXXX() (or an early return) consumes
 * the guest return address on g_esp. Saving and restoring g_esp across
 * __wrap_sub_XXXXXXXX() preserves exact ABI parity with -Wl,--wrap= for both
 * pass-through and early-return paths, and lets __real_sub_XXXXXXXX() be called
 * freely even from synthetic guest stack frames.
 */

static inline void invoke_orig(void (*fn)(void))
{
    g_hle_original_depth++;
    fn();
    g_hle_original_depth--;
}

static inline void invoke_wrap(void (*fn)(void))
{
    const uint32_t saved_esp = g_esp;
    fn();
    g_esp = saved_esp;
}

HLE_ORIGINAL(CITH_Coop_sub_0001A270);
void __wrap_sub_0001A270(void);
void __real_sub_0001A270(void) { invoke_orig(hle_original_CITH_Coop_sub_0001A270); }
HLE_EXPORT(CITH_Coop_sub_0001A270) { invoke_wrap(__wrap_sub_0001A270); }

HLE_ORIGINAL(CITH_Coop_sub_0001AF90);
void __wrap_sub_0001AF90(void);
void __real_sub_0001AF90(void) { invoke_orig(hle_original_CITH_Coop_sub_0001AF90); }
HLE_EXPORT(CITH_Coop_sub_0001AF90) { invoke_wrap(__wrap_sub_0001AF90); }

HLE_ORIGINAL(CITH_Coop_sub_0001BFB0);
void __wrap_sub_0001BFB0(void);
void __real_sub_0001BFB0(void) { invoke_orig(hle_original_CITH_Coop_sub_0001BFB0); }
HLE_EXPORT(CITH_Coop_sub_0001BFB0) { invoke_wrap(__wrap_sub_0001BFB0); }

HLE_ORIGINAL(CITH_Coop_sub_0002C520);
void __wrap_sub_0002C520(void);
void __real_sub_0002C520(void) { invoke_orig(hle_original_CITH_Coop_sub_0002C520); }
HLE_EXPORT(CITH_Coop_sub_0002C520) { invoke_wrap(__wrap_sub_0002C520); }

HLE_ORIGINAL(CITH_Coop_sub_0002D6D0);
void __wrap_sub_0002D6D0(void);
void __real_sub_0002D6D0(void) { invoke_orig(hle_original_CITH_Coop_sub_0002D6D0); }
HLE_EXPORT(CITH_Coop_sub_0002D6D0) { invoke_wrap(__wrap_sub_0002D6D0); }

HLE_ORIGINAL(CITH_Coop_sub_0002D9F0);
void __wrap_sub_0002D9F0(void);
void __real_sub_0002D9F0(void) { invoke_orig(hle_original_CITH_Coop_sub_0002D9F0); }
HLE_EXPORT(CITH_Coop_sub_0002D9F0) { invoke_wrap(__wrap_sub_0002D9F0); }

HLE_ORIGINAL(CITH_Coop_sub_00038FA0);
void __wrap_sub_00038FA0(void);
void __real_sub_00038FA0(void) { invoke_orig(hle_original_CITH_Coop_sub_00038FA0); }
HLE_EXPORT(CITH_Coop_sub_00038FA0) { invoke_wrap(__wrap_sub_00038FA0); }

HLE_ORIGINAL(CITH_Coop_sub_0003A740);
void __wrap_sub_0003A740(void);
void __real_sub_0003A740(void) { invoke_orig(hle_original_CITH_Coop_sub_0003A740); }
HLE_EXPORT(CITH_Coop_sub_0003A740) { invoke_wrap(__wrap_sub_0003A740); }

HLE_ORIGINAL(CITH_Coop_sub_00042710);
void __wrap_sub_00042710(void);
void __real_sub_00042710(void) { invoke_orig(hle_original_CITH_Coop_sub_00042710); }
HLE_EXPORT(CITH_Coop_sub_00042710) { invoke_wrap(__wrap_sub_00042710); }

HLE_ORIGINAL(CITH_Coop_sub_000429A0);
void __wrap_sub_000429A0(void);
void __real_sub_000429A0(void) { invoke_orig(hle_original_CITH_Coop_sub_000429A0); }
HLE_EXPORT(CITH_Coop_sub_000429A0) { invoke_wrap(__wrap_sub_000429A0); }

HLE_ORIGINAL(CITH_Coop_sub_00042BA0);
void __wrap_sub_00042BA0(void);
void __real_sub_00042BA0(void) { invoke_orig(hle_original_CITH_Coop_sub_00042BA0); }
HLE_EXPORT(CITH_Coop_sub_00042BA0) { invoke_wrap(__wrap_sub_00042BA0); }

HLE_ORIGINAL(CITH_Coop_sub_00043960);
void __wrap_sub_00043960(void);
void __real_sub_00043960(void) { invoke_orig(hle_original_CITH_Coop_sub_00043960); }
HLE_EXPORT(CITH_Coop_sub_00043960) { invoke_wrap(__wrap_sub_00043960); }

HLE_ORIGINAL(CITH_Coop_sub_00046070);
void __wrap_sub_00046070(void);
void __real_sub_00046070(void) { invoke_orig(hle_original_CITH_Coop_sub_00046070); }
HLE_EXPORT(CITH_Coop_sub_00046070) { invoke_wrap(__wrap_sub_00046070); }

HLE_ORIGINAL(CITH_Coop_sub_00047F80);
void __wrap_sub_00047F80(void);
void __real_sub_00047F80(void) { invoke_orig(hle_original_CITH_Coop_sub_00047F80); }
HLE_EXPORT(CITH_Coop_sub_00047F80) { invoke_wrap(__wrap_sub_00047F80); }

HLE_ORIGINAL(CITH_Coop_sub_000481C0);
void __wrap_sub_000481C0(void);
void __real_sub_000481C0(void) { invoke_orig(hle_original_CITH_Coop_sub_000481C0); }
HLE_EXPORT(CITH_Coop_sub_000481C0) { invoke_wrap(__wrap_sub_000481C0); }

HLE_ORIGINAL(CITH_Coop_sub_00048380);
void __wrap_sub_00048380(void);
void __real_sub_00048380(void) { invoke_orig(hle_original_CITH_Coop_sub_00048380); }
HLE_EXPORT(CITH_Coop_sub_00048380) { invoke_wrap(__wrap_sub_00048380); }

HLE_ORIGINAL(CITH_Coop_sub_00048DB0);
void __wrap_sub_00048DB0(void);
void __real_sub_00048DB0(void) { invoke_orig(hle_original_CITH_Coop_sub_00048DB0); }
HLE_EXPORT(CITH_Coop_sub_00048DB0) { invoke_wrap(__wrap_sub_00048DB0); }

HLE_ORIGINAL(CITH_Coop_sub_00048E10);
void __wrap_sub_00048E10(void);
void __real_sub_00048E10(void) { invoke_orig(hle_original_CITH_Coop_sub_00048E10); }
HLE_EXPORT(CITH_Coop_sub_00048E10) { invoke_wrap(__wrap_sub_00048E10); }

HLE_ORIGINAL(CITH_Coop_sub_00048E80);
void __wrap_sub_00048E80(void);
void __real_sub_00048E80(void) { invoke_orig(hle_original_CITH_Coop_sub_00048E80); }
HLE_EXPORT(CITH_Coop_sub_00048E80) { invoke_wrap(__wrap_sub_00048E80); }

HLE_ORIGINAL(CITH_Coop_sub_00055B40);
void __wrap_sub_00055B40(void);
void __real_sub_00055B40(void) { invoke_orig(hle_original_CITH_Coop_sub_00055B40); }
HLE_EXPORT(CITH_Coop_sub_00055B40) { invoke_wrap(__wrap_sub_00055B40); }

HLE_ORIGINAL(CITH_Coop_sub_00058960);
void __wrap_sub_00058960(void);
void __real_sub_00058960(void) { invoke_orig(hle_original_CITH_Coop_sub_00058960); }
HLE_EXPORT(CITH_Coop_sub_00058960) { invoke_wrap(__wrap_sub_00058960); }

HLE_ORIGINAL(CITH_Coop_sub_00058F30);
void __wrap_sub_00058F30(void);
void __real_sub_00058F30(void) { invoke_orig(hle_original_CITH_Coop_sub_00058F30); }
HLE_EXPORT(CITH_Coop_sub_00058F30) { invoke_wrap(__wrap_sub_00058F30); }

HLE_ORIGINAL(CITH_Coop_sub_00076860);
void __wrap_sub_00076860(void);
void __real_sub_00076860(void) { invoke_orig(hle_original_CITH_Coop_sub_00076860); }
HLE_EXPORT(CITH_Coop_sub_00076860) { invoke_wrap(__wrap_sub_00076860); }

HLE_ORIGINAL(CITH_Coop_sub_000792E0);
void __wrap_sub_000792E0(void);
void __real_sub_000792E0(void) { invoke_orig(hle_original_CITH_Coop_sub_000792E0); }
HLE_EXPORT(CITH_Coop_sub_000792E0) { invoke_wrap(__wrap_sub_000792E0); }

HLE_ORIGINAL(CITH_Coop_sub_0007B4D0);
void __wrap_sub_0007B4D0(void);
void __real_sub_0007B4D0(void) { invoke_orig(hle_original_CITH_Coop_sub_0007B4D0); }
HLE_EXPORT(CITH_Coop_sub_0007B4D0) { invoke_wrap(__wrap_sub_0007B4D0); }

HLE_ORIGINAL(CITH_Coop_sub_0007C250);
void __wrap_sub_0007C250(void);
void __real_sub_0007C250(void) { invoke_orig(hle_original_CITH_Coop_sub_0007C250); }
HLE_EXPORT(CITH_Coop_sub_0007C250) { invoke_wrap(__wrap_sub_0007C250); }

HLE_ORIGINAL(CITH_Coop_sub_0007E810);
void __wrap_sub_0007E810(void);
void __real_sub_0007E810(void) { invoke_orig(hle_original_CITH_Coop_sub_0007E810); }
HLE_EXPORT(CITH_Coop_sub_0007E810) { invoke_wrap(__wrap_sub_0007E810); }

HLE_ORIGINAL(CITH_Coop_sub_0008AC30);
void __wrap_sub_0008AC30(void);
void __real_sub_0008AC30(void) { invoke_orig(hle_original_CITH_Coop_sub_0008AC30); }
HLE_EXPORT(CITH_Coop_sub_0008AC30) { invoke_wrap(__wrap_sub_0008AC30); }

HLE_ORIGINAL(CITH_Coop_sub_00091830);
void __wrap_sub_00091830(void);
void __real_sub_00091830(void) { invoke_orig(hle_original_CITH_Coop_sub_00091830); }
HLE_EXPORT(CITH_Coop_sub_00091830) { invoke_wrap(__wrap_sub_00091830); }

HLE_ORIGINAL(CITH_Coop_sub_0009D210);
void __wrap_sub_0009D210(void);
void __real_sub_0009D210(void) { invoke_orig(hle_original_CITH_Coop_sub_0009D210); }
HLE_EXPORT(CITH_Coop_sub_0009D210) { invoke_wrap(__wrap_sub_0009D210); }

HLE_ORIGINAL(CITH_Coop_sub_000A80A0);
void __wrap_sub_000A80A0(void);
void __real_sub_000A80A0(void) { invoke_orig(hle_original_CITH_Coop_sub_000A80A0); }
HLE_EXPORT(CITH_Coop_sub_000A80A0) { invoke_wrap(__wrap_sub_000A80A0); }

HLE_ORIGINAL(CITH_Coop_sub_000AE480);
void __wrap_sub_000AE480(void);
void __real_sub_000AE480(void) { invoke_orig(hle_original_CITH_Coop_sub_000AE480); }
HLE_EXPORT(CITH_Coop_sub_000AE480) { invoke_wrap(__wrap_sub_000AE480); }

HLE_ORIGINAL(CITH_Coop_sub_000B0DE0);
void __wrap_sub_000B0DE0(void);
void __real_sub_000B0DE0(void) { invoke_orig(hle_original_CITH_Coop_sub_000B0DE0); }
HLE_EXPORT(CITH_Coop_sub_000B0DE0) { invoke_wrap(__wrap_sub_000B0DE0); }

HLE_ORIGINAL(CITH_Coop_sub_000B2DD0);
void __wrap_sub_000B2DD0(void);
void __real_sub_000B2DD0(void) { invoke_orig(hle_original_CITH_Coop_sub_000B2DD0); }
HLE_EXPORT(CITH_Coop_sub_000B2DD0) { invoke_wrap(__wrap_sub_000B2DD0); }

HLE_ORIGINAL(CITH_Coop_sub_000B4730);
void __wrap_sub_000B4730(void);
void __real_sub_000B4730(void) { invoke_orig(hle_original_CITH_Coop_sub_000B4730); }
HLE_EXPORT(CITH_Coop_sub_000B4730) { invoke_wrap(__wrap_sub_000B4730); }

HLE_ORIGINAL(CITH_Coop_sub_000B99E0);
void __wrap_sub_000B99E0(void);
void __real_sub_000B99E0(void) { invoke_orig(hle_original_CITH_Coop_sub_000B99E0); }
HLE_EXPORT(CITH_Coop_sub_000B99E0) { invoke_wrap(__wrap_sub_000B99E0); }

HLE_ORIGINAL(CITH_Coop_sub_000BB7E0);
void __wrap_sub_000BB7E0(void);
void __real_sub_000BB7E0(void) { invoke_orig(hle_original_CITH_Coop_sub_000BB7E0); }
HLE_EXPORT(CITH_Coop_sub_000BB7E0) { invoke_wrap(__wrap_sub_000BB7E0); }

HLE_ORIGINAL(CITH_Coop_sub_000C10D0);
void __wrap_sub_000C10D0(void);
void __real_sub_000C10D0(void) { invoke_orig(hle_original_CITH_Coop_sub_000C10D0); }
HLE_EXPORT(CITH_Coop_sub_000C10D0) { invoke_wrap(__wrap_sub_000C10D0); }

HLE_ORIGINAL(CITH_Coop_sub_000C1C40);
void __wrap_sub_000C1C40(void);
void __real_sub_000C1C40(void) { invoke_orig(hle_original_CITH_Coop_sub_000C1C40); }
HLE_EXPORT(CITH_Coop_sub_000C1C40) { invoke_wrap(__wrap_sub_000C1C40); }

HLE_ORIGINAL(CITH_Coop_sub_000C51A0);
void __wrap_sub_000C51A0(void);
void __real_sub_000C51A0(void) { invoke_orig(hle_original_CITH_Coop_sub_000C51A0); }
HLE_EXPORT(CITH_Coop_sub_000C51A0) { invoke_wrap(__wrap_sub_000C51A0); }

HLE_ORIGINAL(CITH_Coop_sub_000C7520);
void __wrap_sub_000C7520(void);
void __real_sub_000C7520(void) { invoke_orig(hle_original_CITH_Coop_sub_000C7520); }
HLE_EXPORT(CITH_Coop_sub_000C7520) { invoke_wrap(__wrap_sub_000C7520); }

HLE_ORIGINAL(CITH_Coop_sub_000C7EB0);
void __wrap_sub_000C7EB0(void);
void __real_sub_000C7EB0(void) { invoke_orig(hle_original_CITH_Coop_sub_000C7EB0); }
HLE_EXPORT(CITH_Coop_sub_000C7EB0) { invoke_wrap(__wrap_sub_000C7EB0); }

HLE_ORIGINAL(CITH_Coop_sub_000C85A0);
void __wrap_sub_000C85A0(void);
void __real_sub_000C85A0(void) { invoke_orig(hle_original_CITH_Coop_sub_000C85A0); }
HLE_EXPORT(CITH_Coop_sub_000C85A0) { invoke_wrap(__wrap_sub_000C85A0); }

HLE_ORIGINAL(CITH_Coop_sub_000CFA80);
void __wrap_sub_000CFA80(void);
void __real_sub_000CFA80(void) { invoke_orig(hle_original_CITH_Coop_sub_000CFA80); }
HLE_EXPORT(CITH_Coop_sub_000CFA80) { invoke_wrap(__wrap_sub_000CFA80); }

HLE_ORIGINAL(CITH_Coop_sub_000D6610);
void __wrap_sub_000D6610(void);
void __real_sub_000D6610(void) { invoke_orig(hle_original_CITH_Coop_sub_000D6610); }
HLE_EXPORT(CITH_Coop_sub_000D6610) { invoke_wrap(__wrap_sub_000D6610); }

HLE_ORIGINAL(CITH_Coop_sub_000E5440);
void __wrap_sub_000E5440(void);
void __real_sub_000E5440(void) { invoke_orig(hle_original_CITH_Coop_sub_000E5440); }
HLE_EXPORT(CITH_Coop_sub_000E5440) { invoke_wrap(__wrap_sub_000E5440); }

HLE_ORIGINAL(CITH_Coop_sub_000EE9B0);
void __wrap_sub_000EE9B0(void);
void __real_sub_000EE9B0(void) { invoke_orig(hle_original_CITH_Coop_sub_000EE9B0); }
HLE_EXPORT(CITH_Coop_sub_000EE9B0) { invoke_wrap(__wrap_sub_000EE9B0); }

HLE_ORIGINAL(CITH_Coop_sub_0011EE30);
void __wrap_sub_0011EE30(void);
void __real_sub_0011EE30(void) { invoke_orig(hle_original_CITH_Coop_sub_0011EE30); }
HLE_EXPORT(CITH_Coop_sub_0011EE30) { invoke_wrap(__wrap_sub_0011EE30); }

HLE_ORIGINAL(CITH_Coop_sub_00123890);
void __wrap_sub_00123890(void);
void __real_sub_00123890(void) { invoke_orig(hle_original_CITH_Coop_sub_00123890); }
HLE_EXPORT(CITH_Coop_sub_00123890) { invoke_wrap(__wrap_sub_00123890); }

HLE_ORIGINAL(CITH_Coop_sub_00123F50);
void __wrap_sub_00123F50(void);
void __real_sub_00123F50(void) { invoke_orig(hle_original_CITH_Coop_sub_00123F50); }
HLE_EXPORT(CITH_Coop_sub_00123F50) { invoke_wrap(__wrap_sub_00123F50); }

HLE_ORIGINAL(CITH_Coop_sub_00131400);
void __wrap_sub_00131400(void);
void __real_sub_00131400(void) { invoke_orig(hle_original_CITH_Coop_sub_00131400); }
HLE_EXPORT(CITH_Coop_sub_00131400) { invoke_wrap(__wrap_sub_00131400); }

HLE_ORIGINAL(CITH_Coop_sub_00147AB0);
void __wrap_sub_00147AB0(void);
void __real_sub_00147AB0(void) { invoke_orig(hle_original_CITH_Coop_sub_00147AB0); }
HLE_EXPORT(CITH_Coop_sub_00147AB0) { invoke_wrap(__wrap_sub_00147AB0); }

HLE_ORIGINAL(CITH_Coop_sub_00151120);
void __wrap_sub_00151120(void);
void __real_sub_00151120(void) { invoke_orig(hle_original_CITH_Coop_sub_00151120); }
HLE_EXPORT(CITH_Coop_sub_00151120) { invoke_wrap(__wrap_sub_00151120); }

HLE_ORIGINAL(CITH_Coop_sub_00157320);
void __wrap_sub_00157320(void);
void __real_sub_00157320(void) { invoke_orig(hle_original_CITH_Coop_sub_00157320); }
HLE_EXPORT(CITH_Coop_sub_00157320) { invoke_wrap(__wrap_sub_00157320); }
