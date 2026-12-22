#if !defined(_WIN32)
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "disc_detect.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <sys/stat.h>
#else
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>
#endif

enum {
    CITH_XBOX_TITLE_ID = 0x56550028u,
    CITH_XBOX_PAL_ENTRY = 0x0015BEA7u,
    CITH_XBOX_NTSC_ENTRY = 0x001586F7u,
    XBE_RETAIL_ENTRY_KEY = 0xA8FC57ABu,
    XBE_DEBUG_ENTRY_KEY = 0x94859D4Bu,
    ELF_EM_MIPS = 8u,
};

static const char XDVDFS_MAGIC[20] = "MICROSOFT*XBOX*MEDIA";
static const uint64_t XBOX_PART_OFFSETS[] = {
    0x0ULL, 0x18300000ULL, 0x0FD90000ULL, 0x02080000ULL
};

static uint16_t rd16le(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int seek64_dd(FILE *f, uint64_t off)
{
#ifdef _WIN32
    return _fseeki64(f, (__int64)off, SEEK_SET);
#else
    return fseeko(f, (off_t)off, SEEK_SET);
#endif
}

static uint64_t fsize64_dd(FILE *f)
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

static FILE *fopen_dd(const char *path)
{
#ifdef _WIN32
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wlen <= 0) return fopen(path, "rb");
    wchar_t *wpath = (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t));
    if (!wpath) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, wlen);
    FILE *f = _wfopen(wpath, L"rb");
    free(wpath);
    return f;
#else
    return fopen(path, "rb");
#endif
}

static bool is_dir_dd(const char *path)
{
#ifdef _WIN32
    struct _stat64 st;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wlen > 0) {
        wchar_t *wpath = (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t));
        if (wpath) {
            MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, wlen);
            int rc = _wstat64(wpath, &st);
            free(wpath);
            return rc == 0 && (st.st_mode & _S_IFDIR) != 0;
        }
    }
    return false;
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

static int ascii_casecmp(const char *a, const char *b)
{
    while (*a && *b) {
        int ca = tolower((unsigned char)*a++);
        int cb = tolower((unsigned char)*b++);
        if (ca != cb) return ca - cb;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

const char *cith_disc_kind_target_id(CithDiscKind kind)
{
    switch (kind) {
    case CITH_DISC_XBOX_PAL:  return "xbox-pal";
    case CITH_DISC_XBOX_NTSC: return "xbox-ntsc";
    case CITH_DISC_PS2_PAL:   return "ps2-pal";
    case CITH_DISC_PS2_NTSC:  return "ps2-ntsc";
    case CITH_DISC_XBOX_OTHER: return "xbox-other";
    case CITH_DISC_PS2_OTHER:  return "ps2-other";
    default:                  return "unknown";
    }
}

/* Classify an Xbox XBE header (>= 0x400 bytes) into CithDiscInfo. */
static bool classify_xbe_header(const uint8_t *hdr, size_t len, uint32_t total_size,
                                CithDiscInfo *out)
{
    if (len < 0x180 || memcmp(hdr, "XBEH", 4) != 0)
        return false;
    uint32_t base = rd32le(hdr + 0x104);
    uint32_t raw_entry = rd32le(hdr + 0x128);
    uint32_t cert_va = rd32le(hdr + 0x118);
    if (cert_va < base || (size_t)(cert_va - base) + 0xB0 > len)
        return false;
    const uint8_t *cert = hdr + (cert_va - base);
    uint32_t title_id = rd32le(cert + 0x08);
    uint32_t region = rd32le(cert + 0xA0);

    uint32_t entry = raw_entry ^ XBE_RETAIL_ENTRY_KEY;
    if (entry < base || entry >= base + 0x01000000u)
        entry = raw_entry ^ XBE_DEBUG_ENTRY_KEY;

    out->arch = CITH_ARCH_X86_32;
    out->title_id = title_id;
    out->region_flags = region;
    out->entry_va = entry;
    out->exe_size = total_size;
    snprintf(out->boot_exe, sizeof out->boot_exe, "default.xbe");

    if (title_id != CITH_XBOX_TITLE_ID) {
        out->kind = CITH_DISC_XBOX_OTHER;
        snprintf(out->serial, sizeof out->serial, "%08X", title_id);
        snprintf(out->target_id, sizeof out->target_id, "%s", cith_disc_kind_target_id(out->kind));
        snprintf(out->summary, sizeof out->summary,
                 "Other Xbox title (TitleID 0x%08X, entry 0x%08X)", title_id, entry);
        return true;
    }

    snprintf(out->serial, sizeof out->serial, "VU-040");
    if (entry == CITH_XBOX_PAL_ENTRY || (region & 0x4u)) {
        out->kind = CITH_DISC_XBOX_PAL;
        snprintf(out->target_id, sizeof out->target_id, "xbox-pal");
        snprintf(out->summary, sizeof out->summary,
                 "Xbox PAL (VU-040, TitleID 0x%08X, x86 entry 0x%08X)", title_id, entry);
    } else {
        out->kind = CITH_DISC_XBOX_NTSC;
        snprintf(out->target_id, sizeof out->target_id, "xbox-ntsc");
        snprintf(out->summary, sizeof out->summary,
                 "Xbox NTSC (VU-040, TitleID 0x%08X, x86 entry 0x%08X)", title_id, entry);
    }
    return true;
}

/* Classify a PS2 SYSTEM.CNF + optional MIPS R5900 ELF header into CithDiscInfo. */
static bool classify_ps2_cnf_and_elf(const char *cnf_text,
                                     const uint8_t *elf_hdr, size_t elf_hdr_len,
                                     uint32_t elf_total_size, CithDiscInfo *out)
{
    if (!cnf_text || !strstr(cnf_text, "BOOT2"))
        return false;

    /* Extract BOOT2 = cdrom0:\SLUS_206.39;1 */
    char boot_name[64] = {0};
    int vmode_pal = -1;
    const char *b2 = strstr(cnf_text, "BOOT2");
    if (b2) {
        const char *eq = strchr(b2, '=');
        if (eq) {
            const char *p = eq + 1;
            while (*p && (*p == ' ' || *p == '\t')) p++;
            const char *last_sep = NULL;
            const char *end = p;
            while (*end && *end != '\r' && *end != '\n' && *end != ';') {
                if (*end == '\\' || *end == '/' || *end == ':')
                    last_sep = end;
                end++;
            }
            const char *start = last_sep ? last_sep + 1 : p;
            while (end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
            size_t blen = (size_t)(end - start);
            if (blen > 0 && blen < sizeof boot_name) {
                memcpy(boot_name, start, blen);
                boot_name[blen] = '\0';
            }
        }
    }
    const char *vm = strstr(cnf_text, "VMODE");
    if (vm) {
        const char *eq = strchr(vm, '=');
        if (eq) {
            if (strstr(eq, "PAL")) vmode_pal = 1;
            else if (strstr(eq, "NTSC")) vmode_pal = 0;
        }
    }
    if (!boot_name[0])
        return false;

    /* Infer PAL vs NTSC from serial prefix when VMODE is absent (SLES/SCES = PAL). */
    bool is_pal = (vmode_pal == 1) ||
                  strncmp(boot_name, "SLES", 4) == 0 || strncmp(boot_name, "sles", 4) == 0 ||
                  strncmp(boot_name, "SCES", 4) == 0 || strncmp(boot_name, "sces", 4) == 0;
    bool is_ntsc = (vmode_pal == 0) ||
                   strncmp(boot_name, "SLUS", 4) == 0 || strncmp(boot_name, "slus", 4) == 0 ||
                   strncmp(boot_name, "SCUS", 4) == 0 || strncmp(boot_name, "SLPM", 4) == 0 ||
                   strncmp(boot_name, "SLPS", 4) == 0;

    uint32_t entry_va = 0;
    bool valid_mips_elf = false;
    if (elf_hdr && elf_hdr_len >= 52 &&
        elf_hdr[0] == 0x7Fu && elf_hdr[1] == 'E' && elf_hdr[2] == 'L' && elf_hdr[3] == 'F' &&
        elf_hdr[4] == 1u /* ELFCLASS32 */ && elf_hdr[5] == 1u /* ELFDATA2LSB */ &&
        rd16le(elf_hdr + 18) == ELF_EM_MIPS) {
        valid_mips_elf = true;
        entry_va = rd32le(elf_hdr + 24);
    }

    out->arch = CITH_ARCH_MIPS_R5900;
    out->title_id = 0;
    out->region_flags = is_pal ? 4u : 1u;
    out->entry_va = entry_va;
    out->exe_size = elf_total_size;
    snprintf(out->boot_exe, sizeof out->boot_exe, "%s", boot_name);
    for (size_t i = 0; i < sizeof out->serial - 1 && boot_name[i]; ++i)
        out->serial[i] = (char)toupper((unsigned char)boot_name[i]);

    if (is_pal) {
        out->kind = CITH_DISC_PS2_PAL;
        snprintf(out->target_id, sizeof out->target_id, "ps2-pal");
    } else if (is_ntsc) {
        out->kind = CITH_DISC_PS2_NTSC;
        snprintf(out->target_id, sizeof out->target_id, "ps2-ntsc");
    } else {
        out->kind = CITH_DISC_PS2_OTHER;
        snprintf(out->target_id, sizeof out->target_id, "ps2-other");
    }

    if (valid_mips_elf) {
        snprintf(out->summary, sizeof out->summary,
                 "PlayStation 2 %s (%s, MIPS R5900 ELF32 entry 0x%08X)",
                 is_pal ? "PAL" : "NTSC", out->serial, entry_va);
    } else {
        snprintf(out->summary, sizeof out->summary,
                 "PlayStation 2 %s (%s, SYSTEM.CNF detected)",
                 is_pal ? "PAL" : "NTSC", out->serial);
    }
    return true;
}

/* Read one logical 2048-byte user sector from an ISO (2048/sector) or raw BIN (2352/sector). */
static bool iso_read_sector(FILE *f, uint32_t lba, uint32_t sector_size, uint32_t data_off,
                            uint8_t buf[2048])
{
    uint64_t off = (uint64_t)lba * (uint64_t)sector_size + (uint64_t)data_off;
    if (seek64_dd(f, off) != 0) return false;
    return fread(buf, 1, 2048, f) == 2048;
}

static bool iso_read_bytes(FILE *f, uint32_t lba, uint32_t byte_len,
                           uint32_t sector_size, uint32_t data_off, uint8_t *dst)
{
    uint32_t rem = byte_len;
    uint32_t cur = lba;
    uint8_t sec[2048];
    while (rem > 0) {
        if (!iso_read_sector(f, cur++, sector_size, data_off, sec))
            return false;
        uint32_t chunk = rem < 2048u ? rem : 2048u;
        memcpy(dst, sec, chunk);
        dst += chunk;
        rem -= chunk;
    }
    return true;
}

/* Find a top-level file in an ISO9660 root directory extent (case-insensitive, strips ';1'). */
static bool iso9660_find_root_file(FILE *f, uint32_t root_lba, uint32_t root_size,
                                   uint32_t sector_size, uint32_t data_off,
                                   const char *want_name,
                                   uint32_t *out_lba, uint32_t *out_size)
{
    if (!root_lba || !root_size || root_size > 2 * 1024 * 1024)
        return false;
    uint32_t aligned = (root_size + 2047u) & ~2047u;
    uint8_t *dir = (uint8_t *)malloc(aligned);
    if (!dir) return false;
    if (!iso_read_bytes(f, root_lba, root_size, sector_size, data_off, dir)) {
        free(dir);
        return false;
    }
    bool found = false;
    size_t pos = 0;
    while (pos < root_size) {
        uint8_t rec_len = dir[pos];
        if (rec_len == 0) {
            /* Advance to next 2048-byte sector boundary */
            size_t next_sec = (pos + 2048u) & ~(size_t)2047u;
            if (next_sec <= pos) break;
            pos = next_sec;
            continue;
        }
        if (pos + rec_len > root_size || rec_len < 34)
            break;
        uint8_t flags = dir[pos + 25];
        uint8_t name_len = dir[pos + 32];
        if (!(flags & 0x02u) && name_len > 0 && pos + 33u + name_len <= pos + rec_len) {
            char name[128] = {0};
            size_t copy_n = name_len < sizeof name - 1 ? name_len : sizeof name - 1;
            memcpy(name, dir + pos + 33, copy_n);
            name[copy_n] = '\0';
            char *semi = strchr(name, ';');
            if (semi) *semi = '\0';
            /* Strip trailing '.' if ISO9660 file had no extension */
            size_t nl = strlen(name);
            if (nl > 0 && name[nl - 1] == '.') name[nl - 1] = '\0';
            if (ascii_casecmp(name, want_name) == 0) {
                *out_lba = rd32le(dir + pos + 2);
                *out_size = rd32le(dir + pos + 10);
                found = true;
                break;
            }
        }
        pos += rec_len;
    }
    free(dir);
    return found;
}

static bool probe_iso9660_ps2(FILE *f, uint64_t img_size, CithDiscInfo *out)
{
    static const struct { uint32_t sec_sz; uint32_t data_off; } layouts[] = {
        { 2048u, 0u },   /* Standard DVD / CD ISO */
        { 2352u, 24u },  /* Raw Mode 2 Form 1 BIN */
        { 2352u, 16u },  /* Raw Mode 1 BIN */
    };
    uint8_t pvd[2048];
    for (size_t li = 0; li < sizeof layouts / sizeof layouts[0]; ++li) {
        uint32_t sec_sz = layouts[li].sec_sz;
        uint32_t doff = layouts[li].data_off;
        if (img_size < (uint64_t)17u * sec_sz)
            continue;
        if (!iso_read_sector(f, 16u, sec_sz, doff, pvd))
            continue;
        if (pvd[0] != 0x01u || memcmp(pvd + 1, "CD001", 5) != 0)
            continue;
        /* Root directory record starts at PVD + 156 */
        uint32_t root_lba = rd32le(pvd + 156 + 2);
        uint32_t root_size = rd32le(pvd + 156 + 10);
        uint32_t cnf_lba = 0, cnf_size = 0;
        if (!iso9660_find_root_file(f, root_lba, root_size, sec_sz, doff,
                                    "SYSTEM.CNF", &cnf_lba, &cnf_size))
            continue;
        if (cnf_size == 0 || cnf_size > 16384u)
            continue;
        char cnf_buf[16385] = {0};
        if (!iso_read_bytes(f, cnf_lba, cnf_size, sec_sz, doff, (uint8_t *)cnf_buf))
            continue;
        cnf_buf[cnf_size] = '\0';

        CithDiscInfo tmp;
        memset(&tmp, 0, sizeof tmp);
        if (!classify_ps2_cnf_and_elf(cnf_buf, NULL, 0, 0, &tmp))
            continue;

        uint32_t elf_lba = 0, elf_size = 0;
        uint8_t elf_hdr[64] = {0};
        bool got_elf = iso9660_find_root_file(f, root_lba, root_size, sec_sz, doff,
                                              tmp.boot_exe, &elf_lba, &elf_size) &&
                       elf_size >= 64u &&
                       iso_read_bytes(f, elf_lba, 64u, sec_sz, doff, elf_hdr);

        memset(out, 0, sizeof *out);
        out->partition_offset = 0;
        out->sector_size = sec_sz;
        return classify_ps2_cnf_and_elf(cnf_buf, got_elf ? elf_hdr : NULL,
                                        got_elf ? sizeof elf_hdr : 0, elf_size, out);
    }
    return false;
}

/* Search XDVDFS root directory tree for default.xbe */
static bool xdvdfs_find_xbe(FILE *f, uint64_t part_off, uint32_t root_sec, uint32_t root_sz,
                            uint32_t *out_sec, uint32_t *out_sz)
{
    if (!root_sec || !root_sz || root_sz > 4 * 1024 * 1024)
        return false;
    uint8_t *buf = (uint8_t *)malloc(root_sz);
    if (!buf) return false;
    if (seek64_dd(f, part_off + (uint64_t)root_sec * 2048ULL) != 0 ||
        fread(buf, 1, root_sz, f) != root_sz) {
        free(buf);
        return false;
    }
    uint32_t stack[256];
    int sp = 0;
    stack[sp++] = 0;
    bool found = false;
    int visited = 0;
    while (sp > 0 && visited < 4096) {
        uint32_t off = stack[--sp];
        visited++;
        size_t b = (size_t)off * 4u;
        if (b + 14 > root_sz) continue;
        uint16_t left = rd16le(buf + b);
        uint16_t right = rd16le(buf + b + 2);
        uint32_t fsec = rd32le(buf + b + 4);
        uint32_t fsz = rd32le(buf + b + 8);
        uint8_t attr = buf[b + 12];
        uint8_t nlen = buf[b + 13];
        if (b + 14 + nlen > root_sz) continue;
        if (!(attr & 0x10u) && nlen == 11) {
            char nm[12];
            memcpy(nm, buf + b + 14, 11);
            nm[11] = '\0';
            if (ascii_casecmp(nm, "default.xbe") == 0) {
                *out_sec = fsec;
                *out_sz = fsz;
                found = true;
                break;
            }
        }
        if (right && right != 0xFFFFu && sp < 256) stack[sp++] = right;
        if (left && left != 0xFFFFu && sp < 256) stack[sp++] = left;
    }
    free(buf);
    return found;
}

static bool probe_xdvdfs_xbox(FILE *f, uint64_t img_size, CithDiscInfo *out)
{
    uint8_t sec[2048];
    for (size_t i = 0; i < sizeof XBOX_PART_OFFSETS / sizeof XBOX_PART_OFFSETS[0]; ++i) {
        uint64_t poff = XBOX_PART_OFFSETS[i];
        uint64_t hdr_off = poff + 32ULL * 2048ULL;
        if (hdr_off + 2048ULL > img_size)
            continue;
        if (seek64_dd(f, hdr_off) != 0 || fread(sec, 1, 2048, f) != 2048)
            continue;
        if (memcmp(sec, XDVDFS_MAGIC, 20) != 0 || memcmp(sec + 2028, XDVDFS_MAGIC, 20) != 0)
            continue;
        uint32_t root_sec = rd32le(sec + 20);
        uint32_t root_sz = rd32le(sec + 24);
        uint32_t xbe_sec = 0, xbe_sz = 0;
        if (!xdvdfs_find_xbe(f, poff, root_sec, root_sz, &xbe_sec, &xbe_sz) || xbe_sz < 0x200u)
            continue;
        uint8_t xbe_hdr[4096];
        size_t want_hdr = xbe_sz < sizeof xbe_hdr ? xbe_sz : sizeof xbe_hdr;
        if (seek64_dd(f, poff + (uint64_t)xbe_sec * 2048ULL) != 0 ||
            fread(xbe_hdr, 1, want_hdr, f) != want_hdr)
            continue;
        memset(out, 0, sizeof *out);
        out->partition_offset = poff;
        out->sector_size = 2048u;
        return classify_xbe_header(xbe_hdr, want_hdr, xbe_sz, out);
    }
    return false;
}

static bool find_child_ci(const char *dir_path, const char *want_name,
                          char *out_path, size_t out_cap)
{
#ifdef _WIN32
    snprintf(out_path, out_cap, "%s\\%s", dir_path, want_name);
    FILE *f = fopen_dd(out_path);
    if (f) { fclose(f); return true; }
    return false;
#else
    DIR *d = opendir(dir_path);
    if (!d) return false;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (ascii_casecmp(de->d_name, want_name) == 0) {
            snprintf(out_path, out_cap, "%s/%s", dir_path, de->d_name);
            closedir(d);
            return true;
        }
    }
    closedir(d);
    return false;
#endif
}

static bool probe_directory(const char *dir_path, CithDiscInfo *out)
{
    char candidate[1400];
    if (find_child_ci(dir_path, "default.xbe", candidate, sizeof candidate)) {
        FILE *f = fopen_dd(candidate);
        if (!f) return false;
        uint64_t sz = fsize64_dd(f);
        uint8_t hdr[4096];
        size_t want = sz < sizeof hdr ? (size_t)sz : sizeof hdr;
        bool ok = sz >= 0x200u && seek64_dd(f, 0) == 0 &&
                  fread(hdr, 1, want, f) == want &&
                  classify_xbe_header(hdr, want, (uint32_t)sz, out);
        fclose(f);
        return ok;
    }
    if (find_child_ci(dir_path, "SYSTEM.CNF", candidate, sizeof candidate)) {
        FILE *f = fopen_dd(candidate);
        if (!f) return false;
        uint64_t sz = fsize64_dd(f);
        if (sz == 0 || sz > 16384u) { fclose(f); return false; }
        char cnf[16385] = {0};
        if (seek64_dd(f, 0) != 0 || fread(cnf, 1, (size_t)sz, f) != (size_t)sz) {
            fclose(f);
            return false;
        }
        fclose(f);
        CithDiscInfo tmp;
        memset(&tmp, 0, sizeof tmp);
        if (!classify_ps2_cnf_and_elf(cnf, NULL, 0, 0, &tmp))
            return false;
        char elf_path[1400];
        uint8_t elf_hdr[64] = {0};
        uint32_t elf_sz = 0;
        bool got_elf = false;
        if (find_child_ci(dir_path, tmp.boot_exe, elf_path, sizeof elf_path)) {
            FILE *ef = fopen_dd(elf_path);
            if (ef) {
                uint64_t esz = fsize64_dd(ef);
                if (esz >= sizeof elf_hdr && seek64_dd(ef, 0) == 0 &&
                    fread(elf_hdr, 1, sizeof elf_hdr, ef) == sizeof elf_hdr) {
                    got_elf = true;
                    elf_sz = (uint32_t)esz;
                }
                fclose(ef);
            }
        }
        memset(out, 0, sizeof *out);
        return classify_ps2_cnf_and_elf(cnf, got_elf ? elf_hdr : NULL,
                                        got_elf ? sizeof elf_hdr : 0, elf_sz, out);
    }
    return false;
}

bool cith_detect_disc(const char *path, CithDiscInfo *out)
{
    if (!out) return false;
    memset(out, 0, sizeof *out);
    snprintf(out->target_id, sizeof out->target_id, "unknown");
    if (!path || !*path) return false;

    if (is_dir_dd(path))
        return probe_directory(path, out);

    FILE *f = fopen_dd(path);
    if (!f) return false;
    uint64_t sz = fsize64_dd(f);
    bool ok = false;

    /* Also handle dropping a standalone default.xbe or MIPS ELF directly */
    if (sz >= 64u && sz <= 64ULL * 1024ULL * 1024ULL) {
        uint8_t hdr[4096];
        size_t rd = sz < sizeof hdr ? (size_t)sz : sizeof hdr;
        if (seek64_dd(f, 0) == 0 && fread(hdr, 1, rd, f) == rd) {
            if (rd >= 0x180 && memcmp(hdr, "XBEH", 4) == 0) {
                ok = classify_xbe_header(hdr, rd, (uint32_t)sz, out);
                fclose(f);
                return ok;
            }
        }
    }

    if (!ok) ok = probe_xdvdfs_xbox(f, sz, out);
    if (!ok) ok = probe_iso9660_ps2(f, sz, out);
    fclose(f);
    return ok;
}
