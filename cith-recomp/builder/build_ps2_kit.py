#!/usr/bin/env python3
"""Build the copyright-free PS2 runtime kit that the Setup bundle ships.

The kit holds everything the local builder needs to turn the player's own
disc into a native executable, and nothing taken from that disc:

    bin/ps2_recomp[.exe]          MIPS R5900 -> C++ lifter (host tool)
    lib/libps2_runtime.a          EE/IOP/GS/VU runtime (pinned PS2Recomp + CITH patch)
    lib/libps2_iop.a
    lib/libraylib.a               window, input, audio, GL loader (GLFW + glad)
                                  (lib/libraylib.dylib on macOS, see below)
    lib/libav*.a, libswscale.a    optional minimal FFmpeg (MPEG-2 video only)
    include/...                   headers for the lifted code and the CITH host bridge
    kit_manifest.json             compile/link flags for cith_local_build.py

Every kit is built with the same portable Zig toolchain the Setup bundle
ships (so the kit's C++ runtime is the libc++ the game links), and all of it
is cross-built on Linux. The one exception is raylib on macOS: GLFW (Cocoa) and
miniaudio (CoreAudio) need the Apple SDK, so raylib is compiled on a Mac by
build_raylib_macos.py into lib/libraylib.dylib (Xcode Command Line Tools only).
The game link on the player's Mac then needs neither the SDK nor any framework.

macOS kit, two steps:
    1. build_ps2_kit.py --platform macos-arm64 ... (on Linux)
       builds everything else and writes <work>/raylib-macos/ (raylib source +
       the exact compile definitions of this configure), then stops.
    2. On a Mac: python3 build_raylib_macos.py --src <work>/raylib-macos
       --out libraylib.dylib, then rerun step 1 with --raylib-dylib libraylib.dylib.
"""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

REPO = Path(__file__).resolve().parent.parent.parent
CITH_DIR = REPO / "cith-recomp"
PATCH = CITH_DIR / "patches" / "ps2" / "0001-cith-ps2-runtime.patch"

PS2RECOMP_URL = "https://github.com/ran-j/PS2Recomp.git"
PS2RECOMP_COMMIT = "a25c97a4284aab547cbf6f50758238c8cf4ac827"

ZIG_TARGET = {
    "linux-x64": "x86_64-linux-gnu.2.28",
    "windows-x64": "x86_64-windows-gnu",
    "macos-arm64": "aarch64-macos.13.0",
    "macos-x64": "x86_64-macos.13.0",
}
CMAKE_SYSTEM = {
    "linux-x64": ("Linux", "x86_64"),
    "windows-x64": ("Windows", "AMD64"),
    "macos-arm64": ("Darwin", "arm64"),
    "macos-x64": ("Darwin", "x86_64"),
}

# FetchContent dependencies of PS2Recomp, reused offline when --deps-dir is given.
FETCH_DEPS = ("raylib", "elfio", "toml11", "fmt", "libdwarf", "rabbitizer", "sse2neon")

LINK_LIBS = {
    "linux-x64": ["-lpthread", "-ldl", "-lm", "-lrt"],
    "windows-x64": [
        "-lopengl32", "-lgdi32", "-lwinmm", "-luser32", "-lshell32", "-lole32",
        "-ladvapi32", "-lws2_32", "-lwinhttp", "-liphlpapi", "-lbcrypt", "-lsecur32", "-lcomdlg32",
    ],
    # raylib/GLFW live in lib/libraylib.dylib (build_raylib_macos.py); it is copied next to the
    # executable into Contents/Frameworks, so the game link needs no Apple frameworks.
    "macos-arm64": ["-Wl,-rpath,@executable_path/../Frameworks"],
    "macos-x64": ["-Wl,-rpath,@executable_path/../Frameworks"],
}

def run(cmd, **kw):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    subprocess.run([str(c) for c in cmd], check=True, **kw)


def write_zig_wrappers(work: Path, zig: Path, target: str) -> dict:
    """CMake needs one executable per tool; forward to `zig cc/c++/ar/ranlib`."""
    wdir = work / "zig-wrappers"
    wdir.mkdir(parents=True, exist_ok=True)
    filt = (
        "import os, sys\n"
        "zig, sub, target = sys.argv[1], sys.argv[2], sys.argv[3]\n"
        "out = [sub, '-target', target, '-fno-sanitize=all']\n"
        "args = sys.argv[4:]\n"
        "i = 0\n"
        "while i < len(args):\n"
        "    a = args[i]\n"
        "    if a == '-Xlinker' and i + 1 < len(args) and args[i + 1].startswith('--dependency-file='):\n"
        "        i += 2; continue\n"
        "    if a.startswith('-Wl,--dependency-file='):\n"
        "        i += 1; continue\n"
        "    if a.startswith('-Wl,'):\n"
        "        # Defaults zig's linker does not take as flags (FFmpeg adds them): ld64's -dynamic,\n"
        "        # and mingw's --pic-executable (zig's PE images are relocatable anyway).\n"
        "        parts = [x for x in a[4:].split(',') if x not in ('-dynamic', '--pic-executable')]\n"
        "        if not parts:\n"
        "            i += 1; continue\n"
        "        a = '-Wl,' + ','.join(parts)\n"
        "    out.append('-Wl,--subsystem,windows' if a == '-mwindows' else a)\n"
        "    i += 1\n"
        "os.execv(zig, [zig] + out)\n"
    )
    (wdir / "zigfilter.py").write_text(filt, encoding="utf-8")
    tools = {}
    for name, sub in (("cc", "cc"), ("cxx", "c++")):
        p = wdir / f"z{name}"
        p.write_text(
            f'#!/bin/sh\nexec "{sys.executable}" "{wdir / "zigfilter.py"}" "{zig}" "{sub}" "{target}" "$@"\n',
            encoding="utf-8",
        )
        p.chmod(0o755)
        tools[name] = p
    for name in ("ar", "ranlib"):
        p = wdir / f"z{name}"
        p.write_text(f'#!/bin/sh\nexec "{zig}" {name} "$@"\n', encoding="utf-8")
        p.chmod(0o755)
        tools[name] = p
    return tools


def prepare_source(work: Path, git_src: str) -> Path:
    src = work / "src"
    if src.is_dir():
        shutil.rmtree(src)
    clone = ["git", "clone", "-q"]
    if Path(git_src).is_dir():
        clone.append("--shared")
    run([*clone, git_src, src])
    run(["git", "-C", src, "checkout", "-q", PS2RECOMP_COMMIT])
    run(["git", "-C", src, "apply", PATCH])
    return src


def stage_x11_sysroot(work: Path, host_include: Path) -> Path:
    """Only the X11/GL/KHR headers GLFW compiles against, never the host libc headers."""
    root = work / "linux-sysroot"
    inc = root / "usr" / "include"
    inc.mkdir(parents=True, exist_ok=True)
    for d in ("X11", "GL", "KHR", "xkbcommon"):
        s = host_include / d
        if s.is_dir() and not (inc / d).is_dir():
            shutil.copytree(s, inc / d)
    return root


def configure_and_build(args, src: Path, build: Path, tools: dict | None) -> None:
    sysname, proc = CMAKE_SYSTEM[args.platform]
    cmd = [
        "cmake", "-S", src, "-B", build, "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DPS2X_BUILD_ANALYZER=OFF", "-DPS2X_BUILD_TEST=OFF", "-DPS2X_BUILD_STUDIO=OFF",
        "-DPS2X_ENABLE_DEBUG_UI=OFF", "-DPS2X_ENABLE_LTO=OFF", "-DPS2X_ENABLE_SCCACHE=OFF",
        "-DPS2X_ENABLE_RUNTIME_LOGS=OFF", "-DPS2X_ENABLE_AGRESSIVE_LOGS=OFF",
        "-DPS2X_ENABLE_IOP_RPC_TRACE=OFF", "-DPS2X_SHOW_WINDOWS_CONSOLE=OFF",
        "-DBUILD_SHARED_LIBS=OFF",
        # libdwarf would otherwise link whatever host libz/libzstd it finds (not in any target sysroot).
        "-DENABLE_DECOMPRESSION=OFF",
        # The raylib compile definitions are read back from here for the macOS dylib.
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
    ]
    if args.ffmpeg_prefix:
        cmd += ["-DPS2X_ENABLE_FFMPEG=ON", f"-DPS2X_FFMPEG_STATIC_PREFIX={args.ffmpeg_prefix}"]
    else:
        cmd += ["-DPS2X_ENABLE_FFMPEG=OFF"]
    if tools:
        cmd += [
            f"-DCMAKE_C_COMPILER={tools['cc']}", f"-DCMAKE_CXX_COMPILER={tools['cxx']}",
            f"-DCMAKE_AR={tools['ar']}", f"-DCMAKE_RANLIB={tools['ranlib']}",
            f"-DCMAKE_SYSTEM_NAME={sysname}", f"-DCMAKE_SYSTEM_PROCESSOR={proc}",
        ]
        if sysname == "Windows":
            # raylib/GLFW pick the Win32 backend; zig ships the mingw-w64 import libs.
            rc = tools.get("rc")
            if rc and Path(rc).is_file():
                cmd += [f"-DCMAKE_RC_COMPILER={rc}"]
    if args.platform == "linux-x64":
        sysroot = stage_x11_sysroot(args.work, Path("/usr/include"))
        cmd += [
            f"-DCMAKE_FIND_ROOT_PATH={sysroot}",
            "-DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY",
            "-DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY",
            "-DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=BOTH",
            "-DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER",
            "-DGLFW_BUILD_WAYLAND=OFF", "-DGLFW_BUILD_X11=ON",
        ]
    if args.platform.startswith("macos"):
        # Static libraries then no longer wait for raylib/GLFW, which cannot build here (Apple SDK).
        cmd.append("-DCMAKE_OPTIMIZE_DEPENDENCIES=ON")
    if args.deps_dir:
        cmd.append("-DFETCHCONTENT_FULLY_DISCONNECTED=ON")
        for dep in FETCH_DEPS:
            d = args.deps_dir / f"{dep}-src"
            if d.is_dir():
                cmd.append(f"-DFETCHCONTENT_SOURCE_DIR_{dep.upper()}={d}")
    run(cmd)
    targets = ["ps2_recomp", "ps2_runtime", "ps2_iop"]
    if not args.platform.startswith("macos"):
        targets.append("raylib")  # macOS: build_raylib_macos.py on a Mac
    run(["cmake", "--build", build, "-j", str(args.jobs), "--target", *targets])


def find_one(root: Path, name: str) -> Path:
    hits = sorted(root.rglob(name))
    if not hits:
        raise FileNotFoundError(f"{name} not found under {root}")
    return hits[0]


def copy_headers(src_dir: Path, dst_dir: Path, exts=(".h", ".hpp", ".inl")) -> None:
    for p in src_dir.rglob("*"):
        if p.is_file() and p.suffix in exts:
            d = dst_dir / p.relative_to(src_dir)
            d.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(p, d)


def find_raylib_src(args, build: Path) -> Path:
    # --deps-dir entries may be symlinks, which rglob does not descend into.
    roots = [(args.deps_dir / "raylib-src").resolve()] if args.deps_dir else []
    raylib_src = next(
        (p.parent for root in (*roots, build) for p in sorted(root.rglob("raylib.h"))
         if (p.parent / "external" / "glad.h").is_file() and (p.parent / "external" / "glfw").is_dir()),
        None,
    )
    if raylib_src is None:
        raise FileNotFoundError("raylib source tree (src/raylib.h + src/external/glad.h) not found")
    return raylib_src


def export_raylib_for_mac(args, build: Path, raylib_src: Path) -> Path:
    """Write raylib's source and this configure's compile definitions for build_raylib_macos.py."""
    entries = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
    rcore = next((e for e in entries if Path(e["file"]).name == "rcore.c" and "raylib" in e["file"]), None)
    if rcore is None:
        raise RuntimeError("raylib rcore.c missing from compile_commands.json")
    import shlex
    argv = rcore.get("arguments") or shlex.split(rcore["command"])
    # Same feature set as the Linux/Windows libraylib.a; drop host/cross-only flags and duplicate values.
    drop_defines = {"-DUSE_SSE2NEON", "-DSUPPORT_WINMM_HIGHRES_TIMER", "-DSUPPORT_SSH_KEYBOARD_RPI"}
    defines = []
    seen_mvb = None
    for a in argv:
        if not a.startswith("-D") or a in drop_defines:
            continue
        if a.startswith("-DMAX_MESH_VERTEX_BUFFERS="):
            seen_mvb = a
            continue
        if a not in defines:
            defines.append(a)
    if seen_mvb is not None:
        defines.append(seen_mvb)
    std = [a for a in argv if a.startswith("-std=")]
    out = args.work / "raylib-macos"
    shutil.rmtree(out, ignore_errors=True)
    shutil.copytree(raylib_src, out / "src")
    (out / "raylib_flags.json").write_text(
        json.dumps({"defines": defines, "cflags": std + ["-O2", "-fno-strict-aliasing"]}, indent=2) + "\n",
        encoding="utf-8")
    return out


def stage_kit(args, src: Path, build: Path) -> None:
    kit = args.out
    if kit.exists():
        shutil.rmtree(kit)
    is_win = args.platform == "windows-x64"
    is_mac = args.platform.startswith("macos")
    exe = ".exe" if is_win else ""

    (kit / "bin").mkdir(parents=True)
    shutil.copy2(find_one(build / "ps2xRecomp", f"ps2_recomp{exe}"), kit / "bin" / f"ps2_recomp{exe}")
    os.chmod(kit / "bin" / f"ps2_recomp{exe}", 0o755)

    lib = kit / "lib"
    lib.mkdir()
    for name in ("libps2_runtime.a", "libps2_iop.a"):
        shutil.copy2(find_one(build, name), lib / name)
    if is_mac:
        raylib_lib = "lib/libraylib.dylib"
        shutil.copy2(args.raylib_dylib, kit / raylib_lib)
    else:
        raylib_lib = "lib/libraylib.a"
        shutil.copy2(find_one(build, "libraylib.a"), kit / raylib_lib)
    ffmpeg_libs = []
    if args.ffmpeg_prefix:
        for name in ("libavcodec.a", "libswscale.a", "libavutil.a"):
            p = args.ffmpeg_prefix / "lib" / name
            if p.is_file():
                shutil.copy2(p, lib / name)
                ffmpeg_libs.append(f"lib/{name}")

    inc = kit / "include"
    copy_headers(src / "ps2xRuntime" / "include", inc / "runtime")
    copy_headers(src / "ps2xRuntime" / "src" / "lib" / "Kernel", inc / "kernel")
    copy_headers(src / "ps2xIOP" / "include", inc / "iop")
    raylib_src = find_raylib_src(args, build)
    for h in ("raylib.h", "rlgl.h", "raymath.h", "config.h"):
        if (raylib_src / h).is_file():
            (inc / "raylib").mkdir(parents=True, exist_ok=True)
            shutil.copy2(raylib_src / h, inc / "raylib" / h)
    (inc / "raylib" / "external").mkdir(parents=True, exist_ok=True)
    shutil.copy2(raylib_src / "external" / "glad.h", inc / "raylib" / "external" / "glad.h")
    copy_headers(raylib_src / "external" / "glfw" / "include", inc / "glfw")
    if args.platform.startswith("macos"):
        sse_root = (args.deps_dir / "sse2neon-src").resolve() if args.deps_dir else build
        shutil.copy2(find_one(sse_root, "sse2neon.h"), inc / "runtime" / "sse2neon.h")
    if args.ffmpeg_prefix:
        for d in ("libavcodec", "libavutil", "libswscale"):
            s = args.ffmpeg_prefix / "include" / d
            if s.is_dir():
                shutil.copytree(s, inc / "ffmpeg" / d)

    manifest = {
        "platform": args.platform,
        "zig_target": ZIG_TARGET[args.platform],
        "ps2recomp_commit": PS2RECOMP_COMMIT,
        "include_dirs": ["include/runtime", "include/kernel", "include/iop",
                         "include/raylib", "include/glfw",
                         # native FMV playback (ps2/cith_ps2_fmv.cpp) includes <libavcodec/...> directly
                         *(["include/ffmpeg"] if ffmpeg_libs else [])],
        "static_libs": ["lib/libps2_runtime.a", "lib/libps2_iop.a", *ffmpeg_libs, raylib_lib],
        "link_flags": LINK_LIBS[args.platform],
        "has_ffmpeg": bool(ffmpeg_libs),
    }
    (kit / "kit_manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"PS2 kit staged: {kit}", flush=True)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--platform", choices=sorted(ZIG_TARGET), required=True)
    ap.add_argument("--zig", type=Path, required=True,
                    help="Portable zig executable (the one the Setup bundle ships)")
    ap.add_argument("--work", type=Path, required=True, help="Scratch directory for checkout + build")
    ap.add_argument("--out", type=Path, required=True, help="Kit output directory")
    ap.add_argument("--ps2recomp-git", default=PS2RECOMP_URL,
                    help="PS2Recomp git URL or local clone (pinned commit is checked out)")
    ap.add_argument("--deps-dir", type=Path, help="Directory with <dep>-src FetchContent checkouts for offline builds")
    ap.add_argument("--ffmpeg-prefix", type=Path, help="Static minimal FFmpeg install prefix (include/, lib/)")
    ap.add_argument("--raylib-dylib", type=Path,
                    help="macOS only: libraylib.dylib from build_raylib_macos.py (built on a Mac)")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    args = ap.parse_args()

    args.work.mkdir(parents=True, exist_ok=True)
    args.zig = args.zig.resolve()
    # Zig for every platform: the C++ runtime in the kit is then the same libc++ the game links.
    tools = write_zig_wrappers(args.work, args.zig, ZIG_TARGET[args.platform])

    src = prepare_source(args.work, args.ps2recomp_git)
    build = args.work / f"build-{args.platform}"
    configure_and_build(args, src, build, tools)
    if args.platform.startswith("macos") and not (args.raylib_dylib and args.raylib_dylib.is_file()):
        exported = export_raylib_for_mac(args, build, find_raylib_src(args, build))
        print(f"macOS: raylib needs the Apple SDK. On a Mac run\n"
              f"  python3 build_raylib_macos.py --src {exported} --out libraylib.dylib\n"
              f"then rerun this command with --raylib-dylib libraylib.dylib.", flush=True)
        return 2
    stage_kit(args, src, build)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
