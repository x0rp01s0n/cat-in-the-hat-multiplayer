#!/usr/bin/env python3
"""Build the minimal static FFmpeg the second-disc runtime needs for its FMVs.

PS2Recomp's MPEG stub (ps2xRuntime/src/lib/Kernel/Stubs/MPEG.cpp) decodes the PSS
intro and cut-scene videos with libavcodec (mpeg2video decoder + mpegvideo parser),
libswscale (YUV -> RGBA) and libavutil.  Without it the game waits forever in the
first video, so every runtime kit must carry these three static libraries.

Only the packager runs this, once per target, with the bundled Zig as the compiler
(the same cross toolchain as build_ps2_kit.py), so the result has no system
dependencies.  The build is LGPL-2.1+ only (no --enable-gpl / --enable-nonfree).

    python3 build_ffmpeg_static.py --src ffmpeg-7.1 --platform linux-x64 \\
        --zig <zig> --out cith-builds/ffmpeg-static/linux-x64

then pass `--ffmpeg-prefix cith-builds/ffmpeg-static/linux-x64` to build_ps2_kit.py.
`--src` is an unpacked release tarball from https://ffmpeg.org/releases/ (7.x tested
API-wise; any release with avcodec_send_packet / av_parser_parse2 works).
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build_ps2_kit import ZIG_TARGET, write_zig_wrappers  # noqa: E402

FFMPEG_TARGET = {
    "linux-x64": ("linux", "x86_64"),
    "windows-x64": ("mingw32", "x86_64"),
    "macos-arm64": ("darwin", "aarch64"),
    "macos-x64": ("darwin", "x86_64"),
}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--src", type=Path, required=True, help="unpacked FFmpeg source tree")
    ap.add_argument("--platform", choices=sorted(FFMPEG_TARGET), required=True)
    ap.add_argument("--zig", type=Path, required=True, help="zig executable used as cc/ar/ranlib")
    ap.add_argument("--out", type=Path, required=True, help="install prefix (include/ + lib/)")
    ap.add_argument("--work", type=Path, help="build directory (default: <out>.build)")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    args = ap.parse_args()

    src = args.src.resolve()
    if not (src / "configure").is_file():
        sys.exit(f"{src} is not an FFmpeg source tree (no ./configure)")
    out = args.out.resolve()
    work = (args.work or out.with_name(out.name + ".build")).resolve()
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    tools = write_zig_wrappers(work, args.zig.resolve(), ZIG_TARGET[args.platform])
    target_os, arch = FFMPEG_TARGET[args.platform]
    nm = shutil.which("llvm-nm") or shutil.which("nm") or "nm"

    env = dict(os.environ)
    cache = work / "zig-cache"
    env.update(ZIG_GLOBAL_CACHE_DIR=str(cache), ZIG_LOCAL_CACHE_DIR=str(cache))

    cmd = [
        str(src / "configure"),
        f"--prefix={out}",
        "--enable-cross-compile", f"--target-os={target_os}", f"--arch={arch}",
        f"--cc={tools['cc']}", f"--cxx={tools['cxx']}", f"--ar={tools['ar']}",
        f"--ranlib={tools['ranlib']}", f"--nm={nm} -g", "--pkg-config=false",
        "--enable-static", "--disable-shared",
        "--disable-programs", "--disable-doc", "--disable-debug", "--disable-network",
        "--disable-autodetect", "--disable-iconv", "--disable-everything",
        "--disable-avdevice", "--disable-avformat", "--disable-avfilter", "--disable-swresample",
        "--enable-avcodec", "--enable-avutil", "--enable-swscale",
        "--enable-decoder=mpeg2video", "--enable-parser=mpegvideo",
        # NASM is not part of the bundled toolchain; C + inline asm is ample for SD video.
        "--disable-x86asm",
    ]
    if target_os == "mingw32":
        # PE code needs no -fPIC.
        cmd.append("--enable-w32threads")
    else:
        cmd.append("--enable-pic")
    print("+", " ".join(cmd), flush=True)
    subprocess.run(cmd, cwd=work, env=env, check=True)
    if target_os == "linux":
        # glibc 2.28 (the Zig target) still exports sysctl(), so configure's link test finds it,
        # but the headers Zig ships no longer have <sys/sysctl.h>; Linux never needs it here.
        for cfg, old, new in (("config.h", "#define HAVE_SYSCTL 1", "#define HAVE_SYSCTL 0"),
                              ("ffbuild/config.mak", "HAVE_SYSCTL=yes", "!HAVE_SYSCTL=yes")):
            p = work / cfg
            p.write_text(p.read_text(encoding="utf-8").replace(old, new), encoding="utf-8")
    subprocess.run(["make", f"-j{args.jobs}"], cwd=work, env=env, check=True)
    shutil.rmtree(out, ignore_errors=True)
    subprocess.run(["make", "install"], cwd=work, env=env, check=True)
    for name in ("libavcodec.a", "libswscale.a", "libavutil.a"):
        if not (out / "lib" / name).is_file():
            sys.exit(f"missing {out / 'lib' / name} after install")
    print(f"FFmpeg ({args.platform}) installed to {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
