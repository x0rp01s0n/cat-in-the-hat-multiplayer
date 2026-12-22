#include "cith_va_map.h"
#include "hle.h"
#include "input_bindings.h"
#include "sound_menu.h"

HLE_ORIGINAL(CITH_TitleScreenInit);
HLE_IMPORT_VAR(CITH_ActivePad);
HLE_IMPORT_VAR(CITH_PadAwaitingStart);

enum {
    TITLE_FRESH_START_RETURN = CITH_VA_00146F54,
    TITLE_FRESH_A_RETURN = CITH_VA_00146F72,
};

static RECOMP_TLS uint32_t last_title_key;
static RECOMP_TLS int title_initialized;

HLE_EXPORT(CITH_TitleScreenInit)
{
    cith_sound_settings_tick(0);
    HLE_CALL_ORIGINAL(CITH_TitleScreenInit);
    /* A key used to skip a preceding movie must not also dismiss the title. */
    last_title_key = recomp_bindings_title_key_generation();
    title_initialized = 1;
}

int cith_title_press_any(uint32_t return_pc)
{
    /* Keep the two stock controller release-latch queries unchanged. */
    if (!title_initialized ||
        (return_pc != TITLE_FRESH_START_RETURN && return_pc != TITLE_FRESH_A_RETURN))
        return 0;
    if (cith_display_reopen_pending()) {
        if (!(recomp_bindings_present_mask() & 1u))
            return 0;
        int8_t *active_pad = HLE_PTR(hle_var_CITH_ActivePad);
        if (*active_pad == -1) {
            *active_pad = 0;
            HLE_MEM32(hle_var_CITH_PadAwaitingStart) = 0;
        }
        return 1;
    }
    const uint32_t generation = recomp_bindings_title_key_generation();
    if (generation == last_title_key || !(recomp_bindings_present_mask() & 1u))
        return 0;
    last_title_key = generation;
    /* A real A/Start ordinarily claims the ready pad in the stock input loop. */
    int8_t *active_pad = HLE_PTR(hle_var_CITH_ActivePad);
    if (*active_pad == -1) {
        *active_pad = 0;
        HLE_MEM32(hle_var_CITH_PadAwaitingStart) = 0;
    }
    return 1;
}
