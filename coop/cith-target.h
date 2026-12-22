#ifndef CITH_TARGET_H
#define CITH_TARGET_H

/*
 * cith-target.h - Target-neutral runtime & symbol-table boundary for
 * The Cat in the Hat static recompilations + 1-8 player Co-op.
 *
 * Supported / planned guest binary targets:
 *   - CITH_TARGET_XBOX_PAL   (x86 XBE, VU-040 PAL, 64 MB flat guest RAM)
 *   - CITH_TARGET_XBOX_NTSC  (x86 XBE, VU-040 NTSC, 64 MB flat guest RAM)
 *   - CITH_TARGET_PS2_PAL    (MIPS R5900 ELF32, SLES_520.34, 32 MB EE main RAM)
 *   - CITH_TARGET_PS2_NTSC   (MIPS R5900 ELF32, SLUS_206.39, 32 MB EE main RAM)
 *
 * Design rules for target-neutral Co-op & UI hooks:
 *   1. Wire packets (pal-net.c, XDL2 dialogue IDs, enemy placement offsets,
 *      team lives/magic, lobby state) are 100% guest-address-independent so
 *      different editions can interoperate on the same session protocol.
 *   2. Hooks must resolve guest functions and globals via CithTargetSymbols
 *      (generated per target binary by cith-recomp/targets/symbol_resolver.py)
 *      rather than hardcoding PAL virtual addresses in C source files.
 *   3. Guest memory accesses go through CITH_GUEST_PTR / CITH_GUEST_U32, which
 *      map both Xbox virtual addresses (0x00010000..0x03FFFFFF) and PS2 Emotion
 *      Engine user/kseg0 addresses (0x00100000..0x01FFFFFF) into the host arena.
 */

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CithTargetId {
    CITH_TARGET_XBOX_PAL = 1,
    CITH_TARGET_XBOX_NTSC = 2,
    CITH_TARGET_PS2_PAL = 3,
    CITH_TARGET_PS2_NTSC = 4,
} CithTargetId;

typedef enum CithTargetArch {
    CITH_TARGET_ARCH_X86_32 = 1,      /* Xbox Pentium III / Celeron */
    CITH_TARGET_ARCH_MIPS_R5900 = 2,  /* PS2 Emotion Engine (MIPS III + MMI + COP1 + VU0) */
} CithTargetArch;

/* Mask PS2 kseg0/uncached mirrors (0x20xxxxxx / 0x30xxxxxx / 0x80xxxxxx) to physical EE RAM. */
static inline uint32_t cith_guest_normalize_va(CithTargetArch arch, uint32_t va)
{
    if (arch == CITH_TARGET_ARCH_MIPS_R5900)
        return va & 0x01FFFFFFu;
    return va;
}

/*
 * Canonical named symbol slots shared across targets. Generated headers
 * (`cith_target_addrs.h`) populate an instance of this table from the lifted
 * binary's symbol map (PAL XBE, NTSC XBE, or PS2 ELF).
 */
typedef struct CithTargetSymbols {
    CithTargetId target_id;
    CithTargetArch arch;
    uint32_t entry_va;

    /* Core world / progression globals */
    uint32_t current_level;
    uint32_t current_room;
    uint32_t requested_level;
    uint32_t level_exit_state;
    uint32_t house_portals;
    uint32_t story_progress;
    uint32_t boss_flags;
    uint32_t level_magic_records;
    uint32_t string_table_base;

    /* Player / Cat state globals */
    uint32_t cat_actor_base;
    uint32_t cat_position;
    uint32_t cat_hp;
    uint32_t cat_lives;

    /* Menu / UI / Dialogue globals */
    uint32_t frontend_menu_table;
    uint32_t pause_menu_table;
    uint32_t pause_root_rows;
    uint32_t save_menu_state;
    uint32_t load_menu_state;
    uint32_t dialogue_state;
    uint32_t dialogue_speaker;

    /* Core frame & world simulation functions */
    uint32_t fn_hub_update_states;
    uint32_t fn_game_frame;
    uint32_t fn_world_step;
    uint32_t fn_world_post_step;
    uint32_t fn_world_camera_step;
    uint32_t fn_dialogue_update;
    uint32_t fn_cat_apply_damage;
    uint32_t fn_cat_spend_life;
} CithTargetSymbols;

#ifdef __cplusplus
}
#endif

#endif /* CITH_TARGET_H */
