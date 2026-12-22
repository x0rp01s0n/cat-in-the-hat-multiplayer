#include "pal-store.h"
#include "pal-platform.h"

#ifdef CITH_PAL_NATIVE_NET

#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <pthread.h>
#endif

enum {
    STORE_SLOTS = 512,
    STORE_KEY_MAX = 256,
    STORE_INIT_CAP = 512,
    STORE_MAX_BYTES = 512 * 1024,
};

typedef struct {
    bool used;
    char key[STORE_KEY_MAX];
    uint8_t *data;
    size_t len;
    size_t cap;
    uint64_t seq;
    uint64_t filetime;
} StoreEntry;

struct PalFile {
    bool is_mem;
    bool writing;
    bool error;
    FILE *disk;
    char path[STORE_KEY_MAX];
    uint8_t *buf;
    size_t len;
    size_t cap;
    size_t pos;
    PalFileStamp stamp;
    uint64_t filetime;
};

static StoreEntry store_entries[STORE_SLOTS];
static uint64_t store_next_seq = 1;
static uint32_t store_session_epoch = 1;
static PalStoreWriteFn store_on_write;

#ifdef _WIN32
static INIT_ONCE store_lock_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION store_cs;
static BOOL CALLBACK store_init_cs(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once; (void)param; (void)ctx;
    InitializeCriticalSection(&store_cs);
    return TRUE;
}
static void store_lock(void)
{
    InitOnceExecuteOnce(&store_lock_once, store_init_cs, NULL, NULL);
    EnterCriticalSection(&store_cs);
}
static void store_unlock(void) { LeaveCriticalSection(&store_cs); }
#else
static pthread_mutex_t store_mutex = PTHREAD_MUTEX_INITIALIZER;
static void store_lock(void) { pthread_mutex_lock(&store_mutex); }
static void store_unlock(void) { pthread_mutex_unlock(&store_mutex); }
#endif

bool pal_store_is_mem(const char *path)
{
    return path && strncmp(path, PAL_MEM_PREFIX, 6) == 0;
}

void pal_store_set_on_write(PalStoreWriteFn fn)
{
    store_lock();
    store_on_write = fn;
    store_unlock();
}

static StoreEntry *store_find(const char *path)
{
    for (unsigned i = 0; i < STORE_SLOTS; ++i)
        if (store_entries[i].used && strcmp(store_entries[i].key, path) == 0)
            return &store_entries[i];
    return NULL;
}

static StoreEntry *store_alloc(const char *path)
{
    StoreEntry *e = store_find(path);
    if (e) return e;
    for (unsigned i = 0; i < STORE_SLOTS; ++i) {
        if (!store_entries[i].used) {
            store_entries[i].used = true;
            snprintf(store_entries[i].key, sizeof store_entries[i].key, "%s", path);
            return &store_entries[i];
        }
    }
    return NULL;
}

static bool store_put_internal(const char *path, const void *data, size_t len, bool notify)
{
    if (!path || !*path || strlen(path) >= STORE_KEY_MAX || len > STORE_MAX_BYTES) return false;
    PalStoreWriteFn cb = NULL;
    uint8_t *notify_copy = NULL;
    store_lock();
    StoreEntry *e = store_alloc(path);
    if (!e) {
        store_unlock();
        return false;
    }
    if (len + 1 > e->cap) {
        size_t new_cap = e->cap ? e->cap : STORE_INIT_CAP;
        while (new_cap < len + 1) new_cap *= 2;
        if (new_cap > STORE_MAX_BYTES + 1) new_cap = STORE_MAX_BYTES + 1;
        uint8_t *grown = (uint8_t *)realloc(e->data, new_cap);
        if (!grown) {
            store_unlock();
            return false;
        }
        e->data = grown;
        e->cap = new_cap;
    }
    if (len && data) memcpy(e->data, data, len);
    e->data[len] = '\0';
    e->len = len;
    e->seq = store_next_seq++;
    e->filetime = pal_filetime_now();
    if (notify && store_on_write) {
        cb = store_on_write;
        if (len) {
            notify_copy = (uint8_t *)malloc(len);
            if (notify_copy) memcpy(notify_copy, e->data, len);
        }
    }
    store_unlock();
    if (cb) {
        cb(path, notify_copy ? notify_copy : (const uint8_t *)"", len);
        free(notify_copy);
    }
    return true;
}

bool pal_store_put(const char *path, const void *data, size_t len)
{
    return store_put_internal(path, data, len, true);
}

bool pal_store_put_no_notify(const char *path, const void *data, size_t len)
{
    return store_put_internal(path, data, len, false);
}

bool pal_store_get(const char *path, void *buf, size_t cap, size_t *out_len,
                   PalFileStamp *out_stamp, uint64_t *out_filetime)
{
    if (!path) return false;
    store_lock();
    StoreEntry *e = store_find(path);
    if (!e) {
        store_unlock();
        return false;
    }
    const size_t copy = e->len < cap ? e->len : cap;
    if (buf && copy) memcpy(buf, e->data, copy);
    if (out_len) *out_len = e->len;
    if (out_stamp) {
        out_stamp->a = e->seq;
        out_stamp->b = e->filetime;
        out_stamp->c = (uint64_t)e->len;
        out_stamp->valid = true;
    }
    if (out_filetime) *out_filetime = e->filetime;
    store_unlock();
    return true;
}

bool pal_store_exists(const char *path)
{
    if (!path) return false;
    store_lock();
    const bool found = store_find(path) != NULL;
    store_unlock();
    return found;
}

static bool store_delete_internal(const char *path, bool notify)
{
    if (!path) return false;
    PalStoreWriteFn cb = NULL;
    store_lock();
    StoreEntry *e = store_find(path);
    bool removed = false;
    if (e) {
        e->used = false;
        e->len = 0;
        e->key[0] = '\0';
        removed = true;
        if (notify && store_on_write) cb = store_on_write;
    }
    store_unlock();
    if (cb) cb(path, NULL, 0);
    return removed;
}

bool pal_store_delete(const char *path)
{
    return store_delete_internal(path, true);
}

bool pal_store_delete_no_notify(const char *path)
{
    return store_delete_internal(path, false);
}

bool pal_store_rename(const char *from, const char *to)
{
    if (!from || !to || strlen(to) >= STORE_KEY_MAX) return false;
    PalStoreWriteFn cb = NULL;
    uint8_t *notify_copy = NULL;
    size_t notify_len = 0;
    store_lock();
    StoreEntry *src = store_find(from);
    if (!src) {
        store_unlock();
        return false;
    }
    StoreEntry *dst = store_alloc(to);
    if (!dst) {
        store_unlock();
        return false;
    }
    if (src != dst) {
        uint8_t *old_buf = dst->data;
        size_t old_cap = dst->cap;
        dst->data = src->data;
        dst->len = src->len;
        dst->cap = src->cap;
        src->data = old_buf;
        src->cap = old_cap;
        src->len = 0;
        src->used = false;
        src->key[0] = '\0';
    }
    dst->seq = store_next_seq++;
    dst->filetime = pal_filetime_now();
    if (store_on_write) {
        cb = store_on_write;
        notify_len = dst->len;
        if (notify_len) {
            notify_copy = (uint8_t *)malloc(notify_len);
            if (notify_copy) memcpy(notify_copy, dst->data, notify_len);
        }
    }
    store_unlock();
    if (cb) {
        cb(to, notify_copy ? notify_copy : (const uint8_t *)"", notify_len);
        free(notify_copy);
    }
    return true;
}

bool pal_store_stamp(const char *path, PalFileStamp *out)
{
    *out = (PalFileStamp){0};
    if (!path) return false;
    store_lock();
    StoreEntry *e = store_find(path);
    if (e) {
        out->a = e->seq;
        out->b = e->filetime;
        out->c = (uint64_t)e->len;
        out->valid = true;
    }
    store_unlock();
    return out->valid;
}

void pal_store_clear_prefix(const char *prefix)
{
    if (!prefix) return;
    const size_t n = strlen(prefix);
    store_lock();
    for (unsigned i = 0; i < STORE_SLOTS; ++i) {
        if (store_entries[i].used && strncmp(store_entries[i].key, prefix, n) == 0) {
            store_entries[i].used = false;
            store_entries[i].len = 0;
            store_entries[i].key[0] = '\0';
        }
    }
    store_unlock();
}

uint32_t pal_session_epoch(void)
{
    store_lock();
    const uint32_t epoch = store_session_epoch;
    store_unlock();
    return epoch;
}

void pal_session_bump_epoch(void)
{
    store_lock();
    store_session_epoch++;
    if (!store_session_epoch) store_session_epoch = 1;
    store_unlock();
}

PalFile *pal_fopen(const char *path, const char *mode)
{
    if (!path || !mode) return NULL;
    if (!pal_store_is_mem(path)) {
        FILE *disk = fopen(path, mode);
        if (!disk) return NULL;
        PalFile *f = (PalFile *)calloc(1, sizeof *f);
        if (!f) {
            fclose(disk);
            return NULL;
        }
        f->disk = disk;
        return f;
    }
    const bool writing = mode[0] == 'w' || mode[0] == 'a';
    PalFile *f = (PalFile *)calloc(1, sizeof *f);
    if (!f) return NULL;
    f->is_mem = true;
    f->writing = writing;
    snprintf(f->path, sizeof f->path, "%s", path);
    if (writing) {
        f->cap = STORE_INIT_CAP;
        f->buf = (uint8_t *)malloc(f->cap);
        if (!f->buf) {
            free(f);
            return NULL;
        }
        return f;
    }
    store_lock();
    StoreEntry *e = store_find(path);
    if (!e) {
        store_unlock();
        free(f);
        return NULL;
    }
    f->len = e->len;
    f->cap = e->len + 1;
    f->buf = (uint8_t *)malloc(f->cap);
    if (!f->buf) {
        store_unlock();
        free(f);
        return NULL;
    }
    if (e->len) memcpy(f->buf, e->data, e->len);
    f->buf[e->len] = '\0';
    f->stamp.a = e->seq;
    f->stamp.b = e->filetime;
    f->stamp.c = (uint64_t)e->len;
    f->stamp.valid = true;
    f->filetime = e->filetime;
    store_unlock();
    return f;
}

int pal_fclose(PalFile *file)
{
    if (!file) return EOF;
    if (!file->is_mem) {
        int r = fclose(file->disk);
        free(file);
        return r;
    }
    int r = 0;
    if (file->writing) {
        /* Temp files (ending in .tmp / .game / .tmp.<pid>) are committed quietly until pal_replace_file(). */
        const bool is_temp = strstr(file->path, ".tmp") != NULL || strstr(file->path, ".game") != NULL;
        if (file->error || !store_put_internal(file->path, file->buf, file->len, !is_temp))
            r = EOF;
    }
    free(file->buf);
    free(file);
    return r;
}

size_t pal_fread(void *ptr, size_t size, size_t nmemb, PalFile *file)
{
    if (!file || !size || !nmemb) return 0;
    if (!file->is_mem) return fread(ptr, size, nmemb, file->disk);
    if (file->writing || file->pos >= file->len) return 0;
    const size_t avail = (file->len - file->pos) / size;
    const size_t count = avail < nmemb ? avail : nmemb;
    if (count) {
        memcpy(ptr, file->buf + file->pos, count * size);
        file->pos += count * size;
    }
    return count;
}

static bool mem_reserve(PalFile *file, size_t extra)
{
    if (file->len + extra > STORE_MAX_BYTES) {
        file->error = true;
        return false;
    }
    if (file->len + extra + 1 <= file->cap) return true;
    size_t new_cap = file->cap ? file->cap : STORE_INIT_CAP;
    while (new_cap < file->len + extra + 1) new_cap *= 2;
    if (new_cap > STORE_MAX_BYTES + 1) new_cap = STORE_MAX_BYTES + 1;
    uint8_t *grown = (uint8_t *)realloc(file->buf, new_cap);
    if (!grown) {
        file->error = true;
        return false;
    }
    file->buf = grown;
    file->cap = new_cap;
    return true;
}

size_t pal_fwrite(const void *ptr, size_t size, size_t nmemb, PalFile *file)
{
    if (!file || !size || !nmemb) return 0;
    if (!file->is_mem) return fwrite(ptr, size, nmemb, file->disk);
    if (!file->writing) {
        file->error = true;
        return 0;
    }
    const size_t bytes = size * nmemb;
    if (!mem_reserve(file, bytes)) return 0;
    memcpy(file->buf + file->len, ptr, bytes);
    file->len += bytes;
    file->buf[file->len] = '\0';
    return nmemb;
}

int pal_fgetc(PalFile *file)
{
    if (!file) return EOF;
    if (!file->is_mem) return fgetc(file->disk);
    if (file->writing || file->pos >= file->len) return EOF;
    return (unsigned char)file->buf[file->pos++];
}

int pal_fputc(int c, PalFile *file)
{
    if (!file) return EOF;
    if (!file->is_mem) return fputc(c, file->disk);
    unsigned char byte = (unsigned char)c;
    return pal_fwrite(&byte, 1, 1, file) == 1 ? byte : EOF;
}

char *pal_fgets(char *s, int size, PalFile *file)
{
    if (!file || !s || size <= 0) return NULL;
    if (!file->is_mem) return fgets(s, size, file->disk);
    if (file->writing || file->pos >= file->len) return NULL;
    int i = 0;
    while (i + 1 < size && file->pos < file->len) {
        char c = (char)file->buf[file->pos++];
        s[i++] = c;
        if (c == '\n') break;
    }
    s[i] = '\0';
    return i > 0 ? s : NULL;
}

int pal_ferror(PalFile *file)
{
    if (!file) return 1;
    return file->is_mem ? (file->error ? 1 : 0) : ferror(file->disk);
}

int pal_fprintf(PalFile *file, const char *fmt, ...)
{
    if (!file || !fmt) return -1;
    va_list ap;
    va_start(ap, fmt);
    int n;
    if (!file->is_mem) {
        n = vfprintf(file->disk, fmt, ap);
    } else {
        va_list ap2;
        va_copy(ap2, ap);
        n = vsnprintf(NULL, 0, fmt, ap);
        if (n > 0 && mem_reserve(file, (size_t)n)) {
            vsnprintf((char *)(file->buf + file->len), (size_t)n + 1, fmt, ap2);
            file->len += (size_t)n;
        } else if (n < 0) {
            file->error = true;
        }
        va_end(ap2);
    }
    va_end(ap);
    return n;
}

int pal_fscanf(PalFile *file, const char *fmt, ...)
{
    if (!file || !fmt) return EOF;
    va_list ap;
    va_start(ap, fmt);
    int matched = 0;
    if (!file->is_mem) {
        matched = vfscanf(file->disk, fmt, ap);
    } else if (!file->writing) {
        /* Exact cursor-advancing scanner for %u / %lu / %llu / %d used by pal-*.c. */
        const char *p = fmt;
        while (*p) {
            if (isspace((unsigned char)*p)) {
                while (file->pos < file->len && isspace(file->buf[file->pos])) file->pos++;
                while (isspace((unsigned char)*p)) p++;
                continue;
            }
            if (*p != '%') {
                if (file->pos >= file->len || (char)file->buf[file->pos] != *p) break;
                file->pos++;
                p++;
                continue;
            }
            p++;
            int long_count = 0;
            if (p[0] == 'I' && p[1] == '6' && p[2] == '4') { long_count = 2; p += 3; }
            while (*p == 'l') { long_count++; p++; }
            while (file->pos < file->len && isspace(file->buf[file->pos])) file->pos++;
            if (file->pos >= file->len) break;
            const char *start = (const char *)(file->buf + file->pos);
            char *end = NULL;
            if (*p == 'u') {
                unsigned long long v = strtoull(start, &end, 10);
                if (end == start) break;
                if (long_count >= 2) *va_arg(ap, unsigned long long *) = v;
                else if (long_count == 1) *va_arg(ap, unsigned long *) = (unsigned long)v;
                else *va_arg(ap, unsigned int *) = (unsigned int)v;
                file->pos = (size_t)(end - (const char *)file->buf);
                matched++;
                p++;
            } else if (*p == 'd') {
                long long v = strtoll(start, &end, 10);
                if (end == start) break;
                if (long_count >= 2) *va_arg(ap, long long *) = v;
                else if (long_count == 1) *va_arg(ap, long *) = (long)v;
                else *va_arg(ap, int *) = (int)v;
                file->pos = (size_t)(end - (const char *)file->buf);
                matched++;
                p++;
            } else {
                break;
            }
        }
        if (matched == 0 && file->pos >= file->len) matched = EOF;
    }
    va_end(ap);
    return matched;
}

bool pal_stream_stamp(PalFile *file, PalFileStamp *out)
{
    *out = (PalFileStamp){0};
    if (!file) return false;
    if (file->is_mem) {
        *out = file->stamp;
        return out->valid;
    }
    return pal_disk_stream_stamp(file->disk, out);
}

bool pal_stream_filetime(PalFile *file, uint64_t *out)
{
    if (!file || !out) return false;
    if (file->is_mem) {
        *out = file->filetime;
        return true;
    }
    return pal_disk_stream_filetime(file->disk, out);
}

#endif
