#!/usr/bin/env python3
"""Unit tests for multi-target disc detection (Xbox PAL/NTSC + PS2 ISO9660/MIPS ELF32) and symbol headers."""

import struct
import sys
import tempfile
import unittest
from pathlib import Path

CITH_RECOMP = Path(__file__).resolve().parents[1]
if str(CITH_RECOMP) not in sys.path:
    sys.path.insert(0, str(CITH_RECOMP))

from targets import registry, symbol_resolver


def _make_xbe_bytes(title_id: int, region: int, entry: int) -> bytes:
    buf = bytearray(2048)
    buf[0:4] = b"XBEH"
    struct.pack_into("<I", buf, 0x104, 0x00010000)
    struct.pack_into("<I", buf, 0x118, 0x00010180)
    struct.pack_into("<II", buf, 0x11C, 1, 0x00010300)
    struct.pack_into("<I", buf, 0x128, entry ^ 0xA8FC57AB)
    struct.pack_into("<I", buf, 0x180 + 0x08, title_id)
    struct.pack_into("<I", buf, 0x180 + 0xA0, region)
    struct.pack_into("<6I", buf, 0x300, 0x7, 0x00011000, 0x1000, 0x400, 0x400, 0x00010340)
    buf[0x340:0x346] = b".text\x00"
    return bytes(buf)


def _make_ps2_iso_bytes(serial: str, vmode: str, elf_entry: int) -> bytes:
    img = bytearray(24 * 2048)
    pvd = memoryview(img)[16 * 2048 : 17 * 2048]
    pvd[0] = 1
    pvd[1:6] = b"CD001"
    pvd[6] = 1
    pvd[156] = 34
    struct.pack_into("<I", pvd, 156 + 2, 18)
    struct.pack_into("<I", pvd, 156 + 10, 2048)
    pvd[156 + 25] = 2
    pvd[156 + 32] = 1

    cnf = f"BOOT2 = cdrom0:\\{serial};1\r\nVER = 1.00\r\nVMODE = {vmode}\r\n".encode("ascii")
    img[19 * 2048 : 19 * 2048 + len(cnf)] = cnf

    elf = bytearray(128)
    elf[0:4] = b"\x7fELF"
    elf[4] = 1  # ELFCLASS32
    elf[5] = 1  # ELFDATA2LSB
    elf[6] = 1
    struct.pack_into("<HHIIIIIHHHHHH", elf, 16,
                     2, 8, 1, elf_entry, 52, 0, 0x20924001, 52, 32, 1, 40, 0, 0)
    struct.pack_into("<8I", elf, 52, 1, 0, 0x00100000, 0x00100000, 128, 0x200000, 5, 16)
    img[20 * 2048 : 20 * 2048 + len(elf)] = elf

    def _rec(name: str, lba: int, sz: int, flags: int = 0) -> bytes:
        nb = name.encode("ascii")
        rlen = (33 + len(nb) + 1) & ~1
        r = bytearray(rlen)
        r[0] = rlen
        struct.pack_into("<I", r, 2, lba)
        struct.pack_into("<I", r, 10, sz)
        r[25] = flags
        r[32] = len(nb)
        r[33 : 33 + len(nb)] = nb
        return bytes(r)

    root = bytearray()
    root += _rec("SYSTEM.CNF;1", 19, len(cnf))
    root += _rec(f"{serial};1", 20, len(elf))
    root += _rec("CLOCK.WAD;1", 21, 64)
    root += _rec("LIBSD.IRX;1", 22, 64)
    img[18 * 2048 : 18 * 2048 + len(root)] = root
    return bytes(img)


class MultiTargetTests(unittest.TestCase):
    def test_xbox_pal_and_ntsc_detection(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)
            pal_xbe = p / "pal_default.xbe"
            ntsc_xbe = p / "ntsc_default.xbe"
            pal_xbe.write_bytes(_make_xbe_bytes(0x56550028, 0x4, 0x0015BEA7))
            ntsc_xbe.write_bytes(_make_xbe_bytes(0x56550028, 0x1, 0x001586F7))

            pal_info = registry.detect_target(pal_xbe)
            self.assertEqual(pal_info.target_id, "xbox-pal")
            self.assertEqual(pal_info.arch, "x86-32")
            self.assertEqual(pal_info.backend_status, "production")

            ntsc_info = registry.detect_target(ntsc_xbe)
            self.assertEqual(ntsc_info.target_id, "xbox-ntsc")
            self.assertEqual(ntsc_info.arch, "x86-32")
            self.assertEqual(ntsc_info.entry_va, 0x001586F7)

    def test_ps2_pal_and_ntsc_iso9660_and_mips_r5900_elf(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)
            ps2_pal = p / "cith_ps2_pal.iso"
            ps2_ntsc = p / "cith_ps2_ntsc.iso"
            ps2_pal.write_bytes(_make_ps2_iso_bytes("SLES_522.05", "PAL", 0x00100008))
            ps2_ntsc.write_bytes(_make_ps2_iso_bytes("SLUS_206.39", "NTSC", 0x00100008))

            info_pal = registry.detect_target(ps2_pal)
            self.assertEqual(info_pal.target_id, "ps2-pal")
            self.assertEqual(info_pal.arch, "mips-r5900")
            self.assertEqual(info_pal.serial, "SLES_522.05")
            self.assertEqual(info_pal.entry_va, 0x00100008)
            self.assertEqual(len(info_pal.wad_files), 1)
            self.assertEqual(len(info_pal.irx_modules), 1)
            self.assertTrue(any("R5900" in n for n in info_pal.notes))

            info_ntsc = registry.detect_target(ps2_ntsc)
            self.assertEqual(info_ntsc.target_id, "ps2-ntsc")
            self.assertEqual(info_ntsc.serial, "SLUS_206.39")

            extracted = p / "extracted_ps2"
            registry.Iso9660Volume.open(ps2_pal).extract_all(extracted)
            info_dir = registry.detect_target(extracted)
            self.assertEqual(info_dir.target_id, "ps2-pal")

    def test_c_symbol_header_generation(self):
        with tempfile.TemporaryDirectory() as tmp:
            pal_xbe = Path(tmp) / "default.xbe"
            pal_xbe.write_bytes(_make_xbe_bytes(0x56550028, 0x4, 0x0015BEA7))
            doc = symbol_resolver.resolve_xbox_symbols(pal_xbe, None)
            hdr = symbol_resolver.render_c_header(doc)
            self.assertIn("#define CITH_ACTIVE_TARGET_ID   CITH_TARGET_XBOX_PAL", hdr)
            self.assertIn(".current_level = 0x00262F90u,", hdr)
            self.assertIn("#define CITH_SYM(field) (g_cith_target_symbols.field)", hdr)


if __name__ == "__main__":
    unittest.main()
