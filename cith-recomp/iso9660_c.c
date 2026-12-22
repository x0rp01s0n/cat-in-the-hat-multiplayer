/*
 * iso9660_c.c - Read-only ISO9660 importer for the Setup (no external tools).
 *
 * Handles 2048-byte DVD images and raw 2352-byte BIN images (Mode 1 and
 * Mode 2 Form 1). Validates SYSTEM.CNF, the boot executable it names and the
 * menu modules before extracting, so a wrong disc never leaves a half-written
 * install folder behind.
 */

#if !defined(_WIN32)
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "iso9660_c.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <direct.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

enum {
    ISO_DATA = 2048,
    ISO_MAX_DIR_BYTES = 4 * 1024 * 1024,
    ISO_MAX_DEPTH = 32,
    ISO_MAX_PATH = 1024,
};

/* Files every retail copy of the game carries besides SYSTEM.CNF + boot ELF. */
static const char *const REQUIRED_FILES[] = {
    "MENUS/FRONTEND.REL",
    "MENUS/HUB.REL",
    "MENUS/GLOBAL.WAD",
};
enum { REQUIRED_COUNT = (int)(sizeof REQUIRED_FILES / sizeof REQUIRED_FILES[0]) };

typedef struct {
    uint32_t sector_size;
    uint32_t data_off;
} IsoLayout;

static const IsoLayout LAYOUTS[] = {
    {2048, 0},  /* .iso */
    {2352, 24}, /* raw Mode 2 Form 1 .bin */
    {2352, 16}, /* raw Mode 1 .bin */
};

typedef struct {
    bool is_dir;
    char *rel_path;
    uint32_t lba;
    uint32_t size;
} IsoEntry;

typedef struct {
    IsoEntry *items;
    size_t count, cap;
    uint64_t total_bytes;
} IsoList;

/* ---- small portable file helpers ---- */

static FILE *iso_fopen(const char *path, const char *mode)
{
#ifdef _WIN32
    wchar_t wpath[ISO_MAX_PATH * 2], wmode[8];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, (int)(sizeof wpath / sizeof wpath[0])) <= 0 ||
        MultiByteToWideChar(CP_UTF8, 0, mode, -1, wmode, 8) <= 0)
        return fopen(path, mode);
    return _wfopen(wpath, wmode);
#else
    return fopen(path, mode);
#endif
}

static int iso_seek(FILE *f, uint64_t off)
{
#ifdef _WIN32
    return _fseeki64(f, (__int64)off, SEEK_SET);
#else
    return fseeko(f, (off_t)off, SEEK_SET);
#endif
}

static uint64_t iso_fsize(FILE *f)
{
#ifdef _WIN32
    if (_fseeki64(f, 0, SEEK_END) != 0) return 0;
    __int64 pos = _ftelli64(f);
#else
    if (fseeko(f, 0, SEEK_END) != 0) return 0;
    off_t pos = ftello(f);
#endif
    return pos > 0 ? (uint64_t)pos : 0;
}

static bool iso_mkdir_one(const char *path)
{
#ifdef _WIN32
    wchar_t wpath[ISO_MAX_PATH * 2];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, (int)(sizeof wpath / sizeof wpath[0])) > 0)
        return CreateDirectoryW(wpath, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
    return _mkdir(path) == 0 || errno == EEXIST;
#else
    return mkdir(path, 0755) == 0 || errno == EEXIST;
#endif
}

static bool iso_mkdir_p(const char *path)
{
    char buf[ISO_MAX_PATH * 4];
    size_t len = strlen(path);
    if (!len || len >= sizeof buf) return false;
    memcpy(buf, path, len + 1);
    for (size_t i = 1; i < len; ++i) {
        if (buf[i] != '/' && buf[i] != '\\') continue;
#ifdef _WIN32
        if (i == 2 && buf[1] == ':') continue;
#endif
        char saved = buf[i];
        buf[i] = '\0';
        if (buf[0] && !iso_mkdir_one(buf)) return false;
        buf[i] = saved;
    }
    return iso_mkdir_one(buf);
}

static int iso_casecmp(const char *a, const char *b)
{
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++, cb = (unsigned char)*b++;
        if (ca == '\\') ca = '/';
        if (cb == '\\') cb = '/';
        ca = (unsigned char)tolower(ca);
        cb = (unsigned char)tolower(cb);
        if (ca != cb) return (int)ca - (int)cb;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ---- disc reading ---- */

static bool read_sector(FILE *f, const IsoLayout *lay, uint32_t lba, uint8_t out[ISO_DATA])
{
    uint64_t off = (uint64_t)lba * lay->sector_size + lay->data_off;
    return iso_seek(f, off) == 0 && fread(out, 1, ISO_DATA, f) == ISO_DATA;
}

static uint8_t *read_extent(FILE *f, const IsoLayout *lay, uint32_t lba, uint32_t size)
{
    uint32_t sectors = (size + ISO_DATA - 1) / ISO_DATA;
    uint8_t *buf = (uint8_t *)malloc((size_t)sectors * ISO_DATA + 1);
    if (!buf) return NULL;
    for (uint32_t i = 0; i < sectors; ++i) {
        if (!read_sector(f, lay, lba + i, buf + (size_t)i * ISO_DATA)) {
            free(buf);
            return NULL;
        }
    }
    buf[size] = 0;
    return buf;
}

static bool find_layout(FILE *f, uint64_t img_size, IsoLayout *lay, uint32_t *root_lba, uint32_t *root_size)
{
    uint8_t pvd[ISO_DATA];
    for (size_t i = 0; i < sizeof LAYOUTS / sizeof LAYOUTS[0]; ++i) {
        if (img_size < (uint64_t)LAYOUTS[i].sector_size * 17) continue;
        if (!read_sector(f, &LAYOUTS[i], 16, pvd)) continue;
        if (pvd[0] != 0x01 || memcmp(pvd + 1, "CD001", 5) != 0) continue;
        uint32_t lba = rd32(pvd + 156 + 2), size = rd32(pvd + 156 + 10);
        if (!lba || !size || size > ISO_MAX_DIR_BYTES) continue;
        *lay = LAYOUTS[i];
        *root_lba = lba;
        *root_size = size;
        return true;
    }
    return false;
}

static void list_free(IsoList *l)
{
    for (size_t i = 0; i < l->count; ++i) free(l->items[i].rel_path);
    free(l->items);
    memset(l, 0, sizeof *l);
}

static bool list_push(IsoList *l, bool is_dir, const char *rel, uint32_t lba, uint32_t size)
{
    if (l->count == l->cap) {
        size_t ncap = l->cap ? l->cap * 2 : 256;
        IsoEntry *g = (IsoEntry *)realloc(l->items, ncap * sizeof *g);
        if (!g) return false;
        l->items = g;
        l->cap = ncap;
    }
    size_t n = strlen(rel);
    char *copy = (char *)malloc(n + 1);
    if (!copy) return false;
    memcpy(copy, rel, n + 1);
    l->items[l->count++] = (IsoEntry){is_dir, copy, lba, size};
    if (!is_dir) l->total_bytes += size;
    return true;
}

static bool walk(FILE *f, const IsoLayout *lay, uint32_t lba, uint32_t size, const char *prefix,
                 int depth, IsoList *out, char *err, size_t err_cap)
{
    if (depth > ISO_MAX_DEPTH || size > ISO_MAX_DIR_BYTES) {
        snprintf(err, err_cap, "Disc directory structure is damaged.");
        return false;
    }
    uint8_t *dir = read_extent(f, lay, lba, size);
    if (!dir) {
        snprintf(err, err_cap, "Could not read the disc directory (truncated image?).");
        return false;
    }
    bool ok = true;
    uint32_t pos = 0;
    while (pos < size && ok) {
        uint8_t len = dir[pos];
        if (len == 0) { /* records never cross a sector: skip the padding */
            pos = (pos / ISO_DATA + 1) * ISO_DATA;
            continue;
        }
        if (len < 34 || pos + len > size) break;
        const uint8_t *rec = dir + pos;
        uint32_t e_lba = rd32(rec + 2), e_size = rd32(rec + 10);
        bool is_dir = (rec[25] & 0x02) != 0;
        uint8_t nlen = rec[32];
        pos += len;
        if (nlen == 1 && (rec[33] == 0 || rec[33] == 1)) continue; /* "." and ".." */
        char name[256];
        size_t n = nlen < sizeof name - 1 ? nlen : sizeof name - 1;
        memcpy(name, rec + 33, n);
        name[n] = '\0';
        char *semi = strchr(name, ';');
        if (semi) *semi = '\0';
        size_t nl = strlen(name);
        if (nl && name[nl - 1] == '.') name[nl - 1] = '\0';
        if (!name[0] || strchr(name, '/') || strchr(name, '\\') || strcmp(name, "..") == 0) continue;
        char rel[ISO_MAX_PATH];
        if ((size_t)snprintf(rel, sizeof rel, "%s%s%s", prefix, prefix[0] ? "/" : "", name) >= sizeof rel) {
            snprintf(err, err_cap, "Disc path too long.");
            ok = false;
            break;
        }
        if (!list_push(out, is_dir, rel, e_lba, e_size)) {
            snprintf(err, err_cap, "Out of memory reading the disc.");
            ok = false;
            break;
        }
        if (is_dir)
            ok = walk(f, lay, e_lba, e_size, rel, depth + 1, out, err, err_cap);
    }
    free(dir);
    return ok;
}

static const IsoEntry *list_find(const IsoList *l, const char *rel)
{
    for (size_t i = 0; i < l->count; ++i)
        if (!l->items[i].is_dir && iso_casecmp(l->items[i].rel_path, rel) == 0) return &l->items[i];
    return NULL;
}

/* SYSTEM.CNF "BOOT2 = cdrom0:\SLES_520.34;1" -> "SLES_520.34" */
static bool parse_boot2(const char *cnf, char *out, size_t cap)
{
    const char *p = cnf;
    while ((p = strstr(p, "BOOT2")) != NULL) {
        const char *q = p + 5;
        while (*q == ' ' || *q == '\t') ++q;
        if (*q != '=') { p = q; continue; }
        ++q;
        while (*q == ' ' || *q == '\t') ++q;
        const char *colon = strchr(q, ':');
        const char *eol = q + strcspn(q, "\r\n");
        if (colon && colon < eol) q = colon + 1;
        while (*q == '\\' || *q == '/') ++q;
        size_t n = 0;
        while (q + n < eol && q[n] != ';' && q[n] != ' ' && q[n] != '\t') ++n;
        if (!n || n >= cap) return false;
        for (size_t i = 0; i < n; ++i) out[i] = q[i] == '\\' ? '/' : q[i];
        out[n] = '\0';
        return true;
    }
    return false;
}

static bool is_mips_elf(const uint8_t *h, size_t n)
{
    return n >= 20 && h[0] == 0x7F && h[1] == 'E' && h[2] == 'L' && h[3] == 'F' && h[4] == 1 &&
           (h[18] | (h[19] << 8)) == 8;
}

bool cith_iso9660_unpack_and_validate(const char *iso_path, const char *dest_dir,
                                      CithUnpackProgressFn on_progress, void *ctx,
                                      volatile int *cancel_flag, char *err, size_t err_cap)
{
    if (err && err_cap) err[0] = '\0';
    FILE *f = iso_fopen(iso_path, "rb");
    if (!f) {
        snprintf(err, err_cap, "Could not open the disc image.");
        return false;
    }
    uint64_t img_size = iso_fsize(f);
    IsoLayout lay;
    uint32_t root_lba = 0, root_size = 0;
    if (!find_layout(f, img_size, &lay, &root_lba, &root_size)) {
        fclose(f);
        snprintf(err, err_cap, "Not a recognized disc image.");
        return false;
    }
    IsoList list = {0};
    if (!walk(f, &lay, root_lba, root_size, "", 0, &list, err, err_cap)) {
        list_free(&list);
        fclose(f);
        return false;
    }

    /* Validate before writing anything. */
    bool ok = true;
    char boot[256] = {0};
    const IsoEntry *cnf = list_find(&list, "SYSTEM.CNF");
    uint8_t *cnf_text = cnf && cnf->size < 65536 ? read_extent(f, &lay, cnf->lba, cnf->size) : NULL;
    if (!cnf_text || !parse_boot2((const char *)cnf_text, boot, sizeof boot)) {
        snprintf(err, err_cap, "Not a valid Cat in the Hat disc (no boot configuration).");
        ok = false;
    }
    free(cnf_text);
    const IsoEntry *elf = ok ? list_find(&list, boot) : NULL;
    if (ok) {
        uint8_t hdr[ISO_DATA];
        if (!elf || elf->size < 64 || !read_sector(f, &lay, elf->lba, hdr) || !is_mips_elf(hdr, sizeof hdr)) {
            snprintf(err, err_cap, "Not a valid Cat in the Hat disc (missing %s).", boot[0] ? boot : "game executable");
            ok = false;
        }
    }
    for (int r = 0; ok && r < REQUIRED_COUNT; ++r) {
        if (!list_find(&list, REQUIRED_FILES[r])) {
            snprintf(err, err_cap, "Not a valid Cat in the Hat disc (missing %s).", REQUIRED_FILES[r]);
            ok = false;
        }
    }
    for (size_t i = 0; ok && i < list.count; ++i) {
        const IsoEntry *e = &list.items[i];
        uint64_t end = ((uint64_t)e->lba + (e->size + ISO_DATA - 1) / ISO_DATA) * lay.sector_size;
        if (!e->is_dir && end > img_size + lay.sector_size) {
            snprintf(err, err_cap, "The disc image is incomplete (truncated at %s).", e->rel_path);
            ok = false;
        }
    }
    if (ok && !iso_mkdir_p(dest_dir)) {
        snprintf(err, err_cap, "Could not create install folder.");
        ok = false;
    }

    enum { CHUNK = 1024 * 1024 };
    uint8_t *chunk = ok ? (uint8_t *)malloc(CHUNK) : NULL;
    if (ok && !chunk) {
        snprintf(err, err_cap, "Out of memory allocating copy buffer.");
        ok = false;
    }
    uint64_t copied = 0;
    size_t dlen = strlen(dest_dir);
    for (size_t i = 0; ok && i < list.count; ++i) {
        const IsoEntry *e = &list.items[i];
        char target[ISO_MAX_PATH * 4];
        if (dlen + 1 + strlen(e->rel_path) + 1 > sizeof target) {
            snprintf(err, err_cap, "Install folder path is too long.");
            ok = false;
            break;
        }
        snprintf(target, sizeof target, "%s/%s", dest_dir, e->rel_path);
        if (e->is_dir) {
            if (!iso_mkdir_p(target)) {
                snprintf(err, err_cap, "Could not create folder %s.", e->rel_path);
                ok = false;
            }
            continue;
        }
        char *slash = strrchr(target, '/');
        if (slash) {
            *slash = '\0';
            ok = iso_mkdir_p(target);
            *slash = '/';
            if (!ok) {
                snprintf(err, err_cap, "Could not create folder for %s.", e->rel_path);
                break;
            }
        }
        FILE *out = iso_fopen(target, "wb");
        if (!out) {
            snprintf(err, err_cap, "Could not write %s.", e->rel_path);
            ok = false;
            break;
        }
        uint32_t rem = e->size, lba = e->lba;
        while (rem > 0 && ok) {
            if (cancel_flag && *cancel_flag) {
                snprintf(err, err_cap, "Import cancelled.");
                ok = false;
                break;
            }
            size_t got = 0;
            if (lay.sector_size == ISO_DATA) {
                size_t want = rem < CHUNK ? rem : CHUNK;
                if (iso_seek(f, (uint64_t)lba * ISO_DATA) != 0 || (got = fread(chunk, 1, want, f)) != want) {
                    ok = false;
                } else {
                    lba += (uint32_t)(want / ISO_DATA);
                }
            } else {
                size_t want = rem < ISO_DATA ? rem : ISO_DATA;
                if (!read_sector(f, &lay, lba++, chunk)) ok = false;
                got = want;
            }
            if (!ok || fwrite(chunk, 1, got, out) != got) {
                snprintf(err, err_cap, "I/O error while extracting %s.", e->rel_path);
                ok = false;
                break;
            }
            rem -= (uint32_t)got;
            copied += got;
            if (on_progress) on_progress(copied, list.total_bytes, e->rel_path, ctx);
        }
        if (fclose(out) != 0 && ok) {
            snprintf(err, err_cap, "Failed to flush %s.", e->rel_path);
            ok = false;
        }
    }
    if (ok && on_progress) on_progress(list.total_bytes, list.total_bytes, "Done", ctx);
    free(chunk);
    list_free(&list);
    fclose(f);
    return ok;
}

/* ---- extracted folder checks ---- */

static bool find_ci(const char *root, const char *rel, char *out, size_t cap)
{
    char cur[ISO_MAX_PATH * 4];
    snprintf(cur, sizeof cur, "%s", root);
    const char *p = rel;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t seglen = slash ? (size_t)(slash - p) : strlen(p);
        char seg[256], matched[256] = {0};
        if (!seglen || seglen >= sizeof seg) return false;
        memcpy(seg, p, seglen);
        seg[seglen] = '\0';
#ifdef _WIN32
        char pattern[ISO_MAX_PATH * 4];
        wchar_t wpat[ISO_MAX_PATH * 4];
        snprintf(pattern, sizeof pattern, "%s/*", cur);
        if (MultiByteToWideChar(CP_UTF8, 0, pattern, -1, wpat, (int)(sizeof wpat / sizeof wpat[0])) <= 0)
            return false;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(wpat, &fd);
        if (h == INVALID_HANDLE_VALUE) return false;
        do {
            char name[256];
            if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, sizeof name, NULL, NULL) > 0 &&
                iso_casecmp(name, seg) == 0) {
                snprintf(matched, sizeof matched, "%s", name);
                break;
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
#else
        DIR *d = opendir(cur);
        if (!d) return false;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (iso_casecmp(de->d_name, seg) == 0) {
                snprintf(matched, sizeof matched, "%s", de->d_name);
                break;
            }
        }
        closedir(d);
#endif
        if (!matched[0]) return false;
        size_t clen = strlen(cur);
        if (clen + 1 + strlen(matched) + 1 >= sizeof cur) return false;
        cur[clen] = '/';
        memcpy(cur + clen + 1, matched, strlen(matched) + 1);
        p = slash ? slash + 1 : p + seglen;
    }
    if (out && cap) snprintf(out, cap, "%s", cur);
    return true;
}

bool cith_iso9660_is_game_dir(const char *game_dir)
{
    char path[ISO_MAX_PATH * 4];
    return game_dir && *game_dir && find_ci(game_dir, "SYSTEM.CNF", path, sizeof path);
}

bool cith_iso9660_validate_game_dir(const char *game_dir, char *boot_path, size_t boot_cap,
                                    char *err, size_t err_cap)
{
    if (err && err_cap) err[0] = '\0';
    char cnf_path[ISO_MAX_PATH * 4];
    if (!game_dir || !find_ci(game_dir, "SYSTEM.CNF", cnf_path, sizeof cnf_path)) {
        snprintf(err, err_cap, "Folder is missing the disc's SYSTEM.CNF.");
        return false;
    }
    char cnf[4096] = {0}, boot[256];
    FILE *f = iso_fopen(cnf_path, "rb");
    size_t n = f ? fread(cnf, 1, sizeof cnf - 1, f) : 0;
    if (f) fclose(f);
    cnf[n] = '\0';
    if (!parse_boot2(cnf, boot, sizeof boot)) {
        snprintf(err, err_cap, "The disc's SYSTEM.CNF names no game executable.");
        return false;
    }
    char elf_path[ISO_MAX_PATH * 4];
    uint8_t hdr[64] = {0};
    f = find_ci(game_dir, boot, elf_path, sizeof elf_path) ? iso_fopen(elf_path, "rb") : NULL;
    n = f ? fread(hdr, 1, sizeof hdr, f) : 0;
    if (f) fclose(f);
    if (!is_mips_elf(hdr, n)) {
        snprintf(err, err_cap, "Folder is missing required disc file: %s", boot);
        return false;
    }
    for (int r = 0; r < REQUIRED_COUNT; ++r) {
        if (!find_ci(game_dir, REQUIRED_FILES[r], NULL, 0)) {
            snprintf(err, err_cap, "Folder is missing required disc file: %s", REQUIRED_FILES[r]);
            return false;
        }
    }
    if (boot_path && boot_cap) snprintf(boot_path, boot_cap, "%s", elf_path);
    return true;
}
