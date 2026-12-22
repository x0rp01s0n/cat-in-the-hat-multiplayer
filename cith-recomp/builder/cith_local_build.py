#!/usr/bin/env python3
"""Local copyright-free builder invoked by The Cat in the Hat Setup.

Lifts the user's own retail Xbox PAL default.xbe, compiles the generated C
translation units with the bundled portable Zig toolchain, links them against
the prebuilt copyright-free runtime + Co-op libraries, extracts the app icon
from the user's own XBE ($$XTIMAGE), and installs the native executable.

Streams machine-readable progress lines to stdout:
    PROGRESS <percent 0..100> <message>
    BUILT_EXE <absolute path to installed game executable>
"""

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import json
import os
from pathlib import Path
import plistlib
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib


PAL_ENTRY = 0x0015BEA7
TITLE = "The Cat in the Hat"
BUNDLE_ID = "org.cith.Recomp"

# Entry points in the PAL XMV library, absent from XbSymbolDatabase (synced with cith-recomp/build.py).
XMV = (
    ("Create", 0x001C100D, 3), ("Destroy", 0x001C1551, 1),
    ("GetStreamInfo", 0x001C1635, 2), ("CreateAudioStream", 0x001C16A2, 5),
    ("Update", 0x001C1821, 4),
)

# The PAL buffer vtable also calls Release when dropping a routed voice.
DSOUND = (("CDirectSoundBuffer_Release", 0x001A2DA0, 1),)

# Local names for verified functions in the retail PAL menu/input pipeline.
MENU = (
    ("CITH_MenuHandleInput", 0x00148EF0, 1),
    ("CITH_MenuReadDirections", 0x00149750, 5),
    ("CITH_InputButtonQuery", 0x0011E890, 3),
    ("CITH_MenuQueueText", 0x000D5EF0, 3),
    ("CITH_MenuMeasureText", 0x000D60D0, 2),
    ("CITH_SaveMenuUpdate", 0x0012DB70, 1),
    ("CITH_LoadMenuUpdate", 0x00105A60, 0),
    ("CITH_PauseMenuInit", 0x000B7530, 0),
    ("CITH_PauseMenuHandleInput", 0x000B84F0, 1),
    ("CITH_PauseMenuReadDirections", 0x000B8AF0, 5),
    ("CITH_PauseQuitConfirm", 0x000B9180, 1),
    ("CITH_PauseQuitSaveConfirm", 0x000B8FA0, 1),
    ("CITH_FrontendMenuInit", 0x00148050, 0),
    ("CITH_TitleScreenInit", 0x00146C50, 0),
    ("CITH_StockMenuCallback", 0x0014B290, 2),
    ("CITH_BindStorageDeviceTexture", 0x000F2BE0, 0),
    ("CITH_BuildPerspectiveFrustum", 0x000A7A40, 8),
    ("CITH_BuildCameraProjection", 0x001830E3, 5),
    ("CITH_InitializeDisplay", 0x001369C0, 2),
    ("CITH_UpdateFrameCamera", 0x000CFA10, 0),
    ("CITH_PresentFrame", 0x00136AD0, 0),
    ("CITH_DrawHudModel", 0x000FED70, 1),
    ("CITH_DrawHudAlternative", 0x000FEDE0, 1),
    ("CITH_DrawHudPickupBurst", 0x00100DB0, 1),
    ("CITH_QueueHudLabel", 0x00098150, 3),
    ("CITH_DrawQueuedText", 0x00132610, 2),
    ("CITH_DrawQueuedWrappedText", 0x001339E0, 4),
    ("CITH_DrawHudSprite", 0x000FEE40, 4),
    ("CITH_DialogueUpdate", 0x00078C90, 0),
    ("CITH_XACT_SetPosition", 0x001EAB3C, 5),
    ("CITH_XACT_SetVelocity", 0x001EAB65, 5),
)
MENU_STATE = (
    ("CITH_MenuFontIndex", 0x0024DC90),
    ("CITH_ActivePad", 0x0024D854),
    ("CITH_PadAwaitingStart", 0x0024D850),
    ("CITH_FrontendMenuTable", 0x0026ECE8),
    ("CITH_PauseMenuTable", 0x0029A8AC),
    ("CITH_PauseRootRows", 0x0029A8A8),
    ("CITH_SaveMenuState", 0x00268C08),
    ("CITH_LoadMenuState", 0x002674A8),
    ("CITH_StorageMemoryUnits", 0x0024DA98),
    ("CITH_CurrentLevel", 0x00262F90),
    ("CITH_HouseMenuState", 0x0026CC60),
    ("CITH_HudItems", 0x0029F2E0),
    ("CITH_TextQueueCount", 0x00289344),
    ("CITH_DialogueSpeaker", 0x002C4C3C),
    ("CITH_DialogueState", 0x002C4C00),
    ("CITH_FishCutscene", 0x00222844),
)
TITLE_HOOKS = (
    "portal_hook.c", "menu_input.c", "menu_prompts.c", "display_menu.c",
    "storage_art.c", "title_press_any.c", "widescreen.c", "xact_perf.c",
)


def emit_progress(pct: int, msg: str):
    pct = max(0, min(100, int(pct)))
    print(f"PROGRESS {pct} {msg}", flush=True)


def run_cmd(cmd, *, cwd=None, env=None, quiet=True):
    kw = {"cwd": str(cwd) if cwd else None, "env": env}
    if os.name == "nt":
        kw["creationflags"] = 0x08000000  # CREATE_NO_WINDOW
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, **kw)
    if proc.returncode != 0:
        lines = [ln.strip() for ln in proc.stdout.splitlines() if ln.strip()]
        tail = "\n".join(lines[-30:])
        print(tail, file=sys.stderr, flush=True)
        first_err = next((ln for ln in lines if "error:" in ln.lower() or "undefined" in ln.lower()), lines[-1] if lines else f"exit {proc.returncode}")
        raise RuntimeError(first_err)
    if not quiet and proc.stdout:
        print(proc.stdout, file=sys.stderr, flush=True)
    return proc.stdout


# ---- Extract 128x128 DXT1 Xbox Title Icon ($$XTIMAGE) from user's default.xbe ----

def _decode_rgb565(c: int):
    r = ((c >> 11) & 31) * 255 // 31
    g = ((c >> 5) & 63) * 255 // 63
    b = (c & 31) * 255 // 31
    return r, g, b


def _decode_dxt1_rgba(data: bytes, w: int, h: int) -> bytearray:
    rgba = bytearray(w * h * 4)
    pos = 0
    for by in range(0, h, 4):
        for bx in range(0, w, 4):
            if pos + 8 > len(data):
                break
            c0, c1, bits = struct.unpack_from("<HHI", data, pos)
            pos += 8
            r0, g0, b0 = _decode_rgb565(c0)
            r1, g1, b1 = _decode_rgb565(c1)
            if c0 > c1:
                pal = [
                    (r0, g0, b0, 255),
                    (r1, g1, b1, 255),
                    ((2 * r0 + r1) // 3, (2 * g0 + g1) // 3, (2 * b0 + b1) // 3, 255),
                    ((r0 + 2 * r1) // 3, (g0 + 2 * g1) // 3, (b0 + 2 * b1) // 3, 255),
                ]
            else:
                pal = [
                    (r0, g0, b0, 255),
                    (r1, g1, b1, 255),
                    ((r0 + r1) // 2, (g0 + g1) // 2, (b0 + b1) // 2, 255),
                    (0, 0, 0, 0),
                ]
            for py in range(4):
                for px in range(4):
                    idx = (bits >> (2 * (py * 4 + px))) & 3
                    x, y = bx + px, by + py
                    if x < w and y < h:
                        o = (y * w + x) * 4
                        rgba[o : o + 4] = bytes(pal[idx])
    return rgba


def _encode_png(rgba: bytes, w: int, h: int) -> bytes:
    def chunk(tag: bytes, payload: bytes) -> bytes:
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload) & 0xFFFFFFFF)

    rows = bytearray()
    stride = w * 4
    for y in range(h):
        rows.append(0)
        rows.extend(rgba[y * stride : (y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(rows), 9)) + chunk(b"IEND", b"")


def _encode_win_icon_res(png_bytes: bytes, w: int, h: int) -> bytes:
    """Build a standard Win32 binary .res file (RT_ICON + RT_GROUP_ICON) directly in Python."""
    def entry(rtype: int, rname: int, data: bytes) -> bytes:
        hdr = struct.pack(
            "<IIHHHHIHHII",
            len(data), 32, 0xFFFF, rtype, 0xFFFF, rname, 0, 0x1030, 0x0409, 0, 0,
        )
        return hdr + data + b"\x00" * ((-len(data)) & 3)

    null_hdr = struct.pack("<IIHHHHIHHII", 0, 32, 0xFFFF, 0, 0xFFFF, 0, 0, 0, 0, 0, 0)
    grp = struct.pack("<HHH", 0, 1, 1) + struct.pack(
        "<BBBBHHIH",
        w if w < 256 else 0, h if h < 256 else 0, 0, 0, 1, 32, len(png_bytes), 1,
    )
    return null_hdr + entry(3, 1, png_bytes) + entry(14, 1, grp)


def extract_xbe_icon(xbe_bytes: bytes, png_out: Path, res_out: Path | None = None) -> bool:
    try:
        if not xbe_bytes.startswith(b"XBEH"):
            return False
        base = struct.unpack_from("<I", xbe_bytes, 0x104)[0]
        cnt, tbl = struct.unpack_from("<II", xbe_bytes, 0x11C)
        sec_data = None
        for i in range(cnt):
            _, _, _, ra, rsz, nva = struct.unpack_from("<6I", xbe_bytes, tbl - base + i * 56)
            end = xbe_bytes.find(b"\x00", nva - base)
            name = xbe_bytes[nva - base : end].decode("ascii", "ignore")
            if name == "$$XTIMAGE":
                sec_data = xbe_bytes[ra : ra + rsz]
                break
        if not sec_data or not sec_data.startswith(b"XPR0") or len(sec_data) < 2048 + 8192:
            return False
        hdr_size = struct.unpack_from("<I", sec_data, 8)[0]
        fmt_word = struct.unpack_from("<I", sec_data, 24)[0]
        fmt = (fmt_word >> 8) & 0xFF
        w = 1 << ((fmt_word >> 20) & 0xF)
        h = 1 << ((fmt_word >> 24) & 0xF)
        if fmt != 0x0C or w < 16 or h < 16 or w > 512 or h > 512:
            return False
        rgba = _decode_dxt1_rgba(sec_data[hdr_size:], w, h)
        png = _encode_png(bytes(rgba), w, h)
        png_out.parent.mkdir(parents=True, exist_ok=True)
        png_out.write_bytes(png)
        if res_out is not None:
            res_out.parent.mkdir(parents=True, exist_ok=True)
            res_out.write_bytes(_encode_win_icon_res(png, w, h))
        return True
    except Exception:
        return False


def title_main_source(template: Path, entry_va: int = PAL_ENTRY) -> str:
    main = template.read_text(encoding="utf-8")
    main = main.replace("YOUR_GAME_NAME", TITLE).replace(
        "0x00000000  /* XBE entry point VA */",
        f"0x{entry_va:08X}  /* XBE entry point VA */",
    )
    main = main.replace(r"game\\Your Game Title", r"..\\..\\game")
    for stock, neutral in (
        ("Xbox memory layout", "game memory layout"),
        ("Xbox memory mapped", "Game memory mapped"),
        ("Xbox kernel replacement", "game compatibility runtime"),
        ("Xbox regs:", "Guest registers:"),
        ("Xbox VA of fault:", "Guest address of fault:"),
        ('host_error_box("Recomp",', 'host_error_box("' + TITLE + '",'),
    ):
        main = main.replace(stock, neutral)
    main = main.replace(
        '#include "xbox_watchpoint.h"',
        '#include "xbox_watchpoint.h"\n#include "language.h"\n#include "first_run_setup.h"\n'
        '#ifdef CITH_COOP_DIRECT_HOOKS\n#include "pal-hooks.h"\n#endif',
    )
    main = main.replace(
        "    setvbuf(stderr, NULL, _IONBF, 0);",
        "    setvbuf(stderr, NULL, _IONBF, 0);\n"
        "#ifdef CITH_COOP_DIRECT_HOOKS\n    pal_coop_install_hooks();\n#endif",
    )
    main = main.replace(
        "#ifdef _WIN32\n/* The windowed program",
        """static int choose_startup_language(void)
{
    char tried[1024];
    if (!find_game(tried, sizeof tried)) {
        if (!cith_first_run_setup())
            return 0;
    } else {
        cith_first_run_ensure_runtime_env();
    }
    return cith_language_startup();
}

#ifdef _WIN32
/* The windowed program""",
    )
    for entry in ("title_main", "host_main_posix"):
        main = main.replace(
            f"    return {entry}(",
            f"    if (!choose_startup_language())\n        return 0;\n    return {entry}(",
        )
    return main


def title_recomp_manual_source(template: Path) -> str:
    source = template.read_text(encoding="utf-8")
    target = "recomp_func_t recomp_lookup_manual(uint32_t xbox_va)\n{"
    replacement = (
        "#ifdef CITH_COOP_DIRECT_HOOKS\n"
        "recomp_func_t __wrap_recomp_lookup_manual(uint32_t xbox_va);\n"
        "recomp_func_t __real_recomp_lookup_manual(uint32_t xbox_va);\n"
        "recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { return __wrap_recomp_lookup_manual(xbox_va); }\n"
        "recomp_func_t __real_recomp_lookup_manual(uint32_t xbox_va)\n"
        "#else\n"
        "recomp_func_t recomp_lookup_manual(uint32_t xbox_va)\n"
        "#endif\n{"
    )
    if target not in source:
        raise RuntimeError("unexpected recomp_manual.c template")
    return source.replace(target, replacement, 1)


def finalize_install(*, staged_exe: Path, final_exe: Path, work: Path, install_dir: Path, bundle: Path,
                     is_win: bool, is_mac: bool, has_icon: bool, icon_png: Path, version: str,
                     mac_exe_name: str, mac_dylib_dirs, copy_dxc: bool = True) -> Path:
    """Install the linked executable (and on macOS wrap it into a signed .app bundle)."""
    emit_progress(95, "Finalizing installation...")
    if is_mac:
        # Build & codesign macOS .app bundle
        app_dst = Path("/Applications/The Cat in the Hat.app")
        if not os.access("/Applications", os.W_OK):
            user_apps = Path.home() / "Applications"
            user_apps.mkdir(parents=True, exist_ok=True)
            app_dst = user_apps / "The Cat in the Hat.app"
        staged_app = work / "The Cat in the Hat.app"
        contents = staged_app / "Contents"
        macos_dir = contents / "MacOS"
        fw_dir = contents / "Frameworks"
        res_dir = contents / "Resources"
        for d in (macos_dir, fw_dir, res_dir):
            d.mkdir(parents=True, exist_ok=True)
        shutil.copy2(staged_exe, macos_dir / mac_exe_name)
        os.chmod(macos_dir / mac_exe_name, 0o755)
        # Copy runtime dylibs (SDL3, MoltenVK, Vulkan loader, DXC / PS2 runtime)
        for rt_dir in mac_dylib_dirs:
            if not rt_dir.is_dir():
                continue
            for item in rt_dir.iterdir():
                if item.is_file() and item.suffix == ".dylib":
                    shutil.copy2(item, fw_dir / item.name)
                elif item.is_dir():
                    shutil.copytree(item, res_dir / item.name, dirs_exist_ok=True)
        # Create .icns from extracted PNG using macOS built-in sips + iconutil
        icns_ok = False
        if has_icon and icon_png.is_file():
            iconset = work / "cith.iconset"
            iconset.mkdir(exist_ok=True)
            try:
                for sz in (16, 32, 128, 256, 512):
                    run_cmd(["/usr/bin/sips", "-z", str(sz), str(sz), str(icon_png),
                             "--out", str(iconset / f"icon_{sz}x{sz}.png")])
                    run_cmd(["/usr/bin/sips", "-z", str(sz * 2), str(sz * 2), str(icon_png),
                             "--out", str(iconset / f"icon_{sz}x{sz}@2x.png")])
                run_cmd(["/usr/bin/iconutil", "-c", "icns", str(iconset),
                         "-o", str(res_dir / "cith.icns")])
                icns_ok = True
            except Exception:
                icns_ok = False
        plist = {
            "CFBundleDevelopmentRegion": "en",
            "CFBundleExecutable": mac_exe_name,
            "CFBundleIdentifier": BUNDLE_ID,
            "CFBundleInfoDictionaryVersion": "6.0",
            "CFBundleName": TITLE,
            "CFBundleDisplayName": TITLE,
            "CFBundlePackageType": "APPL",
            "CFBundleShortVersionString": version.lstrip("v"),
            "CFBundleVersion": version,
            "LSMinimumSystemVersion": "13.0",
            "LSApplicationCategoryType": "public.app-category.games",
            "NSPrincipalClass": "NSApplication",
            "NSHighResolutionCapable": True,
        }
        if icns_ok:
            plist["CFBundleIconFile"] = "cith.icns"
        with (contents / "Info.plist").open("wb") as pf:
            plistlib.dump(plist, pf)
        # Point binary rpath at @executable_path/../Frameworks (guard against duplicate rpath)
        exe_bin = macos_dir / mac_exe_name
        try:
            rpaths = subprocess.run(
                ["/usr/bin/otool", "-l", str(exe_bin)],
                check=False, capture_output=True, text=True,
            ).stdout
            if "@executable_path/../Frameworks" not in rpaths:
                run_cmd(["/usr/bin/install_name_tool", "-add_rpath", "@executable_path/../Frameworks",
                         str(exe_bin)])
        except Exception:
            pass
        run_cmd(["/usr/bin/codesign", "--force", "--deep", "--sign", "-", str(staged_app)])
        run_cmd(["/usr/bin/codesign", "--verify", "--deep", "--strict", str(staged_app)])
        if app_dst.exists():
            shutil.rmtree(app_dst)
        run_cmd(["/usr/bin/ditto", str(staged_app), str(app_dst)])
        lsreg = "/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister"
        if os.path.exists(lsreg):
            subprocess.run([lsreg, "-f", str(app_dst)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        final_exe = app_dst / "Contents" / "MacOS" / mac_exe_name
    else:
        tmp_final = install_dir / (final_exe.name + ".new")
        shutil.copy2(staged_exe, tmp_final)
        if not is_win:
            os.chmod(tmp_final, 0o755)
        os.replace(tmp_final, final_exe)
        # Copy Linux libdxcompiler.so beside final binary
        dxc_src = bundle / "runtime" / "libdxcompiler.so"
        if copy_dxc and dxc_src.is_file():
            dxc_dst = install_dir / "libdxcompiler.so"
            shutil.copy2(dxc_src, str(dxc_dst) + ".new")
            os.chmod(str(dxc_dst) + ".new", 0o755)
            os.replace(str(dxc_dst) + ".new", dxc_dst)

    # Copy default input_bindings.json if absent
    ib_src = bundle / "config" / "input_bindings.json"
    ib_dst = install_dir / "input_bindings.json"
    if ib_src.is_file() and not ib_dst.is_file():
        shutil.copy2(ib_src, ib_dst)

    # Write version stamp
    (install_dir / "version.txt").write_text(version + "\n", encoding="utf-8")
    return final_exe


def build_ps2_game(args, bundle: Path, manifest: dict, elf_src: Path, install_dir: Path, zig_exe: Path):
    """PS2 disc: lift the boot ELF + overlays locally and link against the bundled PS2 runtime kit."""
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import cith_ps2_build  # type: ignore

    platform = manifest["platform"]
    is_win = platform == "windows-x64"
    is_mac = platform.startswith("macos")
    emit_progress(21, "Validating game executable...")
    install_dir.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="cith-build-"))
    zig_cache = Path(tempfile.gettempdir()) / "cith-zig-cache"
    zig_cache.mkdir(parents=True, exist_ok=True)
    zig_env = dict(os.environ)
    zig_env["ZIG_GLOBAL_CACHE_DIR"] = str(zig_cache)
    zig_env["ZIG_LOCAL_CACHE_DIR"] = str(zig_cache)
    zig_env["ZIG_LIB_DIR"] = str(bundle / "zig" / "lib")
    try:
        staged = cith_ps2_build.build_ps2(
            bundle=bundle, manifest=manifest, elf_src=elf_src, install_dir=install_dir, work=work,
            version=args.version, jobs=args.jobs, zig_exe=zig_exe, zig_env=zig_env,
            emit_progress=emit_progress, run_cmd=run_cmd,
        )
        emit_progress(95, "Finalizing installation...")
        if is_win:
            final_exe = install_dir / "The Cat in the Hat.exe"
        elif is_mac:
            final_exe = staged
        else:
            final_exe = install_dir / "The-Cat-in-the-Hat"
        icon_png = install_dir / "cathut.png"
        final_exe = finalize_install(
            staged_exe=staged, final_exe=final_exe, work=work, install_dir=install_dir, bundle=bundle,
            is_win=is_win, is_mac=is_mac, has_icon=icon_png.is_file(), icon_png=icon_png,
            version=args.version, mac_exe_name=staged.name,
            mac_dylib_dirs=[bundle / "ps2" / "kit" / "lib"], copy_dxc=False,
        )
        emit_progress(100, "Build complete!")
        print(f"BUILT_EXE {final_exe}", flush=True)
    finally:
        if not os.environ.get("CITH_KEEP_BUILD_DIR"):
            shutil.rmtree(work, ignore_errors=True)
        else:
            print(f"[builder] kept work dir {work}", file=sys.stderr, flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xbe", type=Path, required=True, help="Path to default.xbe or PS2 boot ELF / disc")
    parser.add_argument("--install-dir", type=Path, required=True)
    parser.add_argument("--bundle-dir", type=Path, required=True)
    parser.add_argument("--target", default="auto",
                        choices=("auto", "xbox-pal", "xbox-ntsc", "ps2-pal", "ps2-ntsc"),
                        help="Target guest binary edition (default: auto-detect)")
    parser.add_argument("--version", default="v0.1.0")
    parser.add_argument("--jobs", type=int, default=max(1, min(16, os.cpu_count() or 4)))
    args = parser.parse_args()

    bundle = args.bundle_dir.resolve()
    install_dir = args.install_dir.resolve()
    xbe_src = args.xbe.resolve()
    manifest = json.loads((bundle / "runtime_manifest.json").read_text(encoding="utf-8-sig"))
    platform = manifest["platform"]  # linux-x64 | windows-x64 | macos-arm64
    is_win = platform == "windows-x64"
    is_mac = platform == "macos-arm64"

    toolkit = bundle / "toolkit"
    scripts_dir = bundle / "scripts"
    zig_exe = bundle / "zig" / ("zig.exe" if is_win else "zig")
    xbsdb_exe = bundle / "bin" / ("XbSymbolDatabaseCLI.exe" if is_win else "XbSymbolDatabaseCLI")
    py_exe = Path(sys.executable)

    sys.path.insert(0, str(scripts_dir))
    import portal_symbols  # type: ignore
    import coop_manifest  # type: ignore

    detected_target = args.target
    entry_va = PAL_ENTRY
    with xbe_src.open("rb") as fh:
        is_elf = fh.read(4) == b"\x7fELF"
    try:
        from targets.registry import detect_target  # type: ignore
        tinfo = detect_target(xbe_src.parent if is_elf else xbe_src)
        if detected_target == "auto":
            detected_target = tinfo.target_id
        if tinfo.entry_va:
            entry_va = tinfo.entry_va
    except Exception:
        if detected_target == "auto":
            detected_target = "ps2-pal" if is_elf else "xbox-pal"

    if detected_target in ("ps2-pal", "ps2-ntsc"):
        if not (bundle / "ps2" / "kit" / "kit_manifest.json").is_file():
            raise RuntimeError("This Setup was built without the runtime for this disc edition.")
        build_ps2_game(args, bundle, manifest, xbe_src, install_dir, zig_exe)
        return
    if detected_target not in ("xbox-pal", "xbox-ntsc"):
        raise RuntimeError(
            f"Detected target '{detected_target}' (entry 0x{entry_va:08X}); "
            "this Setup supports The Cat in the Hat discs only."
        )

    addr_overrides = {}
    if detected_target == "xbox-ntsc":
        sym_json = scripts_dir / "targets" / "symbols_xbox_ntsc.json"
        if not sym_json.is_file():
            raise RuntimeError(f"Missing NTSC symbol table in bundle: {sym_json}")
        sym_doc = json.loads(sym_json.read_text(encoding="utf-8"))
        addr_overrides = {
            name: row["va"]
            for name, row in sym_doc["symbols"].items()
            if row.get("va") is not None
        }

    emit_progress(21, f"Validating {detected_target} executable...")
    xbe_bytes = xbe_src.read_bytes()
    portal = portal_symbols.symbols(xbe_bytes)["symbols"]

    install_dir.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="cith-build-"))
    zig_cache = Path(tempfile.gettempdir()) / "cith-zig-cache"
    zig_cache.mkdir(parents=True, exist_ok=True)
    zig_env = dict(os.environ)
    zig_env["ZIG_GLOBAL_CACHE_DIR"] = str(zig_cache)
    zig_env["ZIG_LOCAL_CACHE_DIR"] = str(zig_cache)
    zig_env["ZIG_LIB_DIR"] = str(bundle / "zig" / "lib")

    try:
        # Extract user's own Xbox icon from $$XTIMAGE (zero copyrighted assets in bundle)
        icon_png = install_dir / "cathut.png"
        icon_res = work / "icon.res" if is_win else None
        has_icon = extract_xbe_icon(xbe_bytes, icon_png, icon_res)

        # ---- Stage 2: Lift default.xbe -> generated C files ----
        lift_dir = work / "lift"
        title_dir = work / "title"
        (title_dir / "src" / "recomp" / "gen").mkdir(parents=True, exist_ok=True)
        lift_dir.mkdir(parents=True, exist_ok=True)
        work_xbe = lift_dir / "default.xbe"
        shutil.copyfile(xbe_src, work_xbe)

        (title_dir / "src" / "main.c").write_text(
            title_main_source(toolkit / "templates" / "new-game" / "src" / "main.c", entry_va), encoding="utf-8"
        )
        (title_dir / "src" / "recomp_manual.c").write_text(
            title_recomp_manual_source(toolkit / "templates" / "new-game" / "src" / "recomp_manual.c"),
            encoding="utf-8",
        )

        extra_entries = [dict(s, library="CITH") for s in portal] + [
            {"name": "XMVPlayback" + name, "address": addr_overrides.get("XMVPlayback" + name, address), "kind": "function",
             "library": "XMV", "stack_bytes": 4 * arguments}
            for name, address, arguments in XMV
        ] + [
            {"name": name, "address": addr_overrides.get(name, address), "kind": "function",
             "library": library, "stack_bytes": 4 * arguments}
            for library, rows in (("DSOUND", DSOUND), ("CITH", MENU))
            for name, address, arguments in rows
        ] + [
            {"name": name, "address": addr_overrides.get(name, address), "kind": "variable", "library": "CITH"}
            for name, address in MENU_STATE
        ]
        existing = {row["name"] for row in extra_entries}
        extra_entries.extend(coop_manifest.extra_symbols(existing, addr_overrides=addr_overrides))
        extra_json = lift_dir / "extra_symbols.json"
        extra_json.write_text(json.dumps({"symbols": extra_entries}, indent=2), encoding="utf-8")

        symbols_json = lift_dir / "default_xdk_symbols.json"
        analysis_json = lift_dir / "default_analysis.json"
        disasm_dir = lift_dir / "disasm"
        func_id_dir = lift_dir / "func_id"
        recomp_dir = lift_dir / "recomp"

        py_env = dict(os.environ)
        py_env["PYTHONPATH"] = str(toolkit) + os.pathsep + str(bundle / "site-packages")

        emit_progress(23, "Scanning Xbox XDK symbols...")
        run_cmd([str(py_exe), "-m", "tools.xdk_symbols", str(work_xbe),
                 "--cli", str(xbsdb_exe), "--extra", str(extra_json), "--out", str(symbols_json)],
                cwd=toolkit, env=py_env)

        emit_progress(26, "Parsing XBE sections...")
        run_cmd([str(py_exe), "-m", "tools.xbe_parser", str(work_xbe), "--json", str(analysis_json)],
                cwd=toolkit, env=py_env)

        emit_progress(29, "Disassembling game code...")
        run_cmd([str(py_exe), "-m", "tools.disasm", str(work_xbe),
                 "--analysis-json", str(analysis_json), "-o", str(disasm_dir)],
                cwd=toolkit, env=py_env)

        emit_progress(35, "Identifying game functions...")
        run_cmd([str(py_exe), "-m", "tools.func_id", str(work_xbe),
                 "--functions", str(disasm_dir / "functions.json"),
                 "--strings", str(disasm_dir / "strings.json"),
                 "--xrefs", str(disasm_dir / "xrefs.json"),
                 "-o", str(func_id_dir)],
                cwd=toolkit, env=py_env)

        hle_impl_args = ["--hle-impl", str(toolkit / "src" / "hle")]
        hooks_src = bundle / "hooks-src"
        for name in TITLE_HOOKS:
            hle_impl_args.extend(["--hle-impl", str(hooks_src / name)])
        for name in (*coop_manifest.STOCK_HOOK_FILENAMES, "pal-coop-hle.c"):
            hle_impl_args.extend(["--hle-impl", str(hooks_src / name)])

        emit_progress(38, "Lifting x86 game code to C...")
        run_cmd([str(py_exe), "-m", "tools.recomp", str(work_xbe),
                 "--all", "--split-cost", "14000", "--jobs", str(args.jobs),
                 "--disasm-dir", str(disasm_dir), "--func-id-dir", str(func_id_dir),
                 "-o", str(recomp_dir), "--icall-sites", str(recomp_dir / "icall_sites.json"),
                 "--gen-dir", str(title_dir / "src" / "recomp" / "gen"),
                 "--exclude-manual", str(title_dir / "src" / "recomp_manual.c"),
                 "--hle-symbols", str(symbols_json), *hle_impl_args],
                cwd=toolkit, env=py_env)

        # ---- Stage 3: Compile lifted C files in parallel with bundled Zig ----
        gen_files = sorted((title_dir / "src" / "recomp" / "gen").glob("*.c"))
        compile_units = [
            title_dir / "src" / "main.c",
            title_dir / "src" / "recomp_manual.c",
            *gen_files,
        ]
        obj_dir = work / "obj"
        obj_dir.mkdir(exist_ok=True)

        target_triple = manifest["zig_target"]
        base_cflags = [
            str(zig_exe), "cc", "-target", target_triple,
            "-std=c11", "-O2", "-DNDEBUG", "-fno-sanitize=all", "-w",
            "-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX",
            "-DCITH_COOP_DIRECT_HOOKS", "-DCITH_PAL_NATIVE_NET",
            "-DRECOMP_APP_PROFILE=\"org.cith.Recomp\"",
            "-DRECOMP_APP_TITLE_ID=0x56550028u",
            f"-DCITH_VERSION_STRING=\"{args.version}\"",
            f"-I{title_dir / 'src'}",
            f"-I{title_dir / 'src' / 'recomp'}",
            f"-I{bundle / 'include'}",
            f"-I{toolkit / 'include'}",
            f"-I{toolkit / 'templates' / 'runtime'}",
            f"-I{toolkit / 'src'}",
            f"-I{toolkit / 'src' / 'hle'}",
            f"-I{toolkit / 'src' / 'host'}",
            f"-I{toolkit / 'src' / 'kernel'}",
            f"-I{toolkit / 'src' / 'd3d'}",
            f"-I{toolkit / 'src' / 'audio'}",
            f"-I{toolkit / 'src' / 'apu'}",
            f"-I{toolkit / 'src' / 'nv2a'}",
            f"-I{toolkit / 'src' / 'net'}",
            f"-I{toolkit / 'src' / 'video'}",
            f"-I{toolkit / 'src' / 'usb'}",
            f"-I{toolkit / 'src' / 'input'}",
            f"-I{toolkit / 'src' / 'config'}",
            f"-I{toolkit / 'src' / 'platform'}",
        ]
        if platform == "linux-x64":
            base_cflags.append("-D_POSIX_C_SOURCE=200809L")
        if detected_target == "xbox-ntsc":
            base_cflags.append("-DCITH_TARGET_XBOX_NTSC")

        quiet_h = bundle / "include" / "quiet_log.h"
        total_units = len(compile_units)
        objects = []

        def compile_one(src_path: Path) -> Path:
            out_obj = obj_dir / (src_path.stem + ".o")
            cmd = list(base_cflags)
            if src_path.name == "main.c" and quiet_h.is_file():
                cmd.extend(["-include", str(quiet_h)])
            cmd.extend(["-c", str(src_path), "-o", str(out_obj)])
            run_cmd(cmd, env=zig_env)
            return out_obj

        emit_progress(45, f"Compiling native game code (0/{total_units})...")
        done_units = 0
        with ThreadPoolExecutor(max_workers=args.jobs) as pool:
            futs = {pool.submit(compile_one, src): src for src in compile_units}
            for fut in as_completed(futs):
                objects.append(fut.result())
                done_units += 1
                pct = 45 + int(43 * done_units / total_units)
                emit_progress(pct, f"Compiling native game code ({done_units}/{total_units})...")

        # Optional Windows icon resource (pure Python .res, zero zig-rc overhead)
        win_res_obj = icon_res if (is_win and has_icon and icon_res and icon_res.is_file()) else None

        # ---- Stage 4: Link native executable ----
        emit_progress(90, "Linking native executable...")
        rt_by_target = manifest.get("runtime_libs_by_target", {})
        selected_rt = rt_by_target.get(detected_target)
        libs = []
        for rel in manifest["static_libs"]:
            if selected_rt and Path(rel).name == "libcith_runtime.a":
                libs.append(str(bundle / selected_rt))
            else:
                libs.append(str(bundle / rel))
        sys_libs = list(manifest.get("link_flags", []))

        if is_win:
            final_exe = install_dir / "The Cat in the Hat.exe"
            staged_exe = work / "The Cat in the Hat.exe"
        elif is_mac:
            final_exe = work / "cat-eu_recomp"
            staged_exe = final_exe
        else:
            final_exe = install_dir / "The-Cat-in-the-Hat"
            staged_exe = work / "The-Cat-in-the-Hat"

        link_cmd = [
            str(zig_exe), "c++", "-target", target_triple,
            "-O2", "-fno-sanitize=all",
            *[str(o) for o in sorted(objects)],
        ]
        if win_res_obj is not None:
            link_cmd.append(str(win_res_obj))
        if not is_mac:
            link_cmd.append("-Wl,--start-group")
        link_cmd.extend(libs)
        if not is_mac:
            link_cmd.append("-Wl,--end-group")
        link_cmd.extend(sys_libs)
        link_cmd.extend(["-o", str(staged_exe)])
        run_cmd(link_cmd, env=zig_env)

        final_exe = finalize_install(
            staged_exe=staged_exe, final_exe=final_exe, work=work, install_dir=install_dir,
            bundle=bundle, is_win=is_win, is_mac=is_mac, has_icon=has_icon, icon_png=icon_png,
            version=args.version, mac_exe_name="cat-eu_recomp", mac_dylib_dirs=[bundle / "runtime"],
        )

        emit_progress(100, "Build complete!")
        print(f"BUILT_EXE {final_exe}", flush=True)
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"ERROR {exc}", flush=True)
        sys.exit(1)
