#ifndef CITH_PS2_PAL_BRIDGE_H
#define CITH_PS2_PAL_BRIDGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Minimal spinlock + ticks shim for compiling coop/pal-nickname.c and
 * coop/pal-join-address.c directly into cith-ps2 without pulling in SDL3. */
typedef volatile int SDL_SpinLock;

static inline void SDL_LockSpinlock(SDL_SpinLock *lock)
{
    while (__sync_lock_test_and_set(lock, 1)) {}
}

static inline void SDL_UnlockSpinlock(SDL_SpinLock *lock)
{
    __sync_lock_release(lock);
}

#ifndef SDL_GetTicks
#define SDL_GetTicks() pal_monotonic_ms()
#endif

/* Win32-compatible text-input hook constants shared with pal-nickname.c and
 * pal-join-address.c so both targets run the exact same text editor state machine. */
#if !defined(WM_KEYDOWN) /* <windows.h> is not included next to raylib; define the values ourselves */
enum {
    WM_KEYDOWN = 0x0100,
    WM_CHAR    = 0x0102,
    VK_BACK    = 0x08,
    VK_TAB     = 0x09,
    VK_RETURN  = 0x0D,
    VK_SHIFT   = 0x10,
    VK_CONTROL = 0x11,
    VK_ESCAPE  = 0x1B,
    VK_END     = 0x23,
    VK_HOME    = 0x24,
    VK_LEFT    = 0x25,
    VK_UP      = 0x26,
    VK_RIGHT   = 0x27,
    VK_DOWN    = 0x28,
    VK_DELETE  = 0x2E,
};
#endif

#ifndef _WIN32
int16_t GetKeyState(int vk);
int16_t GetAsyncKeyState(int vk);
#endif

void recomp_set_win32_text_hook(int (*hook)(uint32_t msg, uint32_t wp, uint32_t lp));
uint32_t recomp_bindings_menu_keys(void);
bool cith_ps2_get_clipboard(char *out, size_t cap);
bool cith_ps2_set_clipboard(const char *text);

/* World-text BMPFONT bridge for coop/pal-world-text.c on PS2. */
bool cith_ps2_world_text_font_ready(uint32_t *out_texture);
uint8_t cith_ps2_world_text_font_height(void);
void cith_ps2_world_text_read_glyph(unsigned char ch, float out_uv[4],
                                    uint8_t *out_advance, uint8_t *out_height);
void cith_ps2_world_text_projection(float out_proj[16]);

#ifdef __cplusplus
}
#endif

#endif /* CITH_PS2_PAL_BRIDGE_H */
