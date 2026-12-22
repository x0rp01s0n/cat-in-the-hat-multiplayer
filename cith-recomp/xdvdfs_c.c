#if !defined(_WIN32)
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "xdvdfs_c.h"
#include "disc_detect.h"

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
#include <sys/stat.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

enum {
    XDVDFS_SECTOR_SIZE = 2048,
    XDVDFS_VOLUME_SECTOR = 32,
    XDVDFS_ATTR_DIR = 0x10,
    XDVDFS_MAX_DIR_BYTES = 32 * 1024 * 1024,
    XDVDFS_MAX_DEPTH = 32,
    CITH_PAL_TITLE_ID = 0x56550028u,
    CITH_PAL_ENTRY = 0x0015BEA7u,
    CITH_NTSC_ENTRY = 0x001586F7u,
    XBE_ENTRY_KEY = 0xA8FC57ABu,
};

static const char XDVDFS_MAGIC[20] = "MICROSOFT*XBOX*MEDIA";

/* Common XDVDFS game partition offsets inside Xbox ISO formats:
 * 0x00000000: trimmed XISO
 * 0x18300000: full Redump original Xbox (XGD1) DVD image
 * 0x0FD90000: XGD2
 * 0x02080000: XGD3
 */
static const uint64_t KNOWN_OFFSETS[] = {
    0x0ULL, 0x18300000ULL, 0x0FD90000ULL, 0x02080000ULL
};

static const char *const REQUIRED_COMMON_FILES[] = {
    "default.xbe",
    "FMV/vug.xmv",
    "data/Menus/Global.wad",
    "data/Menus/Hub.wad",
    "data/Data1/Clock.wad",
    "data/Data2/Bath.wad",
    "data/sfx/Global.xwb",
    "data/Speech/CatFESpeech.xwb",
    "data/Music/GeneralMusic.xwb",
    "shaders/level.xvu",
    "shaders/level.xpu",
    "shaders/water.xvu",
    "shaders/matrixPaletteSkinning2.xvu",
};
enum { REQUIRED_COMMON_COUNT = (int)(sizeof REQUIRED_COMMON_FILES / sizeof REQUIRED_COMMON_FILES[0]) };

static const char *const REQUIRED_PAL_ONLY_FILES[] = {
    "FMV/intro1_UK.xmv",
    "data/Menus/Front_UK.wad",
};
static const char *const REQUIRED_NTSC_ONLY_FILES[] = {
    "FMV/intro1.xmv",
    "data/Menus/FrontEnd.wad",
};
enum { REQUIRED_REGION_COUNT = 2 };

typedef struct {
    bool is_dir;
    char *rel_path;
    uint32_t sector;
    uint32_t size;
} XdvdfsEntry;

typedef struct {
    XdvdfsEntry *items;
    size_t count;
    size_t cap;
    uint64_t total_bytes;
} EntryList;

static uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int seek64(FILE *f, uint64_t off)
{
#ifdef _WIN32
    return _fseeki64(f, (__int64)off, SEEK_SET);
#else
    return fseeko(f, (off_t)off, SEEK_SET);
#endif
}

static uint64_t file_size64(FILE *f)
{
#ifdef _WIN32
    if (_fseeki64(f, 0, SEEK_END) != 0) return 0;
    __int64 pos = _ftelli64(f);
    return pos > 0 ? (uint64_t)pos : 0;
#else
    if (fseeko(f, 0, SEEK_END) != 0) return 0;
    off_t pos = ftello(f);
    return pos > 0 ? (uint64_t)pos : 0;
#endif
}

static FILE *fopen_utf8(const char *path, const char *mode)
{
#ifdef _WIN32
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    int mlen = MultiByteToWideChar(CP_UTF8, 0, mode, -1, NULL, 0);
    if (wlen <= 0 || mlen <= 0) return fopen(path, mode);
    wchar_t *wpath = (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t));
    wchar_t *wmode = (wchar_t *)malloc((size_t)mlen * sizeof(wchar_t));
    if (!wpath || !wmode) {
        free(wpath);
        free(wmode);
        return NULL;
    }
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, wlen);
    MultiByteToWideChar(CP_UTF8, 0, mode, -1, wmode, mlen);
    FILE *f = _wfopen(wpath, wmode);
    free(wpath);
    free(wmode);
    return f;
#else
    return fopen(path, mode);
#endif
}

static bool mkdir_one(const char *path)
{
#ifdef _WIN32
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wlen > 0) {
        wchar_t *wpath = (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t));
        if (wpath) {
            MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, wlen);
            BOOL ok = CreateDirectoryW(wpath, NULL);
            DWORD e = GetLastError();
            free(wpath);
            return ok || e == ERROR_ALREADY_EXISTS;
        }
    }
    return _mkdir(path) == 0 || errno == EEXIST;
#else
    return mkdir(path, 0755) == 0 || errno == EEXIST;
#endif
}

static bool mkdir_p(const char *path)
{
    size_t len = strlen(path);
    if (!len || len >= 4096) return false;
    char *buf = (char *)malloc(len + 1);
    if (!buf) return false;
    memcpy(buf, path, len + 1);
    for (size_t i = 1; i < len; ++i) {
        if (buf[i] == '/' || buf[i] == '\\') {
#ifdef _WIN32
            if (i == 2 && buf[1] == ':') continue;
#endif
            char saved = buf[i];
            buf[i] = '\0';
            if (buf[0] && !mkdir_one(buf)) {
                free(buf);
                return false;
            }
            buf[i] = saved;
        }
    }
    bool ok = mkdir_one(buf);
    free(buf);
    return ok;
}

static int path_casecmp(const char *a, const char *b)
{
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca == '\\') ca = '/';
        if (cb == '\\') cb = '/';
        ca = (unsigned char)tolower(ca);
        cb = (unsigned char)tolower(cb);
        if (ca != cb) return (int)ca - (int)cb;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static void entry_list_free(EntryList *list)
{
    for (size_t i = 0; i < list->count; ++i)
        free(list->items[i].rel_path);
    free(list->items);
    memset(list, 0, sizeof *list);
}

static bool entry_list_push(EntryList *list, bool is_dir, const char *rel_path,
                            uint32_t sector, uint32_t size)
{
    if (list->count == list->cap) {
        size_t ncap = list->cap ? list->cap * 2 : 256;
        XdvdfsEntry *grown = (XdvdfsEntry *)realloc(list->items, ncap * sizeof *grown);
        if (!grown) return false;
        list->items = grown;
        list->cap = ncap;
    }
    size_t plen = strlen(rel_path);
    char *copy = (char *)malloc(plen + 1);
    if (!copy) return false;
    memcpy(copy, rel_path, plen + 1);
    list->items[list->count++] = (XdvdfsEntry){is_dir, copy, sector, size};
    if (!is_dir) list->total_bytes += size;
    return true;
}

static bool find_partition(FILE *f, uint64_t total_size,
                           uint64_t *out_base, uint32_t *out_root_sector, uint32_t *out_root_size)
{
    uint8_t sector[XDVDFS_SECTOR_SIZE];
    for (size_t i = 0; i < sizeof KNOWN_OFFSETS / sizeof KNOWN_OFFSETS[0]; ++i) {
        uint64_t base = KNOWN_OFFSETS[i];
        uint64_t hdr_off = base + (uint64_t)XDVDFS_VOLUME_SECTOR * XDVDFS_SECTOR_SIZE;
        if (hdr_off + XDVDFS_SECTOR_SIZE > total_size) continue;
        if (seek64(f, hdr_off) != 0) continue;
        if (fread(sector, 1, XDVDFS_SECTOR_SIZE, f) != XDVDFS_SECTOR_SIZE) continue;
        if (memcmp(sector, XDVDFS_MAGIC, 20) == 0 &&
            memcmp(sector + 0x7EC, XDVDFS_MAGIC, 20) == 0) {
            *out_base = base;
            *out_root_sector = rd_le32(sector + 20);
            *out_root_size = rd_le32(sector + 24);
            return true;
        }
    }
    return false;
}

static bool walk_dir(FILE *f, uint64_t iso_size, uint64_t base,
                     uint32_t dir_sector, uint32_t dir_size,
                     const char *prefix, int depth, EntryList *out,
                     char *err, size_t err_cap)
{
    if (dir_size == 0) return true;
    if (depth > XDVDFS_MAX_DEPTH) {
        snprintf(err, err_cap, "ISO directory nesting is too deep.");
        return false;
    }
    if (dir_size > XDVDFS_MAX_DIR_BYTES) {
        snprintf(err, err_cap, "Corrupt XDVDFS directory table.");
        return false;
    }
    uint64_t table_off = base + (uint64_t)dir_sector * XDVDFS_SECTOR_SIZE;
    if (table_off + dir_size > iso_size) {
        snprintf(err, err_cap, "Truncated ISO image (directory table past end of file).");
        return false;
    }
    uint8_t *table = (uint8_t *)malloc(dir_size);
    if (!table) {
        snprintf(err, err_cap, "Out of memory reading ISO directory.");
        return false;
    }
    if (seek64(f, table_off) != 0 || fread(table, 1, dir_size, f) != dir_size) {
        free(table);
        snprintf(err, err_cap, "Failed to read ISO directory table.");
        return false;
    }

    size_t max_nodes = (dir_size / 4) + 1;
    uint8_t *visited = (uint8_t *)calloc(max_nodes, 1);
    uint32_t *stack = (uint32_t *)malloc(max_nodes * sizeof(uint32_t));
    if (!visited || !stack) {
        free(visited);
        free(stack);
        free(table);
        snprintf(err, err_cap, "Out of memory walking ISO directory.");
        return false;
    }

    size_t sp = 0;
    stack[sp++] = 0;
    bool ok = true;

    while (sp > 0 && ok) {
        uint32_t off = stack[--sp];
        if ((off & 3u) != 0 || off + 14u > dir_size) continue;
        size_t node_idx = off / 4u;
        if (visited[node_idx]) continue;
        visited[node_idx] = 1;

        uint16_t left = rd_le16(table + off);
        uint16_t right = rd_le16(table + off + 2);
        uint32_t sector = rd_le32(table + off + 4);
        uint32_t size = rd_le32(table + off + 8);
        uint8_t attrs = table[off + 12];
        uint8_t name_len = table[off + 13];

        if (right && right != 0xFFFFu && sp < max_nodes) stack[sp++] = (uint32_t)right * 4u;
        if (left && left != 0xFFFFu && sp < max_nodes) stack[sp++] = (uint32_t)left * 4u;

        if (off + 14u + name_len > dir_size || name_len == 0) {
            snprintf(err, err_cap, "Corrupt entry name in ISO.");
            ok = false;
            break;
        }
        char name[256];
        memcpy(name, table + off + 14u, name_len);
        name[name_len] = '\0';

        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
            strchr(name, '/') || strchr(name, '\\')) {
            snprintf(err, err_cap, "Unsafe filename in ISO: %s", name);
            ok = false;
            break;
        }

        size_t plen = strlen(prefix);
        size_t full_len = plen + (plen ? 1 : 0) + name_len;
        char *rel = (char *)malloc(full_len + 1);
        if (!rel) {
            snprintf(err, err_cap, "Out of memory building path.");
            ok = false;
            break;
        }
        if (plen) {
            memcpy(rel, prefix, plen);
            rel[plen] = '/';
            memcpy(rel + plen + 1, name, name_len + 1);
        } else {
            memcpy(rel, name, name_len + 1);
        }

        bool is_dir = (attrs & XDVDFS_ATTR_DIR) != 0;
        if (!entry_list_push(out, is_dir, rel, sector, size)) {
            free(rel);
            snprintf(err, err_cap, "Out of memory recording ISO entry.");
            ok = false;
            break;
        }
        if (is_dir) {
            ok = walk_dir(f, iso_size, base, sector, size, rel, depth + 1, out, err, err_cap);
        }
        free(rel);
    }

    free(visited);
    free(stack);
    free(table);
    return ok;
}

static bool validate_xbe_bytes(const uint8_t *xbe, size_t len, bool *out_is_ntsc, char *err, size_t err_cap)
{
    if (out_is_ntsc) *out_is_ntsc = false;
    if (len < 0x180 || memcmp(xbe, "XBEH", 4) != 0) {
        snprintf(err, err_cap, "default.xbe is not a valid Xbox executable.");
        return false;
    }
    uint32_t base = rd_le32(xbe + 0x104);
    uint32_t cert_va = rd_le32(xbe + 0x118);
    if (cert_va < base || (size_t)(cert_va - base) + 12 > len) {
        snprintf(err, err_cap, "default.xbe has an invalid certificate header.");
        return false;
    }
    uint32_t cert_off = cert_va - base;
    uint32_t title_id = rd_le32(xbe + cert_off + 8);
    uint32_t entry = rd_le32(xbe + 0x128) ^ XBE_ENTRY_KEY;
    if (title_id == CITH_PAL_TITLE_ID && entry == CITH_PAL_ENTRY) {
        if (out_is_ntsc) *out_is_ntsc = false;
        return true;
    }
    if (title_id == CITH_PAL_TITLE_ID && entry == CITH_NTSC_ENTRY) {
        if (out_is_ntsc) *out_is_ntsc = true;
        return true;
    }
    snprintf(err, err_cap,
             "Unsupported disc (expected retail Xbox PAL or NTSC VU-040, got ID 0x%08X entry 0x%08X).",
             (unsigned)title_id, (unsigned)entry);
    return false;
}

bool cith_xdvdfs_unpack_and_validate(const char *iso_path, const char *dest_dir,
                                     CithUnpackProgressFn on_progress, void *ctx,
                                     volatile int *cancel_flag,
                                     char *err, size_t err_cap)
{
    if (err && err_cap) err[0] = '\0';
    if (!iso_path || !*iso_path || !dest_dir || !*dest_dir) {
        snprintf(err, err_cap, "Missing ISO or destination path.");
        return false;
    }

    FILE *f = fopen_utf8(iso_path, "rb");
    if (!f) {
        snprintf(err, err_cap, "Could not open ISO file.");
        return false;
    }
    uint64_t iso_size = file_size64(f);
    uint64_t base = 0;
    uint32_t root_sector = 0, root_size = 0;
    if (!find_partition(f, iso_size, &base, &root_sector, &root_size)) {
        fclose(f);
        CithDiscInfo dinfo;
        if (cith_detect_disc(iso_path, &dinfo) &&
            (dinfo.kind == CITH_DISC_PS2_PAL || dinfo.kind == CITH_DISC_PS2_NTSC ||
             dinfo.kind == CITH_DISC_PS2_OTHER)) {
            snprintf(err, err_cap, "This disc image uses a different file system; please drop it on Setup again.");
        } else {
            snprintf(err, err_cap, "Not a recognized Xbox ISO / XISO image.");
        }
        return false;
    }
    EntryList list = {0};
    if (!walk_dir(f, iso_size, base, root_sector, root_size, "", 0, &list, err, err_cap)) {
        entry_list_free(&list);
        fclose(f);
        return false;
    }

    /* Validate default.xbe FIRST to determine PAL vs NTSC region, then verify all 15 required files. */
    const XdvdfsEntry *xbe_entry = NULL;
    for (int r = 0; r < REQUIRED_COMMON_COUNT; ++r) {
        const XdvdfsEntry *found = NULL;
        for (size_t i = 0; i < list.count; ++i) {
            if (!list.items[i].is_dir && list.items[i].size > 0 &&
                path_casecmp(list.items[i].rel_path, REQUIRED_COMMON_FILES[r]) == 0) {
                found = &list.items[i];
                break;
            }
        }
        if (!found) {
            snprintf(err, err_cap, "Not a valid Cat in the Hat disc (missing %s).", REQUIRED_COMMON_FILES[r]);
            entry_list_free(&list);
            fclose(f);
            return false;
        }
        if (r == 0) xbe_entry = found;
    }

    uint64_t xbe_off = base + (uint64_t)xbe_entry->sector * XDVDFS_SECTOR_SIZE;
    if (xbe_entry->size < 0x200 || xbe_entry->size > 32u * 1024u * 1024u ||
        xbe_off + xbe_entry->size > iso_size) {
        snprintf(err, err_cap, "default.xbe is truncated or invalid inside this ISO.");
        entry_list_free(&list);
        fclose(f);
        return false;
    }
    uint8_t *xbe_buf = (uint8_t *)malloc(xbe_entry->size);
    if (!xbe_buf) {
        snprintf(err, err_cap, "Out of memory validating default.xbe.");
        entry_list_free(&list);
        fclose(f);
        return false;
    }
    bool is_ntsc = false;
    bool xbe_ok = seek64(f, xbe_off) == 0 &&
                  fread(xbe_buf, 1, xbe_entry->size, f) == xbe_entry->size &&
                  validate_xbe_bytes(xbe_buf, xbe_entry->size, &is_ntsc, err, err_cap);
    free(xbe_buf);
    if (!xbe_ok) {
        if (err && !err[0]) snprintf(err, err_cap, "Failed to validate default.xbe.");
        entry_list_free(&list);
        fclose(f);
        return false;
    }

    const char *const *region_files = is_ntsc ? REQUIRED_NTSC_ONLY_FILES : REQUIRED_PAL_ONLY_FILES;
    for (int r = 0; r < REQUIRED_REGION_COUNT; ++r) {
        bool found = false;
        for (size_t i = 0; i < list.count; ++i) {
            if (!list.items[i].is_dir && list.items[i].size > 0 &&
                path_casecmp(list.items[i].rel_path, region_files[r]) == 0) {
                found = true;
                break;
            }
        }
        if (!found) {
            snprintf(err, err_cap, "Not a valid %s Cat in the Hat disc (missing %s).",
                     is_ntsc ? "NTSC" : "PAL", region_files[r]);
            entry_list_free(&list);
            fclose(f);
            return false;
        }
    }

    /* Extract all files with live progress updates. */
    if (!mkdir_p(dest_dir)) {
        snprintf(err, err_cap, "Could not create install folder.");
        entry_list_free(&list);
        fclose(f);
        return false;
    }

    enum { CHUNK_BYTES = 1024 * 1024 };
    uint8_t *chunk = (uint8_t *)malloc(CHUNK_BYTES);
    if (!chunk) {
        snprintf(err, err_cap, "Out of memory allocating copy buffer.");
        entry_list_free(&list);
        fclose(f);
        return false;
    }

    uint64_t copied = 0;
    bool ok = true;
    size_t dest_len = strlen(dest_dir);

    for (size_t i = 0; i < list.count && ok; ++i) {
        if (cancel_flag && *cancel_flag) {
            snprintf(err, err_cap, "Import cancelled.");
            ok = false;
            break;
        }
        const XdvdfsEntry *e = &list.items[i];
        size_t rel_len = strlen(e->rel_path);
        char *target = (char *)malloc(dest_len + 1 + rel_len + 1);
        if (!target) {
            snprintf(err, err_cap, "Out of memory building target path.");
            ok = false;
            break;
        }
        memcpy(target, dest_dir, dest_len);
        target[dest_len] = '/';
        memcpy(target + dest_len + 1, e->rel_path, rel_len + 1);

        if (e->is_dir) {
            if (!mkdir_p(target)) {
                snprintf(err, err_cap, "Could not create directory %s.", e->rel_path);
                ok = false;
            }
            free(target);
            continue;
        }

        /* Ensure parent directory exists */
        char *slash = strrchr(target, '/');
        if (slash && slash > target) {
            *slash = '\0';
            if (!mkdir_p(target)) {
                snprintf(err, err_cap, "Could not create parent folder for %s.", e->rel_path);
                ok = false;
                free(target);
                break;
            }
            *slash = '/';
        }

        uint64_t data_off = base + (uint64_t)e->sector * XDVDFS_SECTOR_SIZE;
        if (data_off + e->size > iso_size || seek64(f, data_off) != 0) {
            snprintf(err, err_cap, "Truncated ISO while extracting %s.", e->rel_path);
            ok = false;
            free(target);
            break;
        }

        FILE *out = fopen_utf8(target, "wb");
        if (!out) {
            snprintf(err, err_cap, "Could not write %s.", e->rel_path);
            ok = false;
            free(target);
            break;
        }

        uint32_t rem = e->size;
        while (rem > 0) {
            if (cancel_flag && *cancel_flag) {
                snprintf(err, err_cap, "Import cancelled.");
                ok = false;
                break;
            }
            size_t want = rem < CHUNK_BYTES ? rem : CHUNK_BYTES;
            size_t got = fread(chunk, 1, want, f);
            if (got != want || fwrite(chunk, 1, got, out) != got) {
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
        free(target);
    }

    if (ok && on_progress)
        on_progress(list.total_bytes, list.total_bytes, "Done", ctx);

    free(chunk);
    entry_list_free(&list);
    fclose(f);
    return ok;
}

static bool find_case_insensitive_file(const char *root, const char *rel,
                                       char *resolved, size_t resolved_cap, uint64_t *out_size)
{
    char cur[4096];
    snprintf(cur, sizeof cur, "%s", root);
    const char *p = rel;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t seglen = slash ? (size_t)(slash - p) : strlen(p);
        char seg[256];
        if (seglen == 0 || seglen >= sizeof seg) return false;
        memcpy(seg, p, seglen);
        seg[seglen] = '\0';

        char matched[256] = {0};
#ifdef _WIN32
        char pattern[4096];
        snprintf(pattern, sizeof pattern, "%s/*", cur);
        int wlen = MultiByteToWideChar(CP_UTF8, 0, pattern, -1, NULL, 0);
        wchar_t *wpat = wlen > 0 ? (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t)) : NULL;
        WIN32_FIND_DATAW fd;
        HANDLE h = INVALID_HANDLE_VALUE;
        if (wpat) {
            MultiByteToWideChar(CP_UTF8, 0, pattern, -1, wpat, wlen);
            h = FindFirstFileW(wpat, &fd);
            free(wpat);
        }
        if (h == INVALID_HANDLE_VALUE) return false;
        do {
            char name[256];
            if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, sizeof name, NULL, NULL) > 0 &&
                path_casecmp(name, seg) == 0) {
                snprintf(matched, sizeof matched, "%s", name);
                if (!slash && out_size)
                    *out_size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                break;
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
#else
        DIR *d = opendir(cur);
        if (!d) return false;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (path_casecmp(de->d_name, seg) == 0) {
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
        strcpy(cur + clen + 1, matched);
        p = slash ? slash + 1 : p + seglen;
    }

#ifndef _WIN32
    struct stat st;
    if (stat(cur, &st) != 0 || !S_ISREG(st.st_mode)) return false;
    if (out_size) *out_size = (uint64_t)st.st_size;
#endif
    if (resolved && resolved_cap) snprintf(resolved, resolved_cap, "%s", cur);
    return true;
}

bool cith_validate_extracted_game_dir(const char *game_dir, char *err, size_t err_cap)
{
    if (err && err_cap) err[0] = '\0';
    if (!game_dir || !*game_dir) {
        snprintf(err, err_cap, "Missing game directory.");
        return false;
    }
    char xbe_path[4096] = {0};
    for (int r = 0; r < REQUIRED_COMMON_COUNT; ++r) {
        char found_path[4096];
        uint64_t sz = 0;
        if (!find_case_insensitive_file(game_dir, REQUIRED_COMMON_FILES[r], found_path, sizeof found_path, &sz) || sz == 0) {
            snprintf(err, err_cap, "Folder is missing required disc file: %s", REQUIRED_COMMON_FILES[r]);
            return false;
        }
        if (r == 0) snprintf(xbe_path, sizeof xbe_path, "%s", found_path);
    }
    FILE *f = fopen_utf8(xbe_path, "rb");
    if (!f) {
        snprintf(err, err_cap, "Could not open default.xbe.");
        return false;
    }
    uint64_t sz = file_size64(f);
    if (sz < 0x200 || sz > 32u * 1024u * 1024u) {
        fclose(f);
        snprintf(err, err_cap, "default.xbe has unexpected size.");
        return false;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) {
        fclose(f);
        snprintf(err, err_cap, "Out of memory validating default.xbe.");
        return false;
    }
    bool is_ntsc = false;
    bool ok = seek64(f, 0) == 0 && fread(buf, 1, (size_t)sz, f) == (size_t)sz &&
              validate_xbe_bytes(buf, (size_t)sz, &is_ntsc, err, err_cap);
    free(buf);
    fclose(f);
    if (!ok) return false;
    const char *const *region_files = is_ntsc ? REQUIRED_NTSC_ONLY_FILES : REQUIRED_PAL_ONLY_FILES;
    for (int r = 0; r < REQUIRED_REGION_COUNT; ++r) {
        char found_path[4096];
        uint64_t rsz = 0;
        if (!find_case_insensitive_file(game_dir, region_files[r], found_path, sizeof found_path, &rsz) || rsz == 0) {
            snprintf(err, err_cap, "Folder is missing required %s disc file: %s",
                     is_ntsc ? "NTSC" : "PAL", region_files[r]);
            return false;
        }
    }
    return true;
}
