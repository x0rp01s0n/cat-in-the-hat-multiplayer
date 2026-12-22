#ifndef CITH_DISC_DETECT_H
#define CITH_DISC_DETECT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CithDiscKind {
    CITH_DISC_UNKNOWN = 0,
    CITH_DISC_XBOX_PAL = 1,
    CITH_DISC_XBOX_NTSC = 2,
    CITH_DISC_PS2_PAL = 3,
    CITH_DISC_PS2_NTSC = 4,
    CITH_DISC_XBOX_OTHER = 5,
    CITH_DISC_PS2_OTHER = 6,
} CithDiscKind;

typedef enum CithCpuArch {
    CITH_ARCH_UNKNOWN = 0,
    CITH_ARCH_X86_32 = 1,       /* Original Xbox Celeron/Pentium III (XBE) */
    CITH_ARCH_MIPS_R5900 = 2,   /* PlayStation 2 Emotion Engine (ELF32 EM_MIPS) */
} CithCpuArch;

typedef struct CithDiscInfo {
    CithDiscKind kind;
    CithCpuArch arch;
    uint32_t title_id;          /* Xbox XBE title ID (0x56550028) or 0 for PS2 */
    uint32_t region_flags;      /* Xbox XBE region flags or 1=NTSC / 4=PAL for PS2 */
    uint32_t entry_va;          /* Guest entry point VA (unscrambled XBE or ELF e_entry) */
    uint32_t exe_size;          /* Size of default.xbe or PS2 boot ELF in bytes */
    uint64_t partition_offset;  /* Byte offset of XDVDFS partition or ISO9660 volume */
    uint32_t sector_size;       /* 2048 (ISO/XISO) or 2352 (raw BIN) or 0 (folder) */
    char serial[32];            /* e.g. "VU-040", "SLUS_206.39", "SLES_522.05" */
    char boot_exe[64];          /* e.g. "default.xbe" or "SLES_522.05" */
    char target_id[24];         /* "xbox-pal", "xbox-ntsc", "ps2-pal", "ps2-ntsc" */
    char summary[160];          /* Human-readable one-line edition description */
} CithDiscInfo;

/*
 * Inspects a disc image (.iso, .xiso, .bin) or an extracted directory and
 * populates `out` with its platform, region, executable architecture, and
 * entry point. Never modifies `path`. Returns true if a recognizable Xbox or
 * PlayStation 2 disc/folder was found (even if it belongs to another title).
 */
bool cith_detect_disc(const char *path, CithDiscInfo *out);

/* Canonical target slug ("xbox-pal", "xbox-ntsc", "ps2-pal", "ps2-ntsc", "unknown"). */
const char *cith_disc_kind_target_id(CithDiscKind kind);

#ifdef __cplusplus
}
#endif

#endif /* CITH_DISC_DETECT_H */
