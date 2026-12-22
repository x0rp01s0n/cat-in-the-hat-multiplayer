#include "cith_va_map.h"
#include "hle.h"
#include "pal-env.h"
#include "recomp_types_simd.h"
#include "pal-bonus-stock.h"
#include "pal-bonus-sync.h"
#include "pal-menu.h"
#include "pal-pause.h"
#include "pal-pause-nickname.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

HLE_ORIGINAL(CITH_BonusDoorAccepted);
HLE_ORIGINAL(CITH_BonusFailed);
HLE_ORIGINAL(CITH_BonusCrystal);
HLE_ORIGINAL(CITH_BonusEmptyExit);
HLE_ORIGINAL(CITH_PauseMenuActivate);
#ifdef CITH_UPSTREAM_PAUSE_MENU
void __real_hle_CITH_PauseMenuInit(void);
#else
HLE_ORIGINAL(CITH_BonusPauseInit);
#endif

void __real_hle_CITH_MenuQueueText(void);
void CITH_SUB_0009DDD0(void);

enum {
    CURRENT_ROOM = CITH_VA_00262F0C, CURRENT_LEVEL = CITH_VA_00262F90, REQUESTED_LEVEL = CITH_VA_00262F20,
    EXIT_STATE = CITH_VA_002A0070, BONUS_LOAD = 3, RETURN_LEVEL = CITH_VA_002CE280, GEM_LEDGER = CITH_VA_002CE28C,
    BONUS_EXIT = 9, RESULT_WON = CITH_VA_00262F10, SKIP_RETRY = CITH_VA_00262F18,
    RELOAD_PENDING = CITH_VA_00262F80, EXIT_PROCESSING = CITH_VA_00262F84,
    PAUSE_TABLE = CITH_VA_0029A8AC, ROW_BYTES = 16, SAVE_ROW = 2, QUIT_ROW = 3, SAVE_QUIT_ROW = 6, HIDDEN = 3,
    QUIT_CONFIRM = 0x68,
    RETRY_YES_RETURN = CITH_VA_00016FB5, RETRY_NO_RETURN = CITH_VA_0001706C,
    CONFIRM_CANCEL_RETURN = CITH_VA_000B91BA, CONFIRM_BACK_RETURN = CITH_VA_000B91D2,
    CONFIRM_YES_RETURN = CITH_VA_000B922E, CONFIRM_START_RETURN = CITH_VA_000B9246,
    PAUSE_CANCEL_RETURN = CITH_VA_000B8537, AUDIO_CANCEL_RETURN = CITH_VA_000B973A, CONTROLS_CANCEL_RETURN = CITH_VA_000B992A,
    FAILURE_CALLER = CITH_VA_000436D2, RETURN_CALLER = CITH_VA_000436A1,
};

static struct {
    unsigned level, parent, room, marker;
    bool host, retry_armed, leave_requested, closing_pause;
} group;

static uint32_t pause_labels;
static bool building_pause_table;

static bool trace(void)
{
    const char *option = PAL_ENV(BONUS_TRACE);
    return option && !strcmp(option, "1");
}

static bool managed(void)
{
    return group.level && group.level == HLE_MEM32(CURRENT_LEVEL);
}

void pal_bonus_stock_clear(void)
{
    memset(&group, 0, sizeof group);
}

void pal_bonus_stock_bind(unsigned level, unsigned parent, unsigned room, unsigned marker, bool host)
{
    if (!pal_is_bonus_level(level) || parent < level - 2 || parent >= level || room >= 8 || marker > 255) return;
    if (group.level == level && group.parent == parent && group.room == room && group.marker == marker &&
        group.host == host) return;
    pal_bonus_stock_clear();
    group.level = level;
    group.parent = parent;
    group.room = room;
    group.marker = marker;
    group.host = host;
}

static bool ready_to_exit(void)
{
    if (!managed() || HLE_MEM32(EXIT_STATE) || HLE_MEM32(RELOAD_PENDING) || HLE_MEM32(EXIT_PROCESSING)) return false;
    group.closing_pause = pal_pause_menu_open();
    if (group.closing_pause) pal_pause_nickname_cancel();
    return !group.closing_pause;
}

static void call_stock(void (*function)(void), uint32_t caller, uint32_t arg)
{
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    g_esp -= 8;
    HLE_MEM32(g_esp) = caller;
    HLE_MEM32(g_esp + 4) = arg;
    function();
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
}

bool pal_bonus_stock_retry(void)
{
    if (group.retry_armed) return true;
    if (!ready_to_exit()) return false;
    group.retry_armed = true;
    HLE_MEM32(RESULT_WON) = 0;
    call_stock(hle_original_CITH_BonusFailed, FAILURE_CALLER, 0);
    group.retry_armed = HLE_MEM32(EXIT_STATE) == BONUS_EXIT;
    if (group.retry_armed && trace()) fprintf(stderr, "coop bonus: armed group retry level=%u\n", group.level);
    return group.retry_armed;
}

static bool return_to_door(bool won)
{
    if (!ready_to_exit()) return false;
    uint8_t *origin = HLE_PTR(RETURN_LEVEL);
    origin[0] = (uint8_t)group.parent;
    origin[1] = (uint8_t)group.room;
    origin[2] = (uint8_t)group.marker;
    HLE_MEM32(RESULT_WON) = won;
    HLE_MEM32(SKIP_RETRY) = 1;
    call_stock(CITH_SUB_0009DDD0, RETURN_CALLER, won);
    const bool requested = HLE_MEM32(EXIT_STATE) == BONUS_EXIT;
    if (requested && trace()) fprintf(stderr, "coop bonus: requested group return level=%u target=%u:%u:%u\n",
                                     group.level, group.parent, group.room, group.marker);
    return requested;
}

bool pal_bonus_stock_leave(void)
{
    return return_to_door(false);
}

bool pal_bonus_stock_complete(void)
{
    return return_to_door(true);
}

bool pal_bonus_stock_take_leave_request(void)
{
    const bool requested = group.leave_requested;
    group.leave_requested = false;
    return requested;
}

static unsigned gems(unsigned level)
{
    uint16_t count;
    memcpy(&count, HLE_PTR(GEM_LEDGER + 16 * level), sizeof count);
    return count;
}

HLE_EXPORT(CITH_BonusDoorAccepted)
{
    const unsigned level = HLE_MEM32(CURRENT_LEVEL), room = HLE_MEM32(CURRENT_ROOM);
    const unsigned before = HLE_MEM32(EXIT_STATE);
    const uint8_t *saved_return = HLE_PTR(RETURN_LEVEL);
    HLE_CALL_ORIGINAL(CITH_BonusDoorAccepted);
    const unsigned target = HLE_MEM32(REQUESTED_LEVEL);
    if (before == BONUS_LOAD || HLE_MEM32(EXIT_STATE) != BONUS_LOAD || !pal_is_bonus_level(target)) return;
    if (trace())
        fprintf(stderr, "coop bonus: accepted door level=%u room=%u target=%u return=%u:%u:%u\n",
                level, room, target, saved_return[0], saved_return[1], saved_return[2]);
    pal_bonus_entry(target, saved_return[0], saved_return[1], saved_return[2]);
}

HLE_EXPORT(CITH_BonusFailed)
{
    const unsigned level = HLE_MEM32(CURRENT_LEVEL), room = HLE_MEM32(CURRENT_ROOM);
    if (pal_is_bonus_level(level) && pal_pause_cat_frozen()) return;
    if (managed() && pal_bonus_fail(level)) {
        if (trace()) fprintf(stderr, "coop bonus: held group loss level=%u room=%u\n", level, room);
        return;
    }
    HLE_CALL_ORIGINAL(CITH_BonusFailed);
    /* A crystal exit sets the same stock flag, so the accepted callback identifies the loss. */
    if (trace() && pal_is_bonus_level(level)) fprintf(stderr, "coop bonus: failed level=%u room=%u\n", level, room);
}

HLE_EXPORT(CITH_BonusCrystal)
{
    const unsigned level = HLE_MEM32(CURRENT_LEVEL), room = HLE_MEM32(CURRENT_ROOM);
    if (managed() && pal_bonus_gem(level)) HLE_RETURN(1);
    const bool observe = trace() && pal_is_bonus_level(level);
    const unsigned before = observe ? gems(level) : 0;
    HLE_CALL_ORIGINAL(CITH_BonusCrystal);
    if (observe) fprintf(stderr, "coop bonus: crystal level=%u room=%u gems=%u->%u\n", level, room, before, gems(level));
}

HLE_EXPORT(CITH_BonusEmptyExit)
{
    const unsigned level = HLE_MEM32(CURRENT_LEVEL), room = HLE_MEM32(CURRENT_ROOM);
    if (managed()) HLE_RETURN(0);
    HLE_CALL_ORIGINAL(CITH_BonusEmptyExit);
    if (trace() && pal_is_bonus_level(level)) fprintf(stderr, "coop bonus: empty exit level=%u room=%u\n", level, room);
}

static bool guest_pause_menu(void)
{
    const char *role = getenv("CITH_SESSION_SLOT");
    return (role && !strcmp(role, "2")) || (managed() && !group.host);
}

static void hide_pause_action(uint32_t rows, unsigned index)
{
    const uint32_t row = rows + index * ROW_BYTES;
    HLE_MEM32(row + 4) = HIDDEN;
    HLE_MEM32(row + 12) = 0;
}

static void hide_guest_pause_actions(uint32_t root)
{
    const uint32_t rows = root ? HLE_MEM32(root) : 0;
    if (!rows) return;
    const unsigned count = *(const uint8_t *)HLE_PTR(root + 4);
    if (count > SAVE_ROW) hide_pause_action(rows, SAVE_ROW);
    if (count > QUIT_ROW) hide_pause_action(rows, QUIT_ROW);
    /* Baseline has Save and Quit; the expanded menu has two separate desktop exits. */
    if (count == SAVE_QUIT_ROW + 1) hide_pause_action(rows, SAVE_QUIT_ROW);
}

HLE_EXPORT(CITH_PauseMenuActivate)
{
    HLE_CALL_ORIGINAL(CITH_PauseMenuActivate);
    /* The stock activation callback can rewrite visibility on the root rows. */
    if (!building_pause_table && guest_pause_menu()) hide_guest_pause_actions(HLE_MEM32(PAUSE_TABLE));
}

static void amend_pause_menu(void)
{
    static const char name[] = "Leave Bonus Level";
    static const char question[] = "Leave Bonus Level?";
    const bool guest = guest_pause_menu();
    const bool bonus = managed();
    if (!bonus && !guest) return;
    const uint32_t root = HLE_MEM32(PAUSE_TABLE);
    if (bonus && trace()) fprintf(stderr, "coop bonus: stock pause level=%u host=%u\n", group.level, (unsigned)group.host);
    if (guest) {
        hide_guest_pause_actions(root);
        return;
    }
    const uint32_t rows = root ? HLE_MEM32(root) : 0;
    if (!rows) return;
    const unsigned count = *(const uint8_t *)HLE_PTR(root + 4);
    if (count <= SAVE_QUIT_ROW) return;
    if (count == SAVE_QUIT_ROW + 1)
        HLE_MEM32(rows + SAVE_QUIT_ROW * ROW_BYTES + 4) = HIDDEN;
    const uint32_t row = rows + QUIT_ROW * ROW_BYTES;
    if (HLE_MEM32(row + 12) != root + QUIT_CONFIRM) {
        HLE_MEM32(row + 4) = HIDDEN;
        return;
    }
    if (!pause_labels) {
        pause_labels = xbox_HeapAlloc(sizeof name + sizeof question, 16);
        if (pause_labels) {
            memcpy(HLE_PTR(pause_labels), name, sizeof name);
            memcpy(HLE_PTR(pause_labels + sizeof name), question, sizeof question);
        }
    }
    if (!pause_labels) {
        HLE_MEM32(row + 4) = HIDDEN;
        return;
    }
    HLE_MEM32(row + 8) = pause_labels;
    HLE_MEM32(root + QUIT_CONFIRM + 8) = pause_labels + sizeof name;
}

#ifdef CITH_UPSTREAM_PAUSE_MENU
void __wrap_hle_CITH_PauseMenuInit(void)
{
    /* The desktop constructor still needs the stock child pages after activating the root. */
    building_pause_table = true;
    __real_hle_CITH_PauseMenuInit();
    building_pause_table = false;
    pal_pause_nickname_install(HLE_MEM32(PAUSE_TABLE));
    amend_pause_menu();
}
#else
HLE_EXPORT(CITH_BonusPauseInit)
{
    building_pause_table = true;
    HLE_CALL_ORIGINAL(CITH_BonusPauseInit);
    building_pause_table = false;
    amend_pause_menu();
}
#endif

bool pal_bonus_stock_button(uint32_t caller, int *pressed)
{
    if (pal_pause_nickname_button(caller, pressed)) return true;
    if (!managed()) return false;
    if (group.retry_armed && (caller == RETRY_YES_RETURN || caller == RETRY_NO_RETURN)) {
        *pressed = caller == RETRY_YES_RETURN ? 2 : 0;
        if (*pressed) {
            group.retry_armed = false;
            if (trace()) fprintf(stderr, "coop bonus: accepted automatic retry level=%u room=%u\n",
                                 group.level, HLE_MEM32(CURRENT_ROOM));
        }
        return true;
    }
    if (group.closing_pause && (caller == CONFIRM_CANCEL_RETURN || caller == PAUSE_CANCEL_RETURN ||
        caller == AUDIO_CANCEL_RETURN || caller == CONTROLS_CANCEL_RETURN)) {
        *pressed = 2;
        return true;
    }
    if (caller == CONFIRM_YES_RETURN || caller == CONFIRM_START_RETURN ||
        caller == CONFIRM_CANCEL_RETURN || caller == CONFIRM_BACK_RETURN) {
        const uint32_t pause = HLE_MEM32(PAUSE_TABLE);
        if (!pause || HLE_MEM32(g_ebp + 8) != pause + QUIT_CONFIRM) return false;
        if (caller == CONFIRM_CANCEL_RETURN || caller == CONFIRM_BACK_RETURN) {
            if (group.host && *pressed && trace()) fprintf(stderr, "coop bonus: host canceled leave level=%u\n", group.level);
            return false;
        }
        if (group.host && *pressed && !group.closing_pause) {
            if (trace()) fprintf(stderr, "coop bonus: host confirmed leave level=%u\n", group.level);
            group.leave_requested = true;
            group.closing_pause = true;
        }
        *pressed = 0;
        return true;
    }
    return false;
}

void __wrap_hle_CITH_MenuQueueText(void)
{
    if (managed() && HLE_MEM32(g_esp) == CITH_VA_000D5EE6 && HLE_MEM32(g_ebp + 4) == CITH_VA_000D5FF2) {
        /* Look through the full/styled text helpers to keep unrelated UI untouched. */
        const uint32_t frame = HLE_MEM32(g_ebp);
        const uint32_t caller = HLE_MEM32(frame + 4);
        const uint32_t owner = HLE_MEM32(frame);
        if (caller == CITH_VA_000B94E5 && HLE_MEM32(PAUSE_TABLE) &&
            HLE_MEM32(owner + 8) == HLE_MEM32(PAUSE_TABLE) + QUIT_CONFIRM) return;
        if (group.retry_armed && caller == CITH_VA_00016F83) return;
        if (group.retry_armed && caller == CITH_VA_00047D88) {
            const uint32_t footer_caller = HLE_MEM32(owner + 4);
            if ((footer_caller == CITH_VA_00047E5E || footer_caller == CITH_VA_00047E7E) &&
                (HLE_MEM32(HLE_MEM32(owner) + 4) == CITH_VA_00016F9D ||
                 HLE_MEM32(HLE_MEM32(owner) + 4) == CITH_VA_00016FA7)) return;
        }
    }
    if (!pal_menu_name_caption(HLE_ARG(0))) __real_hle_CITH_MenuQueueText();
}

void pal_bonus_button_result(uint32_t caller, bool pressed)
{
    if (pressed && (caller == RETRY_YES_RETURN || caller == RETRY_NO_RETURN) && trace() &&
        pal_is_bonus_level(HLE_MEM32(CURRENT_LEVEL)))
        fprintf(stderr, "coop bonus: retry %s level=%u room=%u\n", caller == RETRY_YES_RETURN ? "yes" : "no",
                HLE_MEM32(CURRENT_LEVEL), HLE_MEM32(CURRENT_ROOM));
}
