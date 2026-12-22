#ifndef CITH_PAL_STORE_H
#define CITH_PAL_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef struct {
    uint64_t a, b, c;
    bool valid;
} PalFileStamp;

#ifdef CITH_PAL_NATIVE_NET

#define PAL_MEM_PREFIX "mem://"

typedef struct PalFile PalFile;

typedef void (*PalStoreWriteFn)(const char *path, const uint8_t *data, size_t len);

bool pal_store_is_mem(const char *path);
void pal_store_set_on_write(PalStoreWriteFn fn);
bool pal_store_put(const char *path, const void *data, size_t len);
bool pal_store_put_no_notify(const char *path, const void *data, size_t len);
bool pal_store_get(const char *path, void *buf, size_t cap, size_t *out_len,
                   PalFileStamp *out_stamp, uint64_t *out_filetime);
bool pal_store_exists(const char *path);
bool pal_store_delete(const char *path);
bool pal_store_delete_no_notify(const char *path);
bool pal_store_rename(const char *from, const char *to);
bool pal_store_stamp(const char *path, PalFileStamp *out);
void pal_store_clear_prefix(const char *prefix);
uint32_t pal_session_epoch(void);
void pal_session_bump_epoch(void);

PalFile *pal_fopen(const char *path, const char *mode);
int pal_fclose(PalFile *file);
size_t pal_fread(void *ptr, size_t size, size_t nmemb, PalFile *file);
size_t pal_fwrite(const void *ptr, size_t size, size_t nmemb, PalFile *file);
int pal_fgetc(PalFile *file);
int pal_fputc(int c, PalFile *file);
char *pal_fgets(char *s, int size, PalFile *file);
int pal_ferror(PalFile *file);
int pal_fprintf(PalFile *file, const char *fmt, ...);
int pal_fscanf(PalFile *file, const char *fmt, ...);
bool pal_stream_stamp(PalFile *file, PalFileStamp *out);
bool pal_stream_filetime(PalFile *file, uint64_t *out);

#else

typedef FILE PalFile;

#define pal_fopen fopen
#define pal_fclose fclose
#define pal_fread fread
#define pal_fwrite fwrite
#define pal_fgetc fgetc
#define pal_fputc fputc
#define pal_fgets fgets
#define pal_ferror ferror
#define pal_fprintf fprintf
#define pal_fscanf fscanf

static inline uint32_t pal_session_epoch(void) { return 0; }
static inline void pal_session_bump_epoch(void) {}

#endif

#endif
