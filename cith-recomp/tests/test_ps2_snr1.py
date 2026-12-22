#!/usr/bin/env python3
"""Unit tests for PS2 ISO9660 detection/extraction and binary-neutral SNR1 symbol resolution."""

import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path

CITH_RECOMP = Path(__file__).resolve().parents[1]
if str(CITH_RECOMP) not in sys.path:
    sys.path.insert(0, str(CITH_RECOMP))

from targets import ps2_iso, ps2_snr1, ps2_vu1_aot


def _iso_rec(name: bytes, lba: int, sz: int, flags: int = 0) -> bytes:
    rlen = (33 + len(name) + 1) & ~1
    r = bytearray(rlen)
    r[0] = rlen
    struct.pack_into("<I", r, 2, lba)
    struct.pack_into("<I", r, 10, sz)
    r[25] = flags
    r[32] = len(name)
    r[33 : 33 + len(name)] = name
    return bytes(r)


def _make_ps2_iso_with_subdir(serial: str, vmode: str) -> bytes:
    img = bytearray(26 * 2048)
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

    elf_stub = b"\x7fELF" + b"\x01\x01\x01" + b"\x00" * 57
    img[20 * 2048 : 20 * 2048 + len(elf_stub)] = elf_stub

    rel_payload = b"SNR1" + b"\x00" * 60
    img[22 * 2048 : 22 * 2048 + len(rel_payload)] = rel_payload

    menus_dir = bytearray()
    menus_dir += _iso_rec(b"\x00", 21, 2048, flags=2)
    menus_dir += _iso_rec(b"\x01", 18, 2048, flags=2)
    menus_dir += _iso_rec(b"FRONTEND.REL;1", 22, len(rel_payload), flags=0)
    img[21 * 2048 : 21 * 2048 + len(menus_dir)] = menus_dir

    root = bytearray()
    root += _iso_rec(b"\x00", 18, 2048, flags=2)
    root += _iso_rec(b"\x01", 18, 2048, flags=2)
    root += _iso_rec(b"SYSTEM.CNF;1", 19, len(cnf), flags=0)
    root += _iso_rec(f"{serial};1".encode("ascii"), 20, len(elf_stub), flags=0)
    root += _iso_rec(b"MENUS", 21, 2048, flags=2)
    img[18 * 2048 : 18 * 2048 + len(root)] = root
    return bytes(img)


class Ps2PipelineTests(unittest.TestCase):
    def test_detect_and_unpack_ps2_pal_and_ntsc_iso(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pal_iso = root / "pal.iso"
            ntsc_iso = root / "ntsc.iso"
            pal_iso.write_bytes(_make_ps2_iso_with_subdir("SLES_520.34", "PAL"))
            ntsc_iso.write_bytes(_make_ps2_iso_with_subdir("SLUS_206.39", "NTSC"))

            pal_info = ps2_iso.detect_ps2_iso(pal_iso)
            self.assertIsNotNone(pal_info)
            self.assertEqual(pal_info.target_id, "ps2-pal")
            self.assertEqual(pal_info.serial, "SLES_520.34")
            self.assertEqual(pal_info.vmode, "PAL")

            ntsc_info = ps2_iso.detect_ps2_iso(ntsc_iso)
            self.assertIsNotNone(ntsc_info)
            self.assertEqual(ntsc_info.target_id, "ps2-ntsc")
            self.assertEqual(ntsc_info.serial, "SLUS_206.39")
            self.assertEqual(ntsc_info.vmode, "NTSC")

            out_dir = root / "extracted"
            _, count = ps2_iso.unpack_ps2_iso(pal_iso, out_dir)
            self.assertEqual(count, 3)
            self.assertTrue((out_dir / "SYSTEM.CNF").is_file())
            self.assertTrue((out_dir / "SLES_520.34").is_file())
            self.assertTrue((out_dir / "MENUS" / "FRONTEND.REL").is_file())
            self.assertEqual((out_dir / "MENUS" / "FRONTEND.REL").read_bytes()[:4], b"SNR1")

            dir_info = ps2_iso.detect_ps2_dir(out_dir)
            self.assertIsNotNone(dir_info)
            self.assertEqual(dir_info.target_id, "ps2-pal")

    def test_emit_ps2_cith_headers_and_eofread_binary_neutral(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Synthetic ELF text buffer with Newlib eofread (jr $ra; daddu $v0,$zero,$zero) at sscanf - 8
            elf_path = root / "SLUS_206.39"
            text_bytes = bytearray(0x200)
            struct.pack_into("<II", text_bytes, 0x100 - 8, 0x03E00008, 0x0000102D)
            elf_path.write_bytes(bytes(text_bytes))

            info = ps2_snr1.Ps2ElfInfo(
                path=elf_path,
                entry=0x00100008,
                sections={
                    ".text": ps2_snr1.ElfSection(".text", 0x00100000, 0, len(text_bytes), 1, 6),
                },
                exports=[
                    ps2_snr1.Snr1Symbol("IO_LoadFilePermIfTrue", 0x0010D100, 0),
                    ps2_snr1.Snr1Symbol("IOMTM_InitFastload", 0x0010D700, 0),
                    ps2_snr1.Snr1Symbol("MAIN_uCurLevel", 0x0023AE00, 0),
                    ps2_snr1.Snr1Symbol("sscanf", 0x00100100, 0),
                ],
                imports=[],
                text_functions=[],
            )

            self.assertEqual(ps2_snr1.detect_eofread_va(info), 0x001000F8)
            addrs_h, target_h = ps2_snr1.emit_ps2_cith_headers(info, root)
            addrs_text = addrs_h.read_text(encoding="utf-8")
            target_text = target_h.read_text(encoding="utf-8")

            self.assertIn('kTargetId = "ps2-ntsc"', addrs_text)
            self.assertIn('kSerial   = "SLUS_206.39"', addrs_text)
            self.assertIn("kVa_eofread  = 0x001000F8u;", addrs_text)
            self.assertIn("kVa_IO_LoadFilePermIfTrue = 0x0010D100u;", addrs_text)
            self.assertIn("#define CITH_ACTIVE_TARGET_ID   CITH_TARGET_PS2_NTSC", target_text)
            self.assertIn(".current_level        = 0x0023AE00u,", target_text)

    def test_vu1_aot_lifter_synthetic_microprogram(self):
        # Minimal VIF1 MPG packet (addr=0, num=2 instruction pairs = 16 bytes):
        # Pair 0: upper=NOP (0x000002FF), lower=NOP (0x8000033C)
        # Pair 1: upper=NOP with E-bit (0x400002FF), lower=NOP (0x8000033C)
        mpg_cmd = (0x4A << 24) | (2 << 16) | 0
        raw = struct.pack("<IIIIII", 0, 0, 0, mpg_cmd, 0x8000033C, 0x000002FF) + struct.pack("<II", 0x8000033C, 0x400002FF)
        img, img_len = ps2_vu1_aot._extract_vu1_image(raw)
        self.assertEqual(img_len, 16)
        cpp, code_hash, code_size = ps2_vu1_aot._generate_program_cpp("unit_test", img)
        self.assertEqual(code_size, 16)
        self.assertNotEqual(code_hash, 0)
        self.assertIn("static void vu1_aot_unit_test(", cpp)
        self.assertIn("goto vu_exit;", cpp)

    def test_vu1_aot_pipeline_latencies_and_vu0_lifter(self):
        # Verify VU1 AOT emits cycle-accurate Q/MAC/CLIP deferred pipeline queues:
        # Pair 0: CLIPw.xyz vf1, vf2w (0x01C2087F) | DIV Q, vf1x, vf2w (0x80C20BBD) -> sp=0x38: 0x80C20B38?
        # DIV encoding: op_hi=0x40 (bit 31), ftf=3 (bits 23..24), fsf=0 (bits 21..22), ft=2, fs=1, sp=0x38 (hi_sp=0xE<<6=0x380, lo=0x3C)
        div_lo = (0x40 << 25) | (3 << 23) | (0 << 21) | (2 << 16) | (1 << 11) | (0x0E << 6) | 0x3C
        clip_hi = (0xF << 21) | (2 << 16) | (1 << 11) | (0x07 << 6) | 0x3F
        # Pair 1: SUB.xyzw vf3, vf1, vf2 (op=0x2C) | WAITQ (sp=0x3B -> (0x0E<<6)|0x3F)
        sub_hi = (0xF << 21) | (2 << 16) | (1 << 11) | (3 << 6) | 0x2C
        waitq_lo = (0x40 << 25) | (0x0E << 6) | 0x3F
        # Pair 2 [E]: MULq.xyzw vf4, vf3, Q (op=0x1C, E-bit) | FMAND vi2, vi1 (op_hi=0x1A)
        mulq_e_hi = 0x40000000 | (0xF << 21) | (3 << 11) | (4 << 6) | 0x1C
        fmand_lo = (0x1A << 25) | (2 << 16) | (1 << 11)
        # Pair 3 (delay slot): NOP | FCGET vi3 (op_hi=0x1C)
        fcget_lo = (0x1C << 25) | (3 << 16)
        code = struct.pack(
            "<IIIIIIII",
            div_lo, clip_hi,
            waitq_lo, sub_hi,
            fmand_lo, mulq_e_hi,
            fcget_lo, 0x000002FF,
        )
        cpp, _, _ = ps2_vu1_aot._generate_program_cpp("hazards", code)
        self.assertIn("q_pend = vuAotDiv(", cpp)
        self.assertIn("q_rdy = cycles + 7u;", cpp)
        self.assertIn("vuPushFlag(clip_q, cycles + 4u, working_clip);", cpp)
        self.assertIn("vuAotStoreVfQueueMac(", cpp)
        self.assertIn("vuCommitFlag(mac, mac_q, cycles);", cpp)
        self.assertIn("vuCommitFlag(clip, clip_q, cycles);", cpp)

        # Verify VU0 in-place R5900Context AOT lifter:
        vu0_code = struct.pack("<IIII", 0x8000033C, 0x41E258BE, 0x8000033C, 0x01E2610B)
        vu0_res = ps2_vu1_aot._generate_vu0_program_cpp("common_test", vu0_code)
        self.assertIsNotNone(vu0_res)
        vu0_cpp, _, vu0_sz = vu0_res
        self.assertEqual(vu0_sz, 16)
        self.assertIn("static bool vu0_aot_common_test(R5900Context *ctx, uint32_t startPC)", vu0_cpp)
        self.assertIn("__m128 *vf = ctx->vu0_vf;", vu0_cpp)

    def test_retail_ps2_iso_if_present(self):
        iso_env = os.environ.get("CITH_PS2_ISO", "")
        iso = Path(iso_env) if iso_env else None
        if iso is None or not iso.is_file():
            self.skipTest("Set CITH_PS2_ISO to run the retail disc test")
        info = ps2_iso.detect_ps2_iso(iso)
        self.assertIsNotNone(info)
        self.assertEqual(info.target_id, "ps2-pal")
        self.assertEqual(info.serial, "SLES_520.34")


if __name__ == "__main__":
    unittest.main()
