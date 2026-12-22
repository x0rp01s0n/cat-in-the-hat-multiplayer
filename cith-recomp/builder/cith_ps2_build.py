"""PS2 branch of the local copyright-free builder (called from cith_local_build.py).

Turns the player's own extracted PS2 disc into the native game:

  1. Read the boot ELF's SN Systems SNR1 symbol table -> function map, recompiler
     config and the binary-neutral address headers (targets/ps2_snr1.py).
  2. Lift the VU0/VU1 microprograms to C++ (targets/ps2_vu1_aot.py).
  3. Lift the ELF and its .REL overlays (FRONTEND, HUB, TEST, LEVEL) with the
     bundled ps2_recomp.
  4. Compile the lifted code + the CITH host bridge with the bundled Zig and link
     against the prebuilt runtime kit (bundle/ps2/kit).

Everything taken from the disc is generated in a temporary directory on the
player's machine; the bundle itself ships no game code.
"""

from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor, as_completed
import json
import os
from pathlib import Path
import platform as _platform
import shutil
import subprocess
import sys
from typing import Callable, Dict, List, Optional

# Fixed EE load addresses of the SNR1 .REL overlays (matches cith_ps2_overrides.cpp).
OVERLAYS = (
    ("frontend", "MENUS/FRONTEND.REL", 0x01E00000),
    ("hub",      "MENUS/HUB.REL",      0x01E40000),
    ("test",     "NOTDISK/TEST.REL",   0x01E80000),
    ("level",    "NOTDISK/LEVEL.REL",  0x01E90000),
)
GUEST_UNITY_BATCH = 24
OVERLAY_UNITY_BATCH = 32


def _find_ci(root: Path, rel_posix: str) -> Optional[Path]:
    cur = root
    for part in rel_posix.split("/"):
        if not cur.is_dir():
            return None
        match = next((p for p in cur.iterdir() if p.name.casefold() == part.casefold()), None)
        if match is None:
            return None
        cur = match
    return cur if cur.is_file() else None


def host_x86_features() -> List[str]:
    """Extra x86 codegen flags the player's CPU supports (code is built on that machine)."""
    flags: List[str] = []
    try:
        if sys.platform.startswith("linux"):
            text = Path("/proc/cpuinfo").read_text(encoding="ascii", errors="ignore")
            line = next((ln for ln in text.splitlines() if ln.startswith("flags")), "")
            have = set(line.split())
            if {"avx2", "fma"} <= have:
                flags += ["-mavx2", "-mfma"]
        elif os.name == "nt":
            import ctypes  # PF_AVX2_INSTRUCTIONS_AVAILABLE = 40
            if ctypes.windll.kernel32.IsProcessorFeaturePresent(40):
                flags += ["-mavx2", "-mfma"]
        elif sys.platform == "darwin":
            out = subprocess.run(["/usr/sbin/sysctl", "-n", "machdep.cpu.leaf7_features"],
                                 capture_output=True, text=True).stdout
            if "AVX2" in out:
                flags += ["-mavx2", "-mfma"]
    except Exception:
        pass
    return flags


def write_unity_files(src_files: List[Path], out_dir: Path, stem: str, batch: int) -> List[Path]:
    out_dir.mkdir(parents=True, exist_ok=True)
    units = []
    for i in range(0, len(src_files), batch):
        unit = out_dir / f"{stem}_{i // batch:04d}.cpp"
        unit.write_text("".join(f'#include "{p.as_posix()}"\n' for p in src_files[i:i + batch]), encoding="utf-8")
        units.append(unit)
    return units


def build_ps2(
    *,
    bundle: Path,
    manifest: Dict,
    elf_src: Path,
    install_dir: Path,
    work: Path,
    version: str,
    jobs: int,
    zig_exe: Path,
    zig_env: Dict[str, str],
    emit_progress: Callable[[int, str], None],
    run_cmd: Callable,
) -> Path:
    platform = manifest["platform"]
    is_win = platform == "windows-x64"
    is_mac = platform.startswith("macos")
    is_arm = platform.endswith("arm64")

    ps2_root = bundle / "ps2"
    kit = ps2_root / "kit"
    kit_manifest = json.loads((kit / "kit_manifest.json").read_text(encoding="utf-8"))
    src_root = ps2_root / "src"
    host_dir = src_root / "cith-recomp" / "ps2"
    exe = ".exe" if is_win else ""
    recomp_bin = kit / "bin" / f"ps2_recomp{exe}"
    call_list_h = kit / "include" / "runtime" / "ps2_call_list.h"

    sys.path.insert(0, str(bundle / "scripts"))
    from targets import ps2_snr1, ps2_vu1_aot  # type: ignore
    from targets.ps2_iso import detect_ps2_dir  # type: ignore

    game_dir = elf_src.parent
    info = detect_ps2_dir(game_dir)
    if info is None:
        raise RuntimeError("The game folder has no SYSTEM.CNF; please select your own game disc image again.")

    gen = work / "gen"
    recomp = work / "recomp"
    emit_progress(22, "Reading game symbol table...")
    try:
        meta = ps2_snr1.generate_recomp_inputs(elf_src, gen, recomp, call_list_h)
    except Exception as exc:
        raise RuntimeError(f"This disc's game executable could not be matched ({exc}).") from exc

    emit_progress(25, "Translating vector unit programs...")
    ps2_vu1_aot.emit_vu1_aot_cpp(elf_src, gen / "cith_ps2_vu1_aot.cpp")

    emit_progress(27, f"Lifting game code ({meta['functions']} functions)...")
    run_cmd([str(recomp_bin), str(gen / "recomp.toml")], cwd=work)

    overlay_dirs = []
    for idx, (ov_id, rel_posix, base_va) in enumerate(OVERLAYS):
        rel = _find_ci(game_dir, rel_posix)
        if rel is None:
            continue
        emit_progress(31 + idx, f"Lifting game module {idx + 1}/{len(OVERLAYS)}...")
        ov_recomp = work / f"recomp_{ov_id}"
        ov = ps2_snr1.generate_rel_recomp_inputs(elf_src, rel, base_va, gen / ov_id, ov_recomp, call_list_h, ov_id)
        run_cmd([str(recomp_bin), str(ov["toml"])], cwd=work)
        ps2_snr1.rewrite_overlay_registration(ov_recomp, ov_id)
        overlay_dirs.append((ov_id, ov_recomp))
    overlay_ids = {o for o, _ in overlay_dirs}
    if not {"frontend", "hub"} <= overlay_ids:
        raise RuntimeError("The game disc is missing its menu modules; please re-select your own disc image.")

    # ---- compile ----
    target = kit_manifest["zig_target"]
    kinc = [kit / d for d in kit_manifest["include_dirs"]]
    simd = ["-DUSE_SSE2NEON"] if is_arm else ["-msse4.1"]
    fast = [] if is_arm else host_x86_features()
    base = [str(zig_exe), "c++", "-target", target, "-std=gnu++20", "-fno-sanitize=all", "-w",
            "-DNDEBUG", "-DNOMINMAX", "-DWIN32_LEAN_AND_MEAN", *simd]
    if is_win:
        base.append("-D_CRT_SECURE_NO_WARNINGS")

    units = []  # (source, flags, group)
    guest_inc = [f"-I{recomp}", *[f"-I{d}" for d in kinc[:3]]]
    guest_srcs = sorted(recomp.glob("*.cpp"))
    for u in write_unity_files(guest_srcs, work / "unity", "guest", GUEST_UNITY_BATCH):
        units.append((u, ["-O2", *guest_inc], "guest"))
    for ov_id, ov_dir in overlay_dirs:
        ov_inc = [f"-I{ov_dir}", *[f"-I{d}" for d in kinc[:3]]]
        for u in write_unity_files(sorted(ov_dir.glob("*.cpp")), work / "unity", f"ov_{ov_id}", OVERLAY_UNITY_BATCH):
            units.append((u, ["-O2", *ov_inc], f"ov_{ov_id}"))

    defs = [
        "-DCITH_PAL_NATIVE_NET=1", "-DCITH_TARGET_PS2=1", "-DCITH_PS2_HAS_VU1_AOT=1",
        "-DCITH_PS2_HAS_OVERLAYS=1", f"-DCITH_VERSION_STRING=\"{version}\"",
        f"-DCITH_PS2_DEFAULT_ELF=\"{(install_dir / 'game' / elf_src.name).as_posix()}\"",
    ]
    if "test" in overlay_ids and "level" in overlay_ids:
        defs.append("-DCITH_PS2_HAS_LEVEL_OVERLAYS=1")
    host_inc = [
        f"-I{ps2_root / 'gen'}", f"-I{gen}", f"-I{src_root / 'cith-recomp'}", f"-I{src_root / 'coop'}",
        f"-I{recomp}", *[f"-I{d}" for d in kinc],
    ]
    sources = json.loads((ps2_root / "ps2_sources.json").read_text(encoding="utf-8"))
    for rel in sources["host"]:
        p = (host_dir / rel).resolve()
        opt = ["-O3", *fast] if p.name in sources.get("fast", []) else ["-O2"]
        if p.suffix == ".c":
            units.append((p, ["-x", "c", "-std=gnu11", *opt, *defs, *host_inc], "host"))
        else:
            units.append((p, [*opt, *defs, *host_inc], "host"))
    units.append((gen / "cith_ps2_vu1_aot.cpp", ["-O3", *fast, *defs, *host_inc], "host"))

    obj_dir = work / "obj"
    obj_dir.mkdir(exist_ok=True)
    total = len(units)

    def compile_one(i: int, src: Path, flags: List[str]) -> Path:
        out = obj_dir / f"{i:05d}_{src.stem}.o"
        cmd = list(base)
        if "-std=gnu11" in flags:  # C sources: drop the C++ standard flag
            cmd = [c for c in cmd if c != "-std=gnu++20"]
            cmd[1] = "cc"
        run_cmd([*cmd, *flags, "-c", str(src), "-o", str(out)], env=zig_env)
        return out

    emit_progress(38, f"Compiling native game code (0/{total})...")
    objs: Dict[str, List[Path]] = {}
    done = 0
    with ThreadPoolExecutor(max_workers=jobs) as pool:
        futs = {pool.submit(compile_one, i, s, f): g for i, (s, f, g) in enumerate(units)}
        for fut in as_completed(futs):
            objs.setdefault(futs[fut], []).append(fut.result())
            done += 1
            emit_progress(38 + int(50 * done / total), f"Compiling native game code ({done}/{total})...")

    # Overlays are archives so only what the game references is pulled in (same as the CMake build).
    archives = []
    for group in sorted(g for g in objs if g.startswith("ov_")):
        a = work / f"lib{group}.a"
        run_cmd([str(zig_exe), "ar", "rcs", str(a), *map(str, sorted(objs[group]))], env=zig_env)
        archives.append(str(a))

    emit_progress(90, "Linking native executable...")
    if is_win:
        staged = work / "The Cat in the Hat.exe"
    elif is_mac:
        staged = work / "cat-ps2"
    else:
        staged = work / "The-Cat-in-the-Hat"
    link = [str(zig_exe), "c++", "-target", target, "-fno-sanitize=all", "-O2",
            *map(str, sorted(objs["guest"] + objs["host"])), *archives]
    kit_libs = [str(kit / rel) for rel in kit_manifest["static_libs"]]
    if is_mac:
        link += kit_libs
    else:
        link += ["-Wl,--start-group", *kit_libs, "-Wl,--end-group"]
    link += kit_manifest["link_flags"]
    if is_win:
        link += ["-Wl,--subsystem,windows", "-Wl,-S"]
    elif not is_mac:
        link += ["-Wl,-S"]
    link += ["-o", str(staged)]
    run_cmd(link, env=zig_env)
    return staged
