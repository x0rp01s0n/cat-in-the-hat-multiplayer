#!/usr/bin/env python3
"""Pure-Python PS2 ISO9660 detector, extractor, and unified CITH PS2 static-recomp builder.

Supports both PS2 PAL (SLES_520.34) and PS2 NTSC (SLUS_*) retail disc images
(standard 2048-byte DVD ISO and 2352-byte Mode 2 Form 1 / Mode 1 BIN) without
external ISO tools or copyrighted game assets.
"""

from __future__ import annotations

from dataclasses import dataclass
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from typing import Dict, List, Optional, Tuple

from . import ps2_snr1, ps2_vu1_aot

PS2RECOMP_URL = "https://github.com/ran-j/PS2Recomp.git"
PS2RECOMP_COMMIT = "a25c97a4284aab547cbf6f50758238c8cf4ac827"

# Fixed EE base VAs for CITH's SNR1 .REL overlays (matches cith_ps2_overrides.cpp).
PS2_OVERLAY_SPECS: Tuple[Tuple[str, str, int], ...] = (
    ("frontend", "MENUS/FRONTEND.REL", 0x01E00000),
    ("hub",      "MENUS/HUB.REL",      0x01E40000),
    ("test",     "NOTDISK/TEST.REL",   0x01E80000),
    ("level",    "NOTDISK/LEVEL.REL",  0x01E90000),
)

_ISO_LAYOUTS: Tuple[Tuple[int, int], ...] = (
    (2048, 0),   # Standard DVD / CD ISO
    (2352, 24),  # Raw Mode 2 Form 1 BIN
    (2352, 16),  # Raw Mode 1 BIN
)


@dataclass(frozen=True)
class Ps2DiscInfo:
    target_id: str      # "ps2-pal" | "ps2-ntsc"
    serial: str         # e.g. "SLES_520.34"
    boot_exe: str       # e.g. "SLES_520.34"
    vmode: str          # "PAL" | "NTSC"
    sector_size: int = 2048
    data_offset: int = 0
    root_lba: int = 0
    root_size: int = 0


def _read_sector(f, lba: int, sec_sz: int, data_off: int) -> bytes:
    f.seek(lba * sec_sz + data_off)
    buf = f.read(2048)
    return buf if len(buf) == 2048 else b""


def _read_extent(f, lba: int, size: int, sec_sz: int, data_off: int) -> bytes:
    if sec_sz == 2048 and data_off == 0:
        f.seek(lba * 2048)
        return f.read(size)
    out = bytearray()
    rem = size
    cur = lba
    while rem > 0:
        sec = _read_sector(f, cur, sec_sz, data_off)
        if not sec:
            break
        take = min(rem, 2048)
        out.extend(sec[:take])
        rem -= take
        cur += 1
    return bytes(out)


def _iter_iso_dir_entries(dir_bytes: bytes) -> List[Tuple[str, int, int, bool]]:
    """Yield (clean_name, lba, size, is_dir) from raw ISO9660 directory extent."""
    entries: List[Tuple[str, int, int, bool]] = []
    pos = 0
    total = len(dir_bytes)
    while pos < total:
        rec_len = dir_bytes[pos]
        if rec_len == 0:
            next_sec = (pos + 2048) & ~2047
            if next_sec <= pos:
                break
            pos = next_sec
            continue
        if pos + rec_len > total or rec_len < 34:
            break
        lba = struct.unpack_from("<I", dir_bytes, pos + 2)[0]
        size = struct.unpack_from("<I", dir_bytes, pos + 10)[0]
        flags = dir_bytes[pos + 25]
        name_len = dir_bytes[pos + 32]
        if name_len > 0 and pos + 33 + name_len <= pos + rec_len:
            raw_name = dir_bytes[pos + 33 : pos + 33 + name_len]
            # Skip '.' (0x00) and '..' (0x01)
            if raw_name not in (b"\x00", b"\x01"):
                name = raw_name.decode("latin-1", errors="ignore")
                if ";" in name:
                    name = name.split(";", 1)[0]
                if name.endswith("."):
                    name = name[:-1]
                if name and "/" not in name and "\\" not in name and name not in (".", ".."):
                    entries.append((name, lba, size, bool(flags & 0x02)))
        pos += rec_len
    return entries


def parse_system_cnf(text: str) -> Optional[Tuple[str, str]]:
    """Parse PS2 SYSTEM.CNF -> (boot_exe, vmode) or None."""
    m = re.search(r"BOOT2\s*=\s*([^\r\n]+)", text, re.IGNORECASE)
    if not m:
        return None
    raw = m.group(1).strip().split(";", 1)[0].strip()
    boot_exe = re.split(r"[:/\\]", raw)[-1].strip()
    if not boot_exe:
        return None
    vm = re.search(r"VMODE\s*=\s*([A-Za-z]+)", text, re.IGNORECASE)
    vmode = vm.group(1).upper() if vm else ""
    upper = boot_exe.upper()
    if not vmode:
        if upper.startswith(("SLES", "SCES")):
            vmode = "PAL"
        elif upper.startswith(("SLUS", "SCUS", "SLPM", "SLPS")):
            vmode = "NTSC"
        else:
            vmode = "PAL"
    return boot_exe, vmode


def detect_ps2_iso(iso_path: Path) -> Optional[Ps2DiscInfo]:
    """Return Ps2DiscInfo if iso_path is a PS2 ISO9660 disc with SYSTEM.CNF, else None."""
    if not iso_path.is_file():
        return None
    img_size = iso_path.stat().st_size
    with iso_path.open("rb") as f:
        for sec_sz, data_off in _ISO_LAYOUTS:
            if img_size < 17 * sec_sz:
                continue
            pvd = _read_sector(f, 16, sec_sz, data_off)
            if len(pvd) < 2048 or pvd[0] != 0x01 or pvd[1:6] != b"CD001":
                continue
            root_lba = struct.unpack_from("<I", pvd, 156 + 2)[0]
            root_size = struct.unpack_from("<I", pvd, 156 + 10)[0]
            if not root_lba or not root_size or root_size > 4 * 1024 * 1024:
                continue
            root_bytes = _read_extent(f, root_lba, root_size, sec_sz, data_off)
            entries = _iter_iso_dir_entries(root_bytes)
            cnf = next((e for e in entries if e[0].upper() == "SYSTEM.CNF" and not e[3]), None)
            if cnf is None or cnf[2] == 0 or cnf[2] > 65536:
                continue
            cnf_text = _read_extent(f, cnf[1], cnf[2], sec_sz, data_off).decode("latin-1", errors="ignore")
            parsed = parse_system_cnf(cnf_text)
            if parsed is None:
                continue
            boot_exe, vmode = parsed
            target_id = "ps2-pal" if vmode == "PAL" else "ps2-ntsc"
            return Ps2DiscInfo(
                target_id=target_id,
                serial=boot_exe.upper(),
                boot_exe=boot_exe,
                vmode=vmode,
                sector_size=sec_sz,
                data_offset=data_off,
                root_lba=root_lba,
                root_size=root_size,
            )
    return None


def detect_ps2_dir(game_dir: Path) -> Optional[Ps2DiscInfo]:
    """Return Ps2DiscInfo if game_dir is an already-extracted PS2 CITH disc tree."""
    if not game_dir.is_dir():
        return None
    cnf_path = None
    for child in game_dir.iterdir():
        if child.is_file() and child.name.upper() == "SYSTEM.CNF":
            cnf_path = child
            break
    if cnf_path is None:
        return None
    parsed = parse_system_cnf(cnf_path.read_text(encoding="latin-1", errors="ignore"))
    if parsed is None:
        return None
    boot_exe, vmode = parsed
    target_id = "ps2-pal" if vmode == "PAL" else "ps2-ntsc"
    return Ps2DiscInfo(
        target_id=target_id,
        serial=boot_exe.upper(),
        boot_exe=boot_exe,
        vmode=vmode,
    )


def _find_case_insensitive(root: Path, rel_posix: str) -> Optional[Path]:
    cur = root
    for part in rel_posix.split("/"):
        if not cur.is_dir():
            return None
        match = next((p for p in cur.iterdir() if p.name.casefold() == part.casefold()), None)
        if match is None:
            return None
        cur = match
    return cur if cur.is_file() else None


def unpack_ps2_iso(iso_path: Path, out_dir: Path) -> Tuple[Ps2DiscInfo, int]:
    """Stream-extract a PS2 ISO9660 image into out_dir (read-only on ISO)."""
    info = detect_ps2_iso(iso_path)
    if info is None:
        raise ValueError(f"{iso_path} is not a valid PS2 ISO9660 image with SYSTEM.CNF")

    out_dir.mkdir(parents=True, exist_ok=True)
    count = 0
    chunk_bytes = 1024 * 1024

    with iso_path.open("rb") as f:
        stack: List[Tuple[int, int, Path]] = [(info.root_lba, info.root_size, out_dir)]
        visited_lbas = set()
        while stack:
            dir_lba, dir_sz, target_dir = stack.pop()
            if dir_lba in visited_lbas:
                continue
            visited_lbas.add(dir_lba)
            target_dir.mkdir(parents=True, exist_ok=True)
            dir_bytes = _read_extent(f, dir_lba, dir_sz, info.sector_size, info.data_offset)
            for name, lba, size, is_dir in _iter_iso_dir_entries(dir_bytes):
                dest = target_dir / name
                if is_dir:
                    stack.append((lba, size, dest))
                else:
                    dest.parent.mkdir(parents=True, exist_ok=True)
                    with dest.open("wb") as out_f:
                        if info.sector_size == 2048 and info.data_offset == 0:
                            f.seek(lba * 2048)
                            rem = size
                            while rem > 0:
                                blk = f.read(min(rem, chunk_bytes))
                                if not blk:
                                    break
                                out_f.write(blk)
                                rem -= len(blk)
                        else:
                            rem = size
                            cur = lba
                            while rem > 0:
                                sec = _read_sector(f, cur, info.sector_size, info.data_offset)
                                if not sec:
                                    break
                                take = min(rem, 2048)
                                out_f.write(sec[:take])
                                rem -= take
                                cur += 1
                    count += 1
    return info, count


def _run(cmd: List[str], *, cwd: Optional[Path] = None) -> None:
    subprocess.run([str(x) for x in cmd], cwd=str(cwd) if cwd else None, check=True)


def ensure_ps2recomp(
    cith_recomp_root: Path,
    src_dir: Path,
    build_dir: Path,
    jobs: int,
) -> Tuple[Path, Path]:
    """Ensure pinned ran-j/PS2Recomp is checked out, patched with CITH fixes, and built."""
    patch_file = cith_recomp_root / "patches" / "ps2" / "0001-cith-ps2-runtime.patch"
    if not src_dir.is_dir():
        print(f"Fetching PS2Recomp ({PS2RECOMP_COMMIT[:10]}) -> {src_dir}", flush=True)
        src_dir.parent.mkdir(parents=True, exist_ok=True)
        _run(["git", "clone", PS2RECOMP_URL, str(src_dir)])
        _run(["git", "-C", str(src_dir), "checkout", PS2RECOMP_COMMIT])
        if patch_file.is_file():
            _run(["git", "-C", str(src_dir), "apply", str(patch_file)])

    recomp_bin = build_dir / "ps2xRecomp" / ("ps2_recomp.exe" if os.name == "nt" else "ps2_recomp")
    rt_lib = build_dir / "ps2xRuntime" / "libps2_runtime.a"
    if not recomp_bin.is_file() or not rt_lib.is_file():
        print(f"Building PS2Recomp toolchain -> {build_dir}", flush=True)
        cmake_cmd = [
            "cmake", "-S", str(src_dir), "-B", str(build_dir),
            "-DCMAKE_BUILD_TYPE=Release",
            "-DPS2X_ENABLE_RUNTIME_LOGS=OFF",
            "-DPS2X_ENABLE_AGRESSIVE_LOGS=OFF",
            "-DPS2X_ENABLE_IOP_RPC_TRACE=OFF",
            "-DPS2X_ENABLE_DEBUG_UI=OFF",
        ]
        if shutil.which("ninja"):
            cmake_cmd.extend(["-G", "Ninja"])
        _run(cmake_cmd)
        _run(["cmake", "--build", str(build_dir), "--target", "ps2_recomp", "ps2_runtime", "ps2_iop", "-j", str(jobs)])
    return src_dir, build_dir


def build_ps2_project(
    source_iso: Optional[Path],
    output_dir: Path,
    cith_recomp_root: Path,
    *,
    ps2recomp_src: Optional[Path] = None,
    ps2recomp_build: Optional[Path] = None,
    jobs: int = 4,
) -> Path:
    """Import (if ISO given), lift ELF + all SNR1 .REL overlays, and build native cith-ps2."""
    output_dir.mkdir(parents=True, exist_ok=True)
    game_dir = output_dir / "game"
    if source_iso is not None:
        if game_dir.exists():
            raise ValueError(f"{game_dir} already exists; omit the ISO to reuse it or choose another --output")
        print(f"Importing PS2 ISO {source_iso} (read-only)", flush=True)
        with tempfile.TemporaryDirectory(prefix="import-ps2-", dir=output_dir) as tmp:
            staging = Path(tmp) / "game"
            info, count = unpack_ps2_iso(source_iso, staging)
            print(f"Unpacked {count} PS2 disc files ({info.target_id}: {info.serial})", flush=True)
            staging.rename(game_dir)
    else:
        info = detect_ps2_dir(game_dir)
        if info is None:
            raise ValueError(f"no PS2 SYSTEM.CNF found in {game_dir}")

    elf_path = _find_case_insensitive(game_dir, info.boot_exe)
    if elf_path is None:
        raise ValueError(f"PS2 boot executable missing in {game_dir}: {info.boot_exe}")

    src_dir = ps2recomp_src or (output_dir / "ps2recomp-src")
    bld_dir = ps2recomp_build or (output_dir / "ps2recomp-build")
    src_dir, bld_dir = ensure_ps2recomp(cith_recomp_root, src_dir, bld_dir, jobs=jobs)

    recomp_bin = bld_dir / "ps2xRecomp" / ("ps2_recomp.exe" if os.name == "nt" else "ps2_recomp")
    call_list_h = src_dir / "ps2xRuntime" / "include" / "ps2_call_list.h"

    gen_dir = output_dir / "gen"
    recomp_dir = output_dir / "recomp"
    print(f"Resolving binary-neutral SNR1 symbols from {elf_path.name}...", flush=True)
    meta = ps2_snr1.generate_recomp_inputs(elf_path, gen_dir, recomp_dir, call_list_h)
    print(f"Discovered {meta['functions']} functions, {meta['stubs']} Sony SDK stubs", flush=True)

    vu1_meta = ps2_vu1_aot.emit_vu1_aot_cpp(elf_path, gen_dir / "cith_ps2_vu1_aot.cpp")
    print(f"Lifted {len(vu1_meta['programs'])} embedded VU1 microprograms to native C++ AOT", flush=True)

    if not (recomp_dir / "register_functions.cpp").is_file():
        print(f"Lifting {elf_path.name} (MIPS R5900 -> C++)...", flush=True)
        _run([str(recomp_bin), str(gen_dir / "recomp.toml")])

    overlay_cmake_args: List[str] = []
    for ov_id, rel_posix, base_va in PS2_OVERLAY_SPECS:
        rel_path = _find_case_insensitive(game_dir, rel_posix)
        if rel_path is None:
            continue
        ov_gen = gen_dir / ov_id
        ov_recomp = output_dir / f"recomp_{ov_id}"
        ov_meta = ps2_snr1.generate_rel_recomp_inputs(
            elf_path, rel_path, base_va, ov_gen, ov_recomp, call_list_h, ov_id
        )
        if not (ov_recomp / "register_functions.cpp").is_file():
            print(f"Lifting overlay {rel_posix} @ 0x{base_va:08X} ({ov_meta['functions']} funcs)...", flush=True)
            _run([str(recomp_bin), str(ov_meta["toml"])])
            ps2_snr1.rewrite_overlay_registration(ov_recomp, ov_id)
        overlay_cmake_args.append(f"-DCITH_PS2_{ov_id.upper()}_RECOMP_DIR={ov_recomp}")

    ps2_build = output_dir / "build"
    cmake_cmd = [
        "cmake",
        "-S", str(cith_recomp_root / "ps2"),
        "-B", str(ps2_build),
        f"-DPS2RECOMP_SRC_DIR={src_dir}",
        f"-DPS2RECOMP_BUILD_DIR={bld_dir}",
        f"-DCITH_PS2_RECOMP_DIR={recomp_dir}",
        f"-DCITH_PS2_GEN_DIR={gen_dir}",
        f"-DCITH_PS2_DEFAULT_ELF={elf_path}",
        *overlay_cmake_args,
    ]
    if shutil.which("ninja"):
        cmake_cmd.extend(["-G", "Ninja"])
    _run(cmake_cmd)
    _run(["cmake", "--build", str(ps2_build), "-j", str(jobs)])

    exe = ps2_build / ("cith-ps2.exe" if os.name == "nt" else "cith-ps2")
    print(f"Built native PS2 executable: {exe}", flush=True)
    return exe
