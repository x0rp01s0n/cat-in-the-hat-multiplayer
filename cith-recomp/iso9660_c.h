#ifndef CITH_ISO9660_C_H
#define CITH_ISO9660_C_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xdvdfs_c.h" /* CithUnpackProgressFn */

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Validates an ISO9660 disc image of the game (2048-byte ISO or raw 2352-byte
 * BIN) and extracts every file into `dest_dir` (read-only on `iso_path`).
 * SYSTEM.CNF, the boot executable it names and the menu modules are checked
 * BEFORE anything is written. On failure writes a user-facing message to `err`.
 */
bool cith_iso9660_unpack_and_validate(const char *iso_path, const char *dest_dir,
                                      CithUnpackProgressFn on_progress, void *ctx,
                                      volatile int *cancel_flag,
                                      char *err, size_t err_cap);

/* True if `game_dir` holds an extracted disc of this edition (SYSTEM.CNF present). */
bool cith_iso9660_is_game_dir(const char *game_dir);

/*
 * Validates an extracted disc folder and writes the absolute path of its boot
 * executable (named by SYSTEM.CNF BOOT2) to `boot_path`.
 */
bool cith_iso9660_validate_game_dir(const char *game_dir, char *boot_path, size_t boot_cap,
                                    char *err, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif
