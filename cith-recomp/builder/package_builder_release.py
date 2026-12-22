#!/usr/bin/env python3
"""Assemble a 100% copyright-free, zero-dependency Self-Contained Installer bundle.

Contains ZERO game code (recomp_*.c) and ZERO Xbox assets/icons.
Runs an automatic copyright audit on the assembled tree before archiving.
"""

import argparse
import json
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tarfile
import zipfile

REPO = Path(__file__).resolve().parent.parent.parent
CITH_DIR = REPO / "cith-recomp"
COOP_DIR = REPO / "coop"

TITLE_HOOKS = (
    "portal_hook.c", "menu_input.c", "menu_prompts.c", "display_menu.c",
    "storage_art.c", "title_press_any.c", "widescreen.c", "xact_perf.c",
)
COOP_HOOKS = (
    "pal-team-stock.c", "pal-bonus-stock.c", "pal-bonus-chase.c", "pal-session.c",
    "pal-enemy-stock.c", "pal-enemy-capture-stock.c", "pal-enemy-projectile.c",
    "pal-platform-trace.c", "pal-pickup-trace.c", "pal-switch.c", "pal-box.c",
    "pal-latejoin.c", "pal-key.c", "pal-finish.c", "pal-object-qa.c",
    "pal-boss.c", "pal-boss-supply.c", "pal-coop-hle.c",
)

STATIC_LIB_ORDER = [
    ("cith_runtime", "libcith_runtime.a"),
    ("xboxrecomp/src/audio", "libxbox_dsound.a"),
    ("xboxrecomp/src/usb", "libxbox_usb.a"),
    ("xboxrecomp/src/apu", "libxbox_apu.a"),
    ("xboxrecomp/src/apu", "libxbox_samplerate.a"),
    ("xboxrecomp/src/nv2a", "libxbox_nv2a.a"),
    ("xboxrecomp/src/hle", "libxbox_hle.a"),
    ("xboxrecomp/src/kernel", "libxbox_kernel.a"),
    ("xboxrecomp/src/net", "libxbox_net.a"),
    ("xboxrecomp/src/video", "libxbox_video.a"),
    ("xboxrecomp/src/d3d", "libxbox_d3d8.a"),
    ("xboxrecomp/src/host", "libxbox_host.a"),
    ("xboxrecomp/src/input", "libxbox_input.a"),
    ("xboxrecomp/src/config", "libxbox_config.a"),
    ("xboxrecomp/src/platform", "libplatform.a"),
    ("xboxrecomp/third_party/SDL", "libSDL3.a"),
]

PLATFORM_LINK_FLAGS = {
    "linux-x64": [
        "-Wl,--export-dynamic", "-rdynamic", "-Wl,-S", "-pthread", "-ldl", "-lm",
    ],
    "windows-x64": [
        "-Wl,--subsystem,windows", "-Wl,-S",
        "-ld3d11", "-ldxgi", "-ldxguid", "-lxinput1_4", "-lwinmm", "-ldbghelp",
        "-lole32", "-lshell32", "-luuid", "-ld3dcompiler_47", "-lws2_32",
        "-lwinhttp", "-lbcrypt", "-lpsapi",
        "-lmfplat", "-lmfreadwrite", "-lmfuuid", "-lmf",
        "-lgdi32", "-limm32", "-loleaut32", "-lversion", "-ladvapi32",
        "-lsetupapi", "-ldinput8", "-luser32", "-lcomdlg32", "-lwinspool",
        "-lxaudio2_8", "-lapi-ms-win-core-synch-l1-2-0",
    ],
    "macos-arm64": [
        "-Wl,-rpath,@executable_path/../Frameworks",
        "-ldl", "-lm", "-lpthread",
    ],
}

PLATFORM_ZIG_TARGET = {
    "linux-x64": "x86_64-linux-gnu.2.28",
    "windows-x64": "x86_64-windows-gnu",
    "macos-arm64": "aarch64-macos.13.0",
}

FORBIDDEN_EXTS = {".xbe", ".wad", ".xwb", ".xsb", ".xmv", ".iso", ".xiso",
                  ".rel", ".irx", ".pss", ".vag", ".bin", ".img", ".elf"}
FORBIDDEN_NAMES = {"cathut.png", "cathat.ico", "default.xbe", "system.cnf",
                   "cith_ps2_addrs.h", "cith_target_addrs_ps2.h", "cith_ps2_vu1_aot.cpp",
                   "ps2_recompiled_functions.h", "ps2_recompiled_stubs.h"}

README_TEXT = """\
The Cat in the Hat - Self-Contained PC Port + Co-op Setup ({version})
======================================================================

This installer contains ZERO copyrighted game code or game assets.
When you run Setup and drop in your own retail disc image of the game,
it extracts your disc, lifts and compiles your game locally using the
bundled portable toolchain, extracts your disc's icon, creates desktop
shortcuts, and launches the native port with built-in 1-8 player Co-op.

No Visual Studio, Xcode, GCC, CMake, or Python installation is needed.

To update an existing installation:
  Simply run a newer Setup - it automatically detects your installed
  folder (including custom folders via install_dir.txt) and rebuilds
  directly from your already-extracted disc files.
"""

THIRD_PARTY_TEXT = """\
Third-Party Open-Source Licenses & Notices
==========================================

This self-building installer bundles the following open-source components:
- xboxrecomp toolkit (GPL-3.0-or-later)
- Zig 0.14.0 (MIT) including LLVM/Clang/LLD (Apache-2.0 with LLVM-exception),
  glibc/musl/mingw-w64 headers & stubs, libc++, libunwind, compiler-rt
- CPython 3.12 (Python Software Foundation License) via python-build-standalone
- Capstone 5.0.9 (BSD-3-Clause)
- SDL3 (zlib License)
- libsamplerate (BSD-2-Clause)
- XbSymbolDatabase (MIT)
- DirectX Shader Compiler / DXC (University of Illinois / NCSA Open Source License)
- MoltenVK & Vulkan-Loader on macOS (Apache-2.0)
- PS2Recomp runtime + recompiler (ran-j/PS2Recomp, GPL-3.0) with CITH patches,
  raylib 5.5 + GLFW (zlib), rabbitizer (MIT), ELFIO (MIT), toml11 (MIT), fmt (MIT),
  libdwarf (LGPL-2.1), FFmpeg libavcodec/libswscale/libavutil (LGPL-2.1+,
  minimal static build: MPEG-2 video decoder only; https://ffmpeg.org)
- coop-forwarder client library (optional online co-op rendezvous/relay
  transport, MIT / public-domain crypto)

No copyrighted game code, textures, audio, or icons from Dr. Seuss'
The Cat in the Hat are distributed in this archive.
"""


def copy_file(src: Path, dst: Path, executable: bool = False):
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)
    if executable and os.name != "nt":
        os.chmod(dst, 0o755)


def trim_python(py_root: Path):
    """Remove stdlib test suites, caches, IDLE/tkinter, and static libpython.a."""
    for sub in ("test", "tests", "idlelib", "tkinter", "turtledemo", "ensurepip", "venv", "lib2to3", "pydoc_data"):
        for p in list(py_root.rglob(sub)):
            if p.is_dir():
                shutil.rmtree(p, ignore_errors=True)
    for p in list(py_root.rglob("__pycache__")):
        if p.is_dir():
            shutil.rmtree(p, ignore_errors=True)
    for p in list(py_root.rglob("*.a")):
        if "libpython" in p.name:
            p.unlink(missing_ok=True)
    for extra in ("include", "share"):
        d = py_root / extra
        if d.is_dir():
            shutil.rmtree(d, ignore_errors=True)


def trim_zig(zig_root: Path, platform: str):
    """Remove unused libc architectures from Zig to keep downloads slim."""
    libc = zig_root / "lib" / "libc"
    if not libc.is_dir():
        return
    keep = {"include", "musl"}
    if platform == "linux-x64":
        keep.add("glibc")
    elif platform == "windows-x64":
        keep.add("mingw")
    elif platform == "macos-arm64":
        keep.add("darwin")
    for child in list(libc.iterdir()):
        if child.is_dir() and child.name not in keep:
            shutil.rmtree(child, ignore_errors=True)
    # Remove unused non-target arch include dirs (keep shared x86-* on x86_64!)
    inc = libc / "include"
    if inc.is_dir():
        for child in list(inc.iterdir()):
            if not child.is_dir():
                continue
            name = child.name
            if name.startswith(("generic-", "any-")):
                continue
            if platform == "linux-x64" and (name.startswith("x86_64-linux") or name.startswith("x86-linux")):
                continue
            if platform == "windows-x64" and (name.startswith("x86_64-windows") or name.startswith("x86-windows") or "mingw" in name):
                continue
            if platform == "macos-arm64" and name.startswith("aarch64-macos"):
                continue
            shutil.rmtree(child, ignore_errors=True)
    # Remove zig docs if present
    for extra in ("doc", "LICENSE"):
        p = zig_root / extra
        if p.is_dir():
            shutil.rmtree(p, ignore_errors=True)


def extract_toolchain_archive(archive: Path, dest: Path):
    dest.mkdir(parents=True, exist_ok=True)
    if archive.suffix == ".zip":
        with zipfile.ZipFile(archive, "r") as zf:
            zf.extractall(dest)
    else:
        with tarfile.open(archive, "r:*") as tf:
            tf.extractall(dest)


def ps2_host_sources() -> dict:
    """Read the cith-ps2 source list from cith-recomp/ps2/CMakeLists.txt (single source of truth)."""
    import re
    text = (CITH_DIR / "ps2" / "CMakeLists.txt").read_text(encoding="utf-8")
    m = re.search(r"set\(CITH_PS2_SOURCES\s+(.*?)\)", text, re.S)
    if not m:
        raise RuntimeError("CITH_PS2_SOURCES not found in cith-recomp/ps2/CMakeLists.txt")
    host = [ln.strip() for ln in m.group(1).splitlines() if ln.strip() and not ln.strip().startswith("#")]
    fast = re.findall(r"set_source_files_properties\((\S+\.cpp) PROPERTIES\s+COMPILE_OPTIONS \"-O3", text)
    return {"host": host, "fast": [Path(f).name for f in fast if "$" not in f]}


def stage_ps2(kit_dir: Path, bundle: Path, plat: str):
    kit_manifest = json.loads((kit_dir / "kit_manifest.json").read_text(encoding="utf-8"))
    if kit_manifest["platform"] != plat:
        raise RuntimeError(f"PS2 kit is for {kit_manifest['platform']}, packaging {plat}")
    if not kit_manifest.get("has_ffmpeg"):
        # MPEG.cpp needs libavcodec for the intro/cut-scene videos; without it the game stalls in the first one.
        raise RuntimeError("PS2 kit was built without FFmpeg: build it with build_ffmpeg_static.py and "
                           "pass --ffmpeg-prefix to build_ps2_kit.py")
    ps2 = bundle / "ps2"
    shutil.copytree(kit_dir, ps2 / "kit")
    srcs = ps2_host_sources()
    (ps2 / "ps2_sources.json").write_text(json.dumps(srcs, indent=2) + "\n", encoding="utf-8")
    host_dir = CITH_DIR / "ps2"
    for rel in srcs["host"]:
        src = (host_dir / rel).resolve()
        copy_file(src, ps2 / "src" / src.relative_to(REPO))
    for folder in (CITH_DIR / "ps2", CITH_DIR / "shared", CITH_DIR, COOP_DIR, COOP_DIR / "coopnet"):
        for h in folder.glob("*.h"):
            copy_file(h, ps2 / "src" / h.relative_to(REPO))
    # Procedural coat shader (HLSL -> GLSL 3.30) is generated from our own source here, once.
    gen = ps2 / "gen"
    gen.mkdir(parents=True, exist_ok=True)
    subprocess.run([sys.executable, str(COOP_DIR / "coop_manifest.py"),
                    "--glsl-material-inc", str(gen / "pal-player-material-glsl.inc")], check=True)
    for tf in ("ps2_snr1.py", "ps2_vu1_aot.py", "ps2_iso.py"):
        copy_file(CITH_DIR / "targets" / tf, bundle / "scripts" / "targets" / tf)
    copy_file(CITH_DIR / "builder" / "cith_ps2_build.py", bundle / "scripts" / "cith_ps2_build.py")


def copyright_audit(stage_root: Path):
    violations = []
    for p in stage_root.rglob("*"):
        if not p.is_file():
            continue
        lname = p.name.lower()
        if lname in FORBIDDEN_NAMES or p.suffix.lower() in FORBIDDEN_EXTS:
            violations.append(str(p.relative_to(stage_root)))
        elif lname.startswith("recomp_0") and lname.endswith(".c"):
            violations.append(str(p.relative_to(stage_root)))
        elif lname in ("recomp_funcs.h", "recomp_dispatch.h"):
            violations.append(str(p.relative_to(stage_root)))
        elif lname.startswith(("sles_", "slus_", "sces_", "scus_")):
            violations.append(str(p.relative_to(stage_root)))
    if violations:
        raise RuntimeError("COPYRIGHT AUDIT FAILED! Forbidden files found:\n  " + "\n  ".join(violations))
    print("Copyright audit PASSED: 0 game code files, 0 Xbox assets/icons.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--platform", choices=("linux-x64", "windows-x64", "macos-arm64"), required=True)
    parser.add_argument("--build-dir", type=Path, required=True, help="CMake CITH_BUILD_RUNTIME_ONLY build dir")
    parser.add_argument("--toolkit-dir", type=Path, required=True)
    parser.add_argument("--xbsdb", type=Path, required=True, help="Path to XbSymbolDatabaseCLI binary")
    parser.add_argument("--zig-archive", type=Path, required=True)
    parser.add_argument("--python-archive", type=Path, required=True)
    parser.add_argument("--capstone-wheel", type=Path, required=True)
    parser.add_argument("--out-dir", type=Path, required=True, help="Output directory for staged bundle + archive")
    parser.add_argument("--version", required=True)
    parser.add_argument("--dxc-lib", type=Path, help="Optional libdxcompiler.so / macOS runtime dir")
    parser.add_argument("--ps2-kit", type=Path,
                        help="Prebuilt PS2 runtime kit from build_ps2_kit.py (enables PS2 disc support)")
    args = parser.parse_args()

    plat = args.platform
    is_win = plat == "windows-x64"
    is_mac = plat == "macos-arm64"
    exe_ext = ".exe" if is_win else ""

    if is_mac:
        stage_name = "The Cat in the Hat Setup.app"
        stage_root = args.out_dir / f"stage-{plat}" / stage_name
        if stage_root.parent.exists():
            shutil.rmtree(stage_root.parent)
        contents = stage_root / "Contents"
        macos_dir = contents / "MacOS"
        res_dir = contents / "Resources"
        bundle = res_dir / "bundle"
        for d in (macos_dir, bundle):
            d.mkdir(parents=True, exist_ok=True)
    else:
        stage_name = "The-Cat-in-the-Hat-Setup" if plat == "linux-x64" else "The Cat in the Hat Setup"
        stage_root = args.out_dir / f"stage-{plat}" / stage_name
        if stage_root.parent.exists():
            shutil.rmtree(stage_root.parent)
        bundle = stage_root / "bundle"
        bundle.mkdir(parents=True, exist_ok=True)

    # 1. Copy standalone copyright-free GUI installer binary
    inst_src = args.build_dir / "bin" / f"cith-installer{exe_ext}"
    if not inst_src.is_file():
        raise FileNotFoundError(f"Missing installer binary: {inst_src}")
    if is_mac:
        copy_file(inst_src, stage_root / "Contents" / "MacOS" / "The Cat in the Hat Setup", executable=True)
        plist = {
            "CFBundleDevelopmentRegion": "en",
            "CFBundleExecutable": "The Cat in the Hat Setup",
            "CFBundleIdentifier": "org.cith.Recomp.Setup",
            "CFBundleInfoDictionaryVersion": "6.0",
            "CFBundleName": "The Cat in the Hat Setup",
            "CFBundleDisplayName": "The Cat in the Hat Setup",
            "CFBundlePackageType": "APPL",
            "CFBundleShortVersionString": args.version.lstrip("v"),
            "CFBundleVersion": args.version,
            "LSMinimumSystemVersion": "13.0",
            "NSHighResolutionCapable": True,
        }
        with (stage_root / "Contents" / "Info.plist").open("wb") as pf:
            plistlib.dump(plist, pf)
    else:
        inst_name = "The-Cat-in-the-Hat-Setup" if plat == "linux-x64" else f"The Cat in the Hat Setup{exe_ext}"
        copy_file(inst_src, stage_root / inst_name, executable=True)

    # 2. Copy prebuilt copyright-free static libraries
    libs_dir = bundle / "libs"
    libs_dir.mkdir(parents=True, exist_ok=True)
    manifest_libs = []
    for rel_dir, lib_name in STATIC_LIB_ORDER:
        if rel_dir == "cith_runtime":
            src = args.build_dir / lib_name
        else:
            src = args.build_dir / rel_dir / lib_name
        if not src.is_file():
            # macOS uses runtime/libSDL3.dylib (no Apple SDK needed at user link time);
            # Windows has no POSIX xbox_host lib.
            if (lib_name == "libSDL3.a" and is_mac) or (lib_name == "libxbox_host.a" and is_win):
                continue
            raise FileNotFoundError(f"Missing prebuilt library: {src}")
        if lib_name == "libSDL3.a" and is_mac and args.dxc_lib and (args.dxc_lib / "libSDL3.dylib").is_file():
            continue
        copy_file(src, libs_dir / lib_name)
        manifest_libs.append(f"libs/{lib_name}")

    runtime_libs_by_target = {"xbox-pal": "libs/libcith_runtime.a"}
    ntsc_rt_src = args.build_dir / "libcith_runtime_ntsc.a"
    if ntsc_rt_src.is_file():
        copy_file(ntsc_rt_src, libs_dir / "libcith_runtime_ntsc.a")
        runtime_libs_by_target["xbox-ntsc"] = "libs/libcith_runtime_ntsc.a"

    # 3. Copy XbSymbolDatabaseCLI
    copy_file(args.xbsdb, bundle / "bin" / f"XbSymbolDatabaseCLI{exe_ext}", executable=True)

    # 4. Copy & trim portable Zig
    zig_tmp = args.out_dir / f"tmp-zig-{plat}"
    if zig_tmp.exists():
        shutil.rmtree(zig_tmp)
    extract_toolchain_archive(args.zig_archive, zig_tmp)
    zig_inner = next(p for p in zig_tmp.iterdir() if p.is_dir() and p.name.startswith("zig-"))
    shutil.move(str(zig_inner), str(bundle / "zig"))
    shutil.rmtree(zig_tmp, ignore_errors=True)
    trim_zig(bundle / "zig", plat)

    # 5. Copy & trim portable Python + unpack Capstone wheel
    py_tmp = args.out_dir / f"tmp-py-{plat}"
    if py_tmp.exists():
        shutil.rmtree(py_tmp)
    extract_toolchain_archive(args.python_archive, py_tmp)
    shutil.move(str(py_tmp / "python"), str(bundle / "python"))
    shutil.rmtree(py_tmp, ignore_errors=True)
    trim_python(bundle / "python")
    site_dir = bundle / "site-packages"
    site_dir.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(args.capstone_wheel, "r") as zf:
        zf.extractall(site_dir)

    # 6. Copy copyright-free toolkit lifter + headers + templates
    tk_dst = bundle / "toolkit"
    skip_tools = {"builder", "linux", "macos", "vk_spike", "release", "__pycache__"}
    shutil.copytree(
        args.toolkit_dir / "tools", tk_dst / "tools",
        ignore=lambda d, names: [n for n in names if n in skip_tools or n.endswith(".pyc")],
    )
    for sub in ("config", "include", "templates/runtime"):
        if (args.toolkit_dir / sub).is_dir():
            shutil.copytree(args.toolkit_dir / sub, tk_dst / sub,
                            ignore=shutil.ignore_patterns("__pycache__", "*.pyc"))
    for f in ("templates/new-game/src/main.c", "templates/new-game/src/recomp_manual.c"):
        copy_file(args.toolkit_dir / f, tk_dst / f)
    # Copy src/hle (needed by tools.recomp --hle-impl AND headers) + headers from src/
    shutil.copytree(args.toolkit_dir / "src" / "hle", tk_dst / "src" / "hle",
                    ignore=shutil.ignore_patterns("__pycache__", "*.o", "*.a"))
    for hdir in ("src", "src/config", "src/platform", "src/d3d", "src/input",
                 "src/host", "src/kernel", "src/audio", "src/apu", "src/nv2a",
                 "src/net", "src/video", "src/usb"):
        pdir = args.toolkit_dir / hdir
        if pdir.is_dir():
            for hf in pdir.glob("*.h"):
                copy_file(hf, tk_dst / hdir / hf.name)

    # 7. Copy our copyright-free hook sources (for tools.recomp --hle-impl scanning) + headers + scripts
    for name in TITLE_HOOKS:
        copy_file(CITH_DIR / name, bundle / "hooks-src" / name)
    for name in COOP_HOOKS:
        copy_file(COOP_DIR / name, bundle / "hooks-src" / name)
    for hdr in ("language.h", "first_run_setup.h", "quiet_log.h", "cith_version.h", "disc_detect.h"):
        copy_file(CITH_DIR / hdr, bundle / "include" / hdr)
    copy_file(COOP_DIR / "pal-hooks.h", bundle / "include" / "pal-hooks.h")
    copy_file(COOP_DIR / "cith-target.h", bundle / "include" / "cith-target.h")
    copy_file(CITH_DIR / "input_bindings.json", bundle / "config" / "input_bindings.json")
    copy_file(CITH_DIR / "builder" / "cith_local_build.py", bundle / "scripts" / "cith_local_build.py")
    copy_file(CITH_DIR / "portal_symbols.py", bundle / "scripts" / "portal_symbols.py")
    copy_file(COOP_DIR / "coop_manifest.py", bundle / "scripts" / "coop_manifest.py")
    for tf in ("__init__.py", "registry.py", "symbol_resolver.py", "symbols_xbox_ntsc.json"):
        copy_file(CITH_DIR / "targets" / tf, bundle / "scripts" / "targets" / tf)
    for vh in ("cith_va_map.h", "va_map_xbox_pal.h", "va_map_xbox_ntsc.h"):
        copy_file(CITH_DIR / "targets" / vh, bundle / "include" / "targets" / vh)
    copy_file(CITH_DIR / "cith_va_map.h", bundle / "include" / "cith_va_map.h")

    # 7b. PS2 disc support: prebuilt runtime kit + CITH host bridge sources + generators
    if args.ps2_kit:
        stage_ps2(args.ps2_kit, bundle, plat)

    # 8. Optional runtime shared libs (Linux libdxcompiler.so, macOS Frameworks)
    if args.dxc_lib and args.dxc_lib.is_file():
        copy_file(args.dxc_lib, bundle / "runtime" / args.dxc_lib.name, executable=True)
    elif args.dxc_lib and args.dxc_lib.is_dir():
        shutil.copytree(args.dxc_lib, bundle / "runtime", dirs_exist_ok=True)

    # 9. Write runtime_manifest.json + README + notices
    link_flags = list(PLATFORM_LINK_FLAGS[plat])
    if is_mac and (bundle / "runtime" / "libSDL3.dylib").is_file():
        manifest_libs.append("runtime/libSDL3.dylib")
    manifest = {
        "platform": plat,
        "version": args.version,
        "zig_target": PLATFORM_ZIG_TARGET[plat],
        "static_libs": manifest_libs,
        "runtime_libs_by_target": runtime_libs_by_target,
        "link_flags": link_flags,
    }
    (bundle / "runtime_manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    docs_root = (stage_root / "Contents" / "Resources") if is_mac else stage_root
    (docs_root / "README.txt").write_text(README_TEXT.format(version=args.version), encoding="utf-8")
    (docs_root / "THIRD_PARTY_NOTICES.txt").write_text(THIRD_PARTY_TEXT, encoding="utf-8")
    if (args.toolkit_dir / "LICENSE").is_file():
        copy_file(args.toolkit_dir / "LICENSE", docs_root / "LICENSE")

    # 10. Strict copyright audit before packaging!
    copyright_audit(stage_root)

    # 11. Archive (and ad-hoc sign on macOS)
    args.out_dir.mkdir(parents=True, exist_ok=True)
    if plat == "linux-x64":
        arch = args.out_dir / f"The-Cat-in-the-Hat-Setup-Linux-x64.tar.gz"
        tmp_arch = arch.with_suffix(".gz.new")
        subprocess.run(["tar", "-czf", str(tmp_arch), "-C", str(stage_root.parent), stage_name], check=True)
        os.replace(tmp_arch, arch)
    elif is_mac:
        subprocess.run(["/usr/bin/codesign", "--force", "--deep", "--sign", "-", str(stage_root)], check=True)
        arch = args.out_dir / "The-Cat-in-the-Hat-Setup-macOS-arm64.zip"
        tmp_arch = arch.with_suffix(".zip.new")
        if tmp_arch.exists():
            tmp_arch.unlink()
        subprocess.run(["/usr/bin/ditto", "-c", "-k", "--sequesterRsrc", "--keepParent",
                        str(stage_root), str(tmp_arch)], check=True)
        os.replace(tmp_arch, arch)
    else:
        arch = args.out_dir / "The-Cat-in-the-Hat-Setup-Windows-x64.zip"
        tmp_arch = arch.with_suffix(".zip.new")
        if tmp_arch.exists():
            tmp_arch.unlink()
        subprocess.run(["zip", "-q", "-r", str(tmp_arch), stage_name], cwd=stage_root.parent, check=True)
        os.replace(tmp_arch, arch)

    sz_mb = arch.stat().st_size / (1024 * 1024)
    print(f"Packaged copyright-free setup archive: {arch} ({sz_mb:.1f} MB)", flush=True)


if __name__ == "__main__":
    main()
