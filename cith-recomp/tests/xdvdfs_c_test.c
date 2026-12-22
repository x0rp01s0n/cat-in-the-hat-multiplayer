#include "xdvdfs_c.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        return 1; \
    } \
} while (0)

static void wr_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static uint32_t add_entry(uint8_t *table, uint32_t *cursor, const char *name,
                          uint8_t attrs, uint32_t sector, uint32_t size,
                          uint16_t left, uint16_t right)
{
    uint32_t off = *cursor;
    uint8_t nlen = (uint8_t)strlen(name);
    wr_le16(table + off, left);
    wr_le16(table + off + 2, right);
    wr_le32(table + off + 4, sector);
    wr_le32(table + off + 8, size);
    table[off + 12] = attrs;
    table[off + 13] = nlen;
    memcpy(table + off + 14, name, nlen);
    uint32_t next = (off + 14 + nlen + 3u) & ~3u;
    *cursor = next;
    return off;
}

static void make_xbe(uint8_t *buf, size_t len, uint32_t title_id, uint32_t entry)
{
    memset(buf, 0, len);
    memcpy(buf, "XBEH", 4);
    wr_le32(buf + 0x104, 0x00010000u);
    wr_le32(buf + 0x118, 0x00010180u); /* cert at offset 0x180 */
    wr_le32(buf + 0x128, entry ^ 0xA8FC57ABu);
    wr_le32(buf + 0x180 + 8, title_id);
}

typedef struct {
    const char *dir1;
    const char *dir2;
    const char *name;
} FileSpec;

/* Build a minimal valid XDVDFS image (all 15 required PAL files!) at base_offset. */
static bool write_synthetic_iso(const char *path, uint64_t base_offset,
                                uint32_t title_id, uint32_t entry)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    if (base_offset > 0) {
#ifdef _WIN32
        _fseeki64(f, (__int64)(base_offset - 1), SEEK_SET);
#else
        fseeko(f, (off_t)(base_offset - 1), SEEK_SET);
#endif
        fputc(0, f);
    }

    /* Layout inside partition (sectors of 2048 bytes):
     * sector 32: volume descriptor
     * sector 33: root dir (default.xbe, FMV/, data/, shaders/)
     * sector 34: FMV/ (vug.xmv, intro1_UK.xmv)
     * sector 35: shaders/ (level.xvu, level.xpu, water.xvu, matrixPaletteSkinning2.xvu)
     * sector 36: data/ (Menus/, Data1/, Data2/, sfx/, Speech/, Music/)
     * sector 37: data/Menus/ (Global.wad, Front_UK.wad, Hub.wad)
     * sector 38: data/Data1/ (Clock.wad)
     * sector 39: data/Data2/ (Bath.wad)
     * sector 40: data/sfx/ (Global.xwb)
     * sector 41: data/Speech/ (CatFESpeech.xwb)
     * sector 42: data/Music/ (GeneralMusic.xwb)
     * sector 43: default.xbe (2048 bytes)
     * sector 44: shared dummy payload (64 bytes)
     */
    enum { SECTORS = 45 };
    uint8_t *img = (uint8_t *)calloc(SECTORS, 2048);
    if (!img) { fclose(f); return false; }

    /* Volume descriptor at sector 32 */
    uint8_t *vol = img + 32 * 2048;
    memcpy(vol, "MICROSOFT*XBOX*MEDIA", 20);
    memcpy(vol + 0x7EC, "MICROSOFT*XBOX*MEDIA", 20);
    wr_le32(vol + 20, 33); /* root sector */

    /* Helper macro to chain entries cleanly via right pointer */
    uint8_t *t;
    uint32_t cur, o0, o1, o2, o3, o4, o5;

    /* sector 34: FMV/ */
    t = img + 34 * 2048; cur = 0;
    o0 = add_entry(t, &cur, "vug.xmv", 0, 44, 64, 0, 0);
    o1 = add_entry(t, &cur, "intro1_UK.xmv", 0, 44, 64, 0, 0);
    wr_le16(t + o0 + 2, (uint16_t)(o1 / 4));
    uint32_t fmv_sz = cur;

    /* sector 35: shaders/ */
    t = img + 35 * 2048; cur = 0;
    o0 = add_entry(t, &cur, "level.xvu", 0, 44, 64, 0, 0);
    o1 = add_entry(t, &cur, "level.xpu", 0, 44, 64, 0, 0);
    o2 = add_entry(t, &cur, "water.xvu", 0, 44, 64, 0, 0);
    o3 = add_entry(t, &cur, "matrixPaletteSkinning2.xvu", 0, 44, 64, 0, 0);
    wr_le16(t + o0 + 2, (uint16_t)(o1 / 4));
    wr_le16(t + o1 + 2, (uint16_t)(o2 / 4));
    wr_le16(t + o2 + 2, (uint16_t)(o3 / 4));
    uint32_t sh_sz = cur;

    /* sector 37: data/Menus/ */
    t = img + 37 * 2048; cur = 0;
    o0 = add_entry(t, &cur, "Global.wad", 0, 44, 64, 0, 0);
    o1 = add_entry(t, &cur, "Front_UK.wad", 0, 44, 64, 0, 0);
    o2 = add_entry(t, &cur, "Hub.wad", 0, 44, 64, 0, 0);
    wr_le16(t + o0 + 2, (uint16_t)(o1 / 4));
    wr_le16(t + o1 + 2, (uint16_t)(o2 / 4));
    uint32_t menus_sz = cur;

    /* sectors 38..42: single-file subdirs */
    t = img + 38 * 2048; cur = 0; add_entry(t, &cur, "Clock.wad", 0, 44, 64, 0, 0); uint32_t d1_sz = cur;
    t = img + 39 * 2048; cur = 0; add_entry(t, &cur, "Bath.wad", 0, 44, 64, 0, 0); uint32_t d2_sz = cur;
    t = img + 40 * 2048; cur = 0; add_entry(t, &cur, "Global.xwb", 0, 44, 64, 0, 0); uint32_t sfx_sz = cur;
    t = img + 41 * 2048; cur = 0; add_entry(t, &cur, "CatFESpeech.xwb", 0, 44, 64, 0, 0); uint32_t sp_sz = cur;
    t = img + 42 * 2048; cur = 0; add_entry(t, &cur, "GeneralMusic.xwb", 0, 44, 64, 0, 0); uint32_t mu_sz = cur;

    /* sector 36: data/ */
    t = img + 36 * 2048; cur = 0;
    o0 = add_entry(t, &cur, "Menus", 0x10, 37, menus_sz, 0, 0);
    o1 = add_entry(t, &cur, "Data1", 0x10, 38, d1_sz, 0, 0);
    o2 = add_entry(t, &cur, "Data2", 0x10, 39, d2_sz, 0, 0);
    o3 = add_entry(t, &cur, "sfx", 0x10, 40, sfx_sz, 0, 0);
    o4 = add_entry(t, &cur, "Speech", 0x10, 41, sp_sz, 0, 0);
    o5 = add_entry(t, &cur, "Music", 0x10, 42, mu_sz, 0, 0);
    wr_le16(t + o0 + 2, (uint16_t)(o1 / 4));
    wr_le16(t + o1 + 2, (uint16_t)(o2 / 4));
    wr_le16(t + o2 + 2, (uint16_t)(o3 / 4));
    wr_le16(t + o3 + 2, (uint16_t)(o4 / 4));
    wr_le16(t + o4 + 2, (uint16_t)(o5 / 4));
    uint32_t data_sz = cur;

    /* sector 33: root */
    t = img + 33 * 2048; cur = 0;
    o0 = add_entry(t, &cur, "default.xbe", 0, 43, 2048, 0, 0);
    o1 = add_entry(t, &cur, "FMV", 0x10, 34, fmv_sz, 0, 0);
    o2 = add_entry(t, &cur, "data", 0x10, 36, data_sz, 0, 0);
    o3 = add_entry(t, &cur, "shaders", 0x10, 35, sh_sz, 0, 0);
    wr_le16(t + o0 + 2, (uint16_t)(o1 / 4));
    wr_le16(t + o1 + 2, (uint16_t)(o2 / 4));
    wr_le16(t + o2 + 2, (uint16_t)(o3 / 4));
    wr_le32(vol + 24, cur); /* root size */

    /* sector 43: default.xbe */
    make_xbe(img + 43 * 2048, 2048, title_id, entry);
    /* sector 44: payload */
    memset(img + 44 * 2048, 0x5A, 64);

    bool ok = fwrite(img, 2048, SECTORS, f) == SECTORS;
    free(img);
    fclose(f);
    return ok;
}

static int g_progress_calls;
static uint64_t g_last_done, g_last_total;

static void progress_cb(uint64_t done, uint64_t total, const char *file, void *ctx)
{
    (void)file; (void)ctx;
    g_progress_calls++;
    g_last_done = done;
    g_last_total = total;
}

int main(int argc, char **argv)
{
    const char *work = argc > 1 ? argv[1] : "/tmp/cith-xdvdfs-test";
    char iso_ok[512], iso_bad[512], out_dir[512], out_bad[512], err[256];
    snprintf(iso_ok, sizeof iso_ok, "%s-pal.iso", work);
    snprintf(iso_bad, sizeof iso_bad, "%s-ntsc.iso", work);
    snprintf(out_dir, sizeof out_dir, "%s-out", work);
    snprintf(out_bad, sizeof out_bad, "%s-bad", work);

    /* 1. Valid PAL XISO unpacks and validates */
    CHECK(write_synthetic_iso(iso_ok, 0, 0x56550028u, 0x0015BEA7u));
    g_progress_calls = 0;
    CHECK(cith_xdvdfs_unpack_and_validate(iso_ok, out_dir, progress_cb, NULL, NULL, err, sizeof err));
    CHECK(g_progress_calls > 0 && g_last_done == g_last_total && g_last_total > 2048);
    CHECK(cith_validate_extracted_game_dir(out_dir, err, sizeof err));

    /* 2. Invalid NTSC/other Title ID is rejected BEFORE unpacking */
    CHECK(write_synthetic_iso(iso_bad, 0, 0x12345678u, 0x0015BEA7u));
    CHECK(!cith_xdvdfs_unpack_and_validate(iso_bad, out_bad, NULL, NULL, NULL, err, sizeof err));
    CHECK(strstr(err, "Unsupported disc") != NULL);

    remove(iso_ok);
    remove(iso_bad);
    printf("cith-recomp-xdvdfs test passed\n");
    return 0;
}
