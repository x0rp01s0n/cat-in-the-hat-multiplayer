#!/usr/bin/env python3
"""The Cat in the Hat Recomp: import a PAL disc image, build and play natively."""

import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

import portal_symbols
import symbol_catalog
from targets import ps2_iso
import xdvdfs_unpack

ROOT = Path(__file__).resolve().parent
COOP_DIR = ROOT.parent / "coop"
TOOLKIT_URL = "https://github.com/phobos665/DirectXbox-Recomp.git"
TOOLKIT_REVISION = "5f877c0fa584a2818b32e386828ae1552e14bb4a"
TITLE = "The Cat in the Hat"
ENTRY = 0x0015BEA7
NTSC_ENTRY = 0x001586F7
TITLE_ID = 0x56550028
EXE = ".exe" if os.name == "nt" else ""
REQUIRED_COMMON = (
    "default.xbe", "FMV/vug.xmv",
    "data/Menus/Global.wad", "data/Menus/Hub.wad",
    "data/Data1/Clock.wad", "data/Data2/Bath.wad", "data/sfx/Global.xwb",
    "data/Speech/CatFESpeech.xwb", "data/Music/GeneralMusic.xwb", "shaders/level.xvu", "shaders/level.xpu",
    "shaders/water.xvu", "shaders/matrixPaletteSkinning2.xvu",
)
REQUIRED = REQUIRED_COMMON + ("FMV/intro1_UK.xmv", "data/Menus/Front_UK.wad")
REQUIRED_NTSC = REQUIRED_COMMON + ("FMV/intro1.xmv", "data/Menus/FrontEnd.wad")

# Entry points in the PAL XMV library, absent from XbSymbolDatabase.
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
TITLE_HOOKS = ("portal_hook.c", "menu_input.c", "menu_prompts.c", "display_menu.c",
               "storage_art.c", "title_press_any.c", "widescreen.c", "xact_perf.c")


def run(*args, **kwargs):
    subprocess.run([str(arg) for arg in args], check=True, **kwargs)


def git_value(kit, *args):
    return subprocess.check_output(["git", "-C", str(kit), *args], text=True).strip()


def detect_xbe_target(xbe_bytes):
    if not xbe_bytes.startswith(b"XBEH") or len(xbe_bytes) < 0x180:
        raise ValueError("default.xbe is not a valid disc executable")
    base = struct.unpack_from("<I", xbe_bytes, 0x104)[0]
    cert = struct.unpack_from("<I", xbe_bytes, 0x118)[0] - base
    title_id = struct.unpack_from("<I", xbe_bytes, cert + 8)[0]
    entry = struct.unpack_from("<I", xbe_bytes, 0x128)[0] ^ 0xA8FC57AB
    if title_id == TITLE_ID and entry == ENTRY:
        return "xbox-pal", ENTRY
    if title_id == TITLE_ID and entry == NTSC_ENTRY:
        return "xbox-ntsc", NTSC_ENTRY
    raise ValueError("this port currently supports the retail Xbox PAL or NTSC disc (VU-040)")


def validate_disc(game):
    files = {path.relative_to(game).as_posix().casefold(): path
             for path in game.rglob("*") if path.is_file()}
    if "default.xbe" not in files or not files["default.xbe"].stat().st_size:
        raise ValueError("missing or empty disc files: default.xbe")
    xbe = files["default.xbe"].read_bytes()
    target_id, _ = detect_xbe_target(xbe)
    required = REQUIRED_NTSC if target_id == "xbox-ntsc" else REQUIRED
    missing = [name for name in required if name.casefold() not in files
               or not files[name.casefold()].stat().st_size]
    if missing:
        raise ValueError(f"missing or empty disc files: {', '.join(missing)}")
    return files["default.xbe"], portal_symbols.symbols(xbe)["symbols"]


def import_iso(source, output, xdvdfs):
    game = output / "game"
    if source is None:
        return validate_disc(game)
    if not source.is_file():
        raise ValueError(f"ISO not found: {source}")
    if game.exists():
        raise ValueError(f"{game} already exists; omit the ISO to reuse it or choose another --output")

    print(f"Importing {source} (read-only)", flush=True)
    with tempfile.TemporaryDirectory(prefix="import-", dir=output) as temp:
        staging = Path(temp) / "game"
        staging.mkdir()
        if xdvdfs:
            run(xdvdfs, "unpack", source, staging)
        else:
            count = xdvdfs_unpack.unpack_iso(source, staging)
            print(f"Unpacked {count} disc files (built-in XDVDFS reader)", flush=True)
        xbe, symbols = validate_disc(staging)
        staging.rename(game)
        return game / xbe.relative_to(staging), symbols


def apply_patches(checkout, patches, external):
    ordered = sorted(patches)
    # If the final patch in the cumulative series is already applied in an
    # external checkout, earlier patches whose hunks were touched by later
    # patches are already present too.
    if external and ordered:
        last_applied = subprocess.run(
            ["git", "-C", str(checkout), "apply", "--reverse", "--check", str(ordered[-1])],
            capture_output=True,
        ).returncode == 0
        if last_applied:
            return
    superseded_hunks = {
        "recomp-toolkit-d3d8-texture-order.patch": "recomp-toolkit-pal-push-walk-lock.patch",
        "recomp-toolkit-pal-shadow-sampler.patch": "recomp-toolkit-pal-shadow-tap-border.patch",
        "recomp-toolkit-pal-texture-live-object.patch": "recomp-toolkit-zzzz-perf.patch",
        "recomp-toolkit-dsound-stream-format.patch": "recomp-toolkit-zzzzzzzzzzzz-perf-audio-tex-vtx.patch",
        "recomp-toolkit-zzzz-perf.patch": "recomp-toolkit-zzzzzzzzzzzz-perf-audio-tex-vtx.patch",
    }
    for patch in ordered:
        applied_forms = [patch]
        if follow_up := superseded_hunks.get(patch.name):
            applied_forms.append(patch.with_name(follow_up))
        already_applied = any(subprocess.run(
            ["git", "-C", str(checkout), "apply", "--reverse", "--check", str(form)],
            capture_output=True,
        ).returncode == 0 for form in applied_forms)
        if not already_applied:
            if external:
                raise ValueError(f"apply {patch.name} in {checkout}, or omit --toolkit")
            run("git", "-C", checkout, "apply", patch)


def prepare_toolkit(args, vulkan):
    kit = args.toolkit or args.output / "toolkit"
    if not args.toolkit:
        if not (kit / ".git").exists():
            run("git", "init", kit)
        has_head = subprocess.run(["git", "-C", str(kit), "rev-parse", "--verify", "HEAD"],
                                  capture_output=True).returncode == 0
        if not has_head:
            run("git", "-C", kit, "fetch", "--depth", "1", TOOLKIT_URL, TOOLKIT_REVISION)
            run("git", "-C", kit, "checkout", "--detach", "FETCH_HEAD")
    if git_value(kit, "rev-parse", "HEAD") != TOOLKIT_REVISION:
        raise ValueError(f"expected recomp toolkit revision {TOOLKIT_REVISION} in {kit}")
    if not args.toolkit:
        modules = ["libsamplerate"]
        if not args.scanner:
            modules.append("XbSymbolDatabase")
        if not args.system_sdl:
            modules.append("SDL")
        if vulkan:
            modules.extend(("Vulkan-Headers", "volk", "VulkanMemoryAllocator"))
        if modules:
            run("git", "-C", kit, "submodule", "update", "--init", "--depth", "1",
                *("third_party/" + module for module in modules))
        if vulkan and sys.platform.startswith("linux") and not os.getenv("VULKAN_SDK"):
            if not (kit / "third_party/dxc/include/dxc/dxcapi.h").is_file():
                run("bash", kit / "tools/linux/fetch_dxc.sh", cwd=kit)
    patches = ROOT / "patches"
    if not args.toolkit:
        # Refresh the previous spelling in installs with the language patch already applied.
        config = kit / "src/config/recomp_config.c"
        original = config.read_bytes()
        updated = original.replace(b"# Xbox language, applied on restart:", b"# Game language, applied on restart:")
        if updated != original:
            config.write_bytes(updated)
    apply_patches(kit, patches.glob("*.patch"), args.toolkit)
    if not args.system_sdl:
        apply_patches(kit / "third_party/SDL", (patches / "sdl").glob("*.patch"), args.toolkit)
    return kit


def configure(source, build, *options):
    flags = ["-G", "Ninja"] if shutil.which("ninja") else []
    run("cmake", "-S", source, "-B", build, *flags, "-DCMAKE_BUILD_TYPE=Release", *options)


def compile_target(build, target, jobs):
    run("cmake", "--build", build, "--config", "Release", "--target", target, "--parallel", jobs)


def symbol_scanner(args, kit):
    if args.scanner:
        return args.scanner
    build = args.output / "xbsdb"
    target = "XbSymbolDatabaseCLI"
    configure(kit / "third_party/XbSymbolDatabase", build)
    compile_target(build, target, args.jobs)
    return next(build.rglob(target + EXE))


def title_main_source(template, entry_va=ENTRY):
    main = template.read_text(encoding="utf-8")
    main = main.replace("YOUR_GAME_NAME", TITLE).replace("0x00000000  /* XBE entry point VA */",
                                                       f"0x{entry_va:08X}  /* XBE entry point VA */")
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
    main = main.replace('#include "xbox_watchpoint.h"',
                        '#include "xbox_watchpoint.h"\n#include "language.h"\n#include "first_run_setup.h"\n'
                        '#ifdef CITH_COOP_DIRECT_HOOKS\n#include "pal-hooks.h"\n#endif')
    main = main.replace('    setvbuf(stderr, NULL, _IONBF, 0);',
                        '    setvbuf(stderr, NULL, _IONBF, 0);\n'
                        '#ifdef CITH_COOP_DIRECT_HOOKS\n    pal_coop_install_hooks();\n#endif')
    main = main.replace("#ifdef _WIN32\n/* The windowed program", """static int choose_startup_language(void)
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
/* The windowed program""")
    # Select before the guest reads XC_LANGUAGE, on the process main thread.
    for entry in ("title_main", "host_main_posix"):
        main = main.replace(f"    return {entry}(",
                            f"    if (!choose_startup_language())\n        return 0;\n    return {entry}(")
    return main


def title_recomp_manual_source(template):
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
        raise ValueError("unexpected recomp_manual.c template: missing recomp_lookup_manual")
    return source.replace(target, replacement, 1)


def load_coop_module(filename):
    path = COOP_DIR / filename
    if not path.is_file():
        raise ValueError(f"Co-op module not found: {path}")
    if str(COOP_DIR) not in sys.path:
        sys.path.insert(0, str(COOP_DIR))
    spec = importlib.util.spec_from_file_location(path.stem.replace("-", "_"), path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def load_target_symbol_overrides(target_id):
    if target_id == "xbox-pal":
        return {}
    sym_path = ROOT / "targets" / f"symbols_{target_id.replace('-', '_')}.json"
    if not sym_path.is_file():
        raise ValueError(f"Target symbol table not found: {sym_path}")
    doc = json.loads(sym_path.read_text(encoding="utf-8"))
    return {name: row["va"] for name, row in doc["symbols"].items() if row.get("va") is not None}


def lift_title(args, kit, installed_xbe, portal, target_id="xbox-pal", entry_va=ENTRY):
    work = args.output / "lift"
    work.mkdir(exist_ok=True)
    xbe = work / "default.xbe"
    shutil.copyfile(installed_xbe, xbe)
    title = args.output / "title"
    template = kit / "templates/new-game"
    (title / "src").mkdir(parents=True, exist_ok=True)
    (title / "src/main.c").write_text(title_main_source(template / "src/main.c", entry_va), encoding="utf-8")
    (title / "src/recomp_manual.c").write_text(
        title_recomp_manual_source(template / "src/recomp_manual.c"), encoding="utf-8"
    )
    cmake = (template / "CMakeLists.txt").read_text(encoding="utf-8")
    (title / "CMakeLists.txt").write_text(cmake.replace("your_game_recomp", "cat-eu_recomp"),
                                          encoding="utf-8")

    overrides = load_target_symbol_overrides(target_id)
    extra = work / "extra_symbols.json"
    symbols = work / "default_xdk_symbols.json"
    extra_entries = [dict(s, library="CITH") for s in portal] + [
        {"name": "XMVPlayback" + name, "address": overrides.get("XMVPlayback" + name, address), "kind": "function",
         "library": "XMV", "stack_bytes": 4 * arguments}
        for name, address, arguments in XMV
    ] + [
        {"name": name, "address": overrides.get(name, address), "kind": "function",
         "library": library, "stack_bytes": 4 * arguments}
        for library, rows in (("DSOUND", DSOUND), ("CITH", MENU))
        for name, address, arguments in rows
    ] + [
        {"name": name, "address": overrides.get(name, address), "kind": "variable", "library": "CITH"}
        for name, address in MENU_STATE
    ]
    coop_impls = ()
    if not getattr(args, "no_coop", False):
        manifest = load_coop_module("coop_manifest.py")
        existing = {row["name"] for row in extra_entries}
        extra_entries.extend(manifest.extra_symbols(existing, addr_overrides=overrides))
        coop_impls = manifest.direct_hle_impl_paths()
    extra.write_text(json.dumps({"symbols": extra_entries}, indent=2), encoding="utf-8")

    def python(module, *params):
        run(sys.executable, "-m", module, *params, cwd=kit)

    python("tools.xdk_symbols", xbe, "--cli", symbol_scanner(args, kit), "--extra", extra, "--out", symbols)
    analysis = work / "default_analysis.json"
    disasm, func_id, recomp = (work / name for name in ("disasm", "func_id", "recomp"))
    python("tools.xbe_parser", xbe, "--json", analysis)
    python("tools.disasm", xbe, "--analysis-json", analysis, "-o", disasm)
    python("tools.func_id", xbe, "--functions", disasm / "functions.json", "--strings", disasm / "strings.json",
           "--xrefs", disasm / "xrefs.json", "-o", func_id)
    python("tools.recomp", xbe, "--all", "--split-cost", 14000, "--jobs", args.jobs,
           "--disasm-dir", disasm, "--func-id-dir", func_id, "-o", recomp,
           "--icall-sites", recomp / "icall_sites.json", "--gen-dir", title / "src/recomp/gen",
           "--exclude-manual", title / "src/recomp_manual.c", "--hle-symbols", symbols,
           "--hle-impl", kit / "src/hle",
           *(part for name in TITLE_HOOKS for part in ("--hle-impl", ROOT / name)),
           *(part for impl in coop_impls for part in ("--hle-impl", impl)))
    print(f"Symbol catalog: {symbol_catalog.write_catalog(work)}")
    return title


def build(args):
    args.output.mkdir(parents=True, exist_ok=True)

    # Auto-detect PS2 PAL/NTSC retail ISO or already-extracted PS2 directory.
    ps2_info = (
        ps2_iso.detect_ps2_iso(args.iso)
        if args.iso is not None
        else ps2_iso.detect_ps2_dir(args.output / "game")
    )
    if ps2_info is not None:
        print(f"Detected guest target: {ps2_info.target_id} ({ps2_info.serial}, MIPS R5900)", flush=True)
        ps2_iso.build_ps2_project(
            args.iso,
            args.output,
            ROOT,
            ps2recomp_src=getattr(args, "ps2recomp_src", None),
            ps2recomp_build=getattr(args, "ps2recomp_build", None),
            jobs=args.jobs,
        )
        return

    # Keep Capstone in the same interpreter as the toolkit's Python stages.
    import capstone  # noqa: F401

    installed_xbe, portal = import_iso(args.iso, args.output, args.xdvdfs)
    target_id, entry_va = detect_xbe_target(installed_xbe.read_bytes())
    print(f"Detected guest target: {target_id} (entry 0x{entry_va:08X})", flush=True)
    vulkan = os.name != "nt" and not args.headless
    kit = prepare_toolkit(args, vulkan)
    title = lift_title(args, kit, installed_xbe, portal, target_id=target_id, entry_va=entry_va)
    ffmpeg = args.ffmpeg
    if ffmpeg is None:
        if sys.platform.startswith("linux"):
            ffmpeg = Path("/usr")
        elif sys.platform == "darwin" and shutil.which("brew"):
            ffmpeg = Path(subprocess.check_output(["brew", "--prefix", "ffmpeg"], text=True).strip())
    if not args.headless and os.name != "nt":
        if ffmpeg is None:
            raise ValueError("pass --ffmpeg with the directory containing include/libavcodec/avcodec.h")
        if not (ffmpeg / "include/libavcodec/avcodec.h").is_file():
            raise ValueError(f"FFmpeg development headers not found at {ffmpeg}; pass --ffmpeg")

    options = ["-UXBOXRECOMP_DXC_INCLUDE", f"-DCITH_TOOLKIT_DIR={kit}", f"-DCITH_PAL_TITLE={title}",
               f"-DCITH_TARGET={target_id}",
               f"-DXBOXRECOMP_VULKAN={'ON' if vulkan else 'OFF'}",
               f"-DXBOXRECOMP_EXTERNAL_SDL={'ON' if args.system_sdl else 'OFF'}",
               f"-DRECOMP_ABI_CHECK={'ON' if args.abi_check else 'OFF'}"]
    if ffmpeg:
        options.append(f"-DXBOXRECOMP_FFMPEG_DIR={ffmpeg}")
    build_dir = args.output / ("headless" if args.headless else "native")
    configure(ROOT, build_dir, *options)
    compile_target(build_dir, "cat-eu_recomp", args.jobs)
    print(f"Native program: {build_dir / 'bin' / ('cat-eu_recomp' + EXE)}")
    if not args.headless and not getattr(args, "no_install", False):
        if sys.platform == "darwin":
            bundle_macos(args)
        elif sys.platform.startswith("linux"):
            try:
                install_desktop(args)
            except OSError as exc:
                print(f"Note: could not install Linux desktop shortcut: {exc}", file=sys.stderr)
        elif os.name == "nt":
            try:
                install_windows_shortcuts(args)
            except OSError as exc:
                print(f"Note: could not install Windows shortcuts: {exc}", file=sys.stderr)


def play(args):
    ps2_binary = args.output / "build" / ("cith-ps2" + EXE)
    ps2_info = ps2_iso.detect_ps2_dir(args.output / "game")
    if ps2_info is not None and ps2_binary.is_file():
        return subprocess.call([str(ps2_binary)], cwd=args.output)

    mode = "headless" if args.headless else "native"
    binary = args.output / mode / "bin" / ("cat-eu_recomp" + EXE)
    if sys.platform == "darwin" and not args.headless:
        bundled = args.output / f"{TITLE}.app" / "Contents" / "MacOS" / "cat-eu_recomp"
        if bundled.is_file():
            binary = bundled
    game, hdd, saves = (args.output / name for name in ("game", "hdd", "saves"))
    if not (game.is_dir() and binary.is_file()):
        raise ValueError(f"build the ISO first; missing game directory or program at {binary}")
    hdd.mkdir(exist_ok=True)
    saves.mkdir(exist_ok=True)
    bindings = args.output / "input_bindings.json"
    if not bindings.is_file():
        shutil.copyfile(ROOT / "input_bindings.json", bindings)
    extra_env = {}
    if args.headless:
        extra_env["RECOMP_LANGUAGE_PROMPT"] = "0"
    if args.fullscreen is not None:
        extra_env["RECOMP_FULLSCREEN"] = "1" if args.fullscreen else "0"
    if args.resolution_scale is not None:
        extra_env["RECOMP_RES_SCALE"] = str(args.resolution_scale)
    if args.aspect_ratio is not None:
        extra_env["RECOMP_WIDESCREEN"] = "1" if args.aspect_ratio == "16:9" else "0"
    env = dict(os.environ, RECOMP_GAME_DIR=str(game), RECOMP_HDD_DIR=str(hdd), RECOMP_SAVE_DIR=str(saves), **extra_env)
    return subprocess.call([str(binary)], cwd=args.output, env=env)


def bundle_macos(args):
    if sys.platform != "darwin":
        raise ValueError("bundle-macos is only available on macOS")
    binary = args.output / "native" / "bin" / "cat-eu_recomp"
    maker = args.output / "toolkit" / "scripts" / "make_macos_app.py"
    if not binary.is_file() or not maker.is_file():
        raise ValueError(f"build the native game first; missing {binary} or {maker}")
    run(sys.executable, maker, binary, "--out", args.output)
    app = args.output / f"{TITLE}.app"
    print(f"macOS app bundle: {app}")
    # Auto-install into ~/Applications so Spotlight, Launchpad, and Dock find the game immediately,
    # and link it into the project root beside Play Cat in the Hat.command for one-click access.
    user_apps = Path.home() / "Applications"
    installed_app = user_apps / f"{TITLE}.app"
    try:
        user_apps.mkdir(parents=True, exist_ok=True)
        if installed_app.exists() or installed_app.is_symlink():
            if installed_app.is_symlink() or installed_app.is_file():
                installed_app.unlink()
            else:
                shutil.rmtree(installed_app)
        run("/usr/bin/ditto", app, installed_app)
        run("/usr/bin/codesign", "--verify", "--strict", installed_app)
        print(f"Installed macOS app: {installed_app}")
        root_link = ROOT.parent / f"{TITLE}.app"
        if root_link.resolve() != installed_app.resolve():
            if root_link.is_symlink():
                root_link.unlink()
            if not root_link.exists():
                root_link.symlink_to(installed_app)
                print(f"Launch shortcut: {root_link}")
    except (OSError, subprocess.CalledProcessError) as exc:
        print(f"Note: built {app}, could not copy to {installed_app}: {exc}", file=sys.stderr)


def install_windows_shortcuts(args):
    if os.name != "nt":
        raise ValueError("install-windows-shortcuts is only available on Windows")
    bin_path = args.output / "native" / "bin" / "cat-eu_recomp.exe"
    if not bin_path.is_file():
        raise ValueError(f"build the native game first; no program at {bin_path}")
    destinations = []
    appdata = os.environ.get("APPDATA")
    if appdata:
        destinations.append(Path(appdata) / "Microsoft" / "Windows" / "Start Menu" / "Programs" / f"{TITLE}.lnk")
    desktop = Path.home() / "Desktop"
    if desktop.is_dir():
        destinations.append(desktop / f"{TITLE}.lnk")
    for shortcut in destinations:
        shortcut.parent.mkdir(parents=True, exist_ok=True)
        ps = (
            "$ws = New-Object -ComObject WScript.Shell; "
            f"$sc = $ws.CreateShortcut('{str(shortcut).replace(chr(39), chr(39)*2)}'); "
            f"$sc.TargetPath = '{str(bin_path).replace(chr(39), chr(39)*2)}'; "
            f"$sc.WorkingDirectory = '{str(args.output).replace(chr(39), chr(39)*2)}'; "
            f"$sc.IconLocation = '{str(bin_path).replace(chr(39), chr(39)*2)},0'; "
            "$sc.Save()"
        )
        subprocess.run(["powershell", "-NoProfile", "-Command", ps], check=False, capture_output=True)
        if shortcut.is_file():
            print(f"Windows shortcut: {shortcut}")


def install_desktop(args):
    bin_dir = args.output / "native" / "bin"
    if not (bin_dir / "cat-eu_recomp").is_file():
        raise ValueError(f"build the native game first; no program in {bin_dir}")
    desktop = Path(os.getenv("XDG_DATA_HOME") or Path.home() / ".local/share") / "applications"
    desktop.mkdir(parents=True, exist_ok=True)
    shortcut = desktop / "org.cith.Recomp.desktop"
    icon = bin_dir / "cathut.png"

    def exec_arg(value):
        # Exec quoting is applied after desktop-entry string escapes.
        value = str(value).replace("\\", "\\\\").replace("%", "%%")
        for char in '"`$':
            value = value.replace(char, "\\" + char)
        return '"' + value.replace("\\", "\\\\") + '"'

    command = " ".join(map(exec_arg, (sys.executable, ROOT / "build.py", "--output", args.output, "run")))
    icon_value = str(icon).replace("\\", "\\\\") if icon.is_file() else "applications-games"
    shortcut.write_text(f"[Desktop Entry]\nType=Application\nName={TITLE}\nExec={command}\n"
                        f"Icon={icon_value}\nStartupWMClass=org.cith.Recomp\nCategories=Game;\n",
                        encoding="utf-8")
    print(f"Desktop shortcut: {shortcut}")


def path(value):
    return Path(value).expanduser().resolve()


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=path, default=ROOT / "out", help="private import and build directory")
    commands = parser.add_subparsers(dest="command", required=True)
    builder = commands.add_parser("build", help="optionally import an ISO, then compile it locally")
    builder.add_argument("iso", nargs="?", type=path, help="original Xbox (PAL/NTSC) or PS2 (PAL/NTSC) disc image; omit to rebuild an import")
    builder.add_argument("--toolkit", type=path, help="use a prepared pinned Xbox toolkit checkout instead of fetching")
    builder.add_argument("--ps2recomp-src", type=path, help="use a prepared pinned PS2Recomp source checkout")
    builder.add_argument("--ps2recomp-build", type=path, help="use a prepared PS2Recomp build directory")
    builder.add_argument("--scanner", type=path, help="use an existing XbSymbolDatabaseCLI")
    builder.add_argument("--xdvdfs", default=None, help="optional external xdvdfs CLI (built-in pure-Python reader used by default)")
    builder.add_argument("--ffmpeg", type=path, help="FFmpeg dev prefix (Linux default: /usr)")
    builder.add_argument("--system-sdl", action="store_true", help="use installed SDL3 instead of building it")
    builder.add_argument("--abi-check", action="store_true", help="diagnose lifted x86 call conventions")
    builder.add_argument("--no-install", action="store_true", help="skip auto-deploying .app bundle / OS launch shortcuts")
    builder.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    player = commands.add_parser("run", help="run the local program, with no ISO or disc required")
    window = player.add_mutually_exclusive_group()
    window.add_argument("--windowed", dest="fullscreen", action="store_false", default=None,
                        help="start in a resizable window")
    window.add_argument("--fullscreen", action="store_true", default=None,
                        help="fill the desktop without changing display mode (Alt+Enter toggles)")
    player.add_argument("--resolution-scale", type=int, choices=range(1, 9), metavar="1..8",
                        help="multiply the internal scene resolution, not the window size")
    player.add_argument("--aspect-ratio", choices=("4:3", "16:9"),
                        help="choose the gameplay aspect ratio")
    if sys.platform.startswith("linux"):
        commands.add_parser("install-desktop", help="add this build to your desktop's applications menu")
    if sys.platform == "darwin":
        commands.add_parser("bundle-macos", help="create a double-clickable macOS .app bundle with Co-op enabled")
    for command in (builder, player):
        command.add_argument("--headless", action="store_true", help="select the Linux diagnostics-only build")
    args = parser.parse_args(argv)
    if args.command == "build" and args.jobs < 1:
        builder.error("--jobs must be positive")
    if args.command == "run" and args.headless and any(
        value is not None for value in (args.fullscreen, args.resolution_scale, args.aspect_ratio)
    ):
        player.error("display options are not available with --headless")
    try:
        return {"build": build, "run": play, "install-desktop": install_desktop,
                "bundle-macos": bundle_macos}[args.command](args)
    except (OSError, ValueError, struct.error, subprocess.CalledProcessError, StopIteration) as error:
        parser.exit(1, f"{TITLE} Recomp: {error}\n")
    except ModuleNotFoundError as error:
        if error.name != "capstone":
            raise
        parser.exit(1, f"{TITLE} Recomp: install Capstone with python -m pip install capstone\n")


if __name__ == "__main__":
    sys.exit(main())
