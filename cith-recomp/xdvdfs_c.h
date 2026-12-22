#ifndef CITH_XDVDFS_C_H
#define CITH_XDVDFS_C_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef void (*CithUnpackProgressFn)(uint64_t bytes_done, uint64_t bytes_total,
                                     const char *current_file, void *ctx);

/*
 * Validates an Xbox PAL (VU-040) ISO/XISO image (trimmed or Redump) and
 * extracts all disc files into `dest_dir` (read-only on `iso_path`).
 * Validates default.xbe and all required files BEFORE writing to disk.
 * Returns true on success; on failure writes a user-friendly message to `err`.
 */
bool cith_xdvdfs_unpack_and_validate(const char *iso_path, const char *dest_dir,
                                     CithUnpackProgressFn on_progress, void *ctx,
                                     volatile int *cancel_flag,
                                     char *err, size_t err_cap);

/*
 * Validates an already-extracted game directory (e.g. if the user drops a folder
 * containing default.xbe and the retail PAL VU-040 disc files).
 */
bool cith_validate_extracted_game_dir(const char *game_dir, char *err, size_t err_cap);

#endif
