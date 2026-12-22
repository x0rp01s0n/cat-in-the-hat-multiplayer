#include "disc_detect.h"
#include "xdvdfs_c.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        return 1; \
    } \
} while (0)

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* Minimal synthetic Xbox XISO containing default.xbe */
static bool make_xbox_xiso(const char *path, uint32_t title_id, uint32_t region, uint32_t entry)
{
    enum { SECTORS = 36 };
    uint8_t *img = (uint8_t *)calloc(SECTORS, 2048);
    if (!img) return false;

    uint8_t *vol = img + 32 * 2048;
    memcpy(vol, "MICROSOFT*XBOX*MEDIA", 20);
    memcpy(vol + 2028, "MICROSOFT*XBOX*MEDIA", 20);
    wr32(vol + 20, 33); /* root sector */
    wr32(vol + 24, 28); /* root size */

    uint8_t *root = img + 33 * 2048;
    wr16(root + 0, 0);
    wr16(root + 2, 0);
    wr32(root + 4, 34);   /* xbe sector */
    wr32(root + 8, 2048); /* xbe size */
    root[12] = 0;
    root[13] = 11;
    memcpy(root + 14, "default.xbe", 11);

    uint8_t *xbe = img + 34 * 2048;
    memcpy(xbe, "XBEH", 4);
    wr32(xbe + 0x104, 0x00010000u);
    wr32(xbe + 0x118, 0x00010180u);
    wr32(xbe + 0x128, entry ^ 0xA8FC57ABu);
    wr32(xbe + 0x180 + 0x08, title_id);
    wr32(xbe + 0x180 + 0xA0, region);

    FILE *f = fopen(path, "wb");
    if (!f) { free(img); return false; }
    bool ok = fwrite(img, 2048, SECTORS, f) == SECTORS;
    fclose(f);
    free(img);
    return ok;
}

static size_t add_iso9660_rec(uint8_t *dst, const char *name, uint32_t lba, uint32_t size, uint8_t flags)
{
    uint8_t nlen = (uint8_t)strlen(name);
    uint8_t rec_len = (uint8_t)((33u + nlen + 1u) & ~1u);
    memset(dst, 0, rec_len);
    dst[0] = rec_len;
    wr32(dst + 2, lba);
    wr32(dst + 10, size);
    dst[25] = flags;
    dst[32] = nlen;
    memcpy(dst + 33, name, nlen);
    return rec_len;
}

/* Minimal synthetic PlayStation 2 ISO9660 image with SYSTEM.CNF + MIPS R5900 ELF32 */
static bool make_ps2_iso(const char *path, const char *serial, const char *vmode, uint32_t elf_entry)
{
    enum { SECTORS = 24 };
    uint8_t *img = (uint8_t *)calloc(SECTORS, 2048);
    if (!img) return false;

    /* Sector 16: ISO9660 Primary Volume Descriptor */
    uint8_t *pvd = img + 16 * 2048;
    pvd[0] = 0x01;
    memcpy(pvd + 1, "CD001", 5);
    pvd[6] = 0x01;
    /* Root directory record at PVD + 156 -> sector 18, size 2048 */
    pvd[156 + 0] = 34;
    wr32(pvd + 156 + 2, 18);
    wr32(pvd + 156 + 10, 2048);
    pvd[156 + 25] = 0x02;
    pvd[156 + 32] = 1;

    /* Sector 17: Volume Descriptor Set Terminator */
    img[17 * 2048 + 0] = 0xFF;
    memcpy(img + 17 * 2048 + 1, "CD001", 5);

    /* Sector 19: SYSTEM.CNF */
    char cnf[256];
    int cnf_len = snprintf(cnf, sizeof cnf,
                           "BOOT2 = cdrom0:\\%s;1\r\nVER = 1.00\r\nVMODE = %s\r\n",
                           serial, vmode);
    memcpy(img + 19 * 2048, cnf, (size_t)cnf_len);

    /* Sector 20: MIPS R5900 ELF32 header */
    uint8_t *elf = img + 20 * 2048;
    elf[0] = 0x7Fu; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
    elf[4] = 1u; /* ELFCLASS32 */
    elf[5] = 1u; /* ELFDATA2LSB */
    elf[6] = 1u; /* EV_CURRENT */
    wr16(elf + 16, 2u); /* ET_EXEC */
    wr16(elf + 18, 8u); /* EM_MIPS (R5900 Emotion Engine) */
    wr32(elf + 20, 1u);
    wr32(elf + 24, elf_entry);

    /* Sector 18: Root directory records */
    uint8_t *root = img + 18 * 2048;
    size_t pos = 0;
    char boot_iso_name[64];
    snprintf(boot_iso_name, sizeof boot_iso_name, "%s;1", serial);
    pos += add_iso9660_rec(root + pos, "SYSTEM.CNF;1", 19, (uint32_t)cnf_len, 0);
    pos += add_iso9660_rec(root + pos, boot_iso_name, 20, 2048, 0);
    (void)pos;

    FILE *f = fopen(path, "wb");
    if (!f) { free(img); return false; }
    bool ok = fwrite(img, 2048, SECTORS, f) == SECTORS;
    fclose(f);
    free(img);
    return ok;
}

int main(int argc, char **argv)
{
    const char *prefix = argc > 1 ? argv[1] : "/tmp/cith-disc-detect-test";
    char p_xpal[512], p_xntsc[512], p_ps2pal[512], p_ps2ntsc[512], p_out[512], err[256];
    snprintf(p_xpal, sizeof p_xpal, "%s-xbox-pal.xiso", prefix);
    snprintf(p_xntsc, sizeof p_xntsc, "%s-xbox-ntsc.xiso", prefix);
    snprintf(p_ps2pal, sizeof p_ps2pal, "%s-ps2-pal.iso", prefix);
    snprintf(p_ps2ntsc, sizeof p_ps2ntsc, "%s-ps2-ntsc.iso", prefix);
    snprintf(p_out, sizeof p_out, "%s-unpack", prefix);

    CHECK(make_xbox_xiso(p_xpal, 0x56550028u, 0x00000004u, 0x0015BEA7u));
    CHECK(make_xbox_xiso(p_xntsc, 0x56550028u, 0x00000001u, 0x001586F7u));
    CHECK(make_ps2_iso(p_ps2pal, "SLES_522.05", "PAL", 0x00100008u));
    CHECK(make_ps2_iso(p_ps2ntsc, "SLUS_206.39", "NTSC", 0x00100008u));

    CithDiscInfo info;
    CHECK(cith_detect_disc(p_xpal, &info));
    CHECK(info.kind == CITH_DISC_XBOX_PAL && info.arch == CITH_ARCH_X86_32);
    CHECK(info.entry_va == 0x0015BEA7u && strcmp(info.target_id, "xbox-pal") == 0);

    CHECK(cith_detect_disc(p_xntsc, &info));
    CHECK(info.kind == CITH_DISC_XBOX_NTSC && info.arch == CITH_ARCH_X86_32);
    CHECK(info.entry_va == 0x001586F7u && strcmp(info.target_id, "xbox-ntsc") == 0);

    CHECK(cith_detect_disc(p_ps2pal, &info));
    CHECK(info.kind == CITH_DISC_PS2_PAL && info.arch == CITH_ARCH_MIPS_R5900);
    CHECK(info.entry_va == 0x00100008u && strcmp(info.serial, "SLES_522.05") == 0);
    CHECK(strcmp(info.target_id, "ps2-pal") == 0);

    CHECK(cith_detect_disc(p_ps2ntsc, &info));
    CHECK(info.kind == CITH_DISC_PS2_NTSC && info.arch == CITH_ARCH_MIPS_R5900);
    CHECK(info.entry_va == 0x00100008u && strcmp(info.serial, "SLUS_206.39") == 0);
    CHECK(strcmp(info.target_id, "ps2-ntsc") == 0);

    /* Minimal NTSC synthetic ISO passes target detection and only reports missing disc files;
     * PS2 ISO reports target-specific guidance until the MIPS R5900 backend is active. */
    CHECK(!cith_xdvdfs_unpack_and_validate(p_xntsc, p_out, NULL, NULL, NULL, err, sizeof err));
    CHECK(strstr(err, "missing") != NULL);

    CHECK(!cith_xdvdfs_unpack_and_validate(p_ps2pal, p_out, NULL, NULL, NULL, err, sizeof err));
    CHECK(strstr(err, "PlayStation 2 PAL") != NULL && strstr(err, "SLES_522.05") != NULL);

    remove(p_xpal);
    remove(p_xntsc);
    remove(p_ps2pal);
    remove(p_ps2ntsc);
    printf("cith-recomp-disc-detect test passed\n");
    return 0;
}
