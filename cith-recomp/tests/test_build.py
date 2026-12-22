import contextlib
import io
import os
from pathlib import Path
import struct
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import build


def write_disc(root, title=build.TITLE_ID, missing=None):
    for name in build.REQUIRED:
        if name != missing:
            file = root / name
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_bytes(b"data")
    xbe = bytearray(0x208)
    xbe[:4] = b"XBEH"
    struct.pack_into("<I", xbe, 0x104, 0x10000)
    struct.pack_into("<I", xbe, 0x118, 0x10200 - 8)
    struct.pack_into("<I", xbe, 0x128, build.ENTRY ^ 0xA8FC57AB)
    struct.pack_into("<I", xbe, 0x200, title)
    (root / "default.xbe").write_bytes(xbe)


class ImportTest(unittest.TestCase):
    def test_title_template_uses_game_branding_and_keeps_guest_api(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            template = Path(temp_dir) / "main.c"
            template.write_text(
                'host_error_box("Recomp", "Failed to initialize Xbox memory layout.");\n'
                'printf("Xbox memory mapped. Offset: %p\\n", offset);\n'
                'fprintf(stderr, "Xbox VA of fault: %p\\n", address);\n'
                'xbox_kernel_init();\n'
                'puts("YOUR_GAME_NAME");\n', encoding="utf-8"
            )
            source = build.title_main_source(template)
        self.assertIn('host_error_box("The Cat in the Hat", "Failed to initialize game memory layout.")', source)
        self.assertIn('"Game memory mapped. Offset: %p\\n"', source)
        self.assertIn('"Guest address of fault: %p\\n"', source)
        self.assertIn('puts("The Cat in the Hat")', source)
        self.assertIn('xbox_kernel_init()', source)

    def test_publishes_only_valid_import_and_reopens_without_iso(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            iso = root / "original.iso"
            iso.write_bytes(b"untouched source")

            def unpack(xdvdfs, command, source, destination):
                self.assertEqual((xdvdfs, command, source), ("xdvdfs", "unpack", iso))
                write_disc(destination)

            with patch.object(build, "run", unpack), patch.object(
                build.portal_symbols, "symbols", return_value={"symbols": []}
            ):
                xbe, _ = build.import_iso(iso, root, "xdvdfs")
                self.assertEqual(xbe, root / "game/default.xbe")
                self.assertEqual(iso.read_bytes(), b"untouched source")
                iso.unlink()
                self.assertEqual(build.import_iso(None, root, "xdvdfs")[0], xbe)

    def test_missing_required_asset_or_unsupported_title_leaves_no_install(self):
        for expected, params in [("water.xvu", {"missing": "shaders/water.xvu"}),
                                 ("CatFESpeech.xwb", {"missing": "data/Speech/CatFESpeech.xwb"}),
                                 ("retail Xbox PAL or NTSC disc", {"title": 0x56550000})]:
            with tempfile.TemporaryDirectory() as temp_dir, self.subTest(expected):
                root = Path(temp_dir)
                iso = root / "original.iso"
                iso.touch()
                with patch.object(build, "run", lambda *cmd: write_disc(cmd[-1], **params)):
                    with self.assertRaisesRegex(ValueError, expected):
                        build.import_iso(iso, root, "xdvdfs")
                self.assertEqual(list(root.iterdir()), [iso])

    def test_accepts_retail_ntsc_disc(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            for name in build.REQUIRED_NTSC:
                f = root / name
                f.parent.mkdir(parents=True, exist_ok=True)
                f.write_bytes(b"data")
            xbe = bytearray(0x208)
            xbe[:4] = b"XBEH"
            struct.pack_into("<I", xbe, 0x104, 0x10000)
            struct.pack_into("<I", xbe, 0x118, 0x10200 - 8)
            struct.pack_into("<I", xbe, 0x128, build.NTSC_ENTRY ^ 0xA8FC57AB)
            struct.pack_into("<I", xbe, 0x200, build.TITLE_ID)
            (root / "default.xbe").write_bytes(xbe)
            with patch.object(build.portal_symbols, "symbols", return_value={"symbols": []}):
                xbe_path, _ = build.validate_disc(root)
            self.assertEqual(xbe_path, root / "default.xbe")
            target_id, entry = build.detect_xbe_target(xbe)
            self.assertEqual((target_id, entry), ("xbox-ntsc", build.NTSC_ENTRY))

    def test_launcher_uses_installed_media_and_separate_hdd(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir).resolve()
            (root / "game").mkdir()
            binary = root / "native/bin" / ("cat-eu_recomp" + build.EXE)
            binary.parent.mkdir(parents=True)
            binary.touch()
            with patch.dict(os.environ, {"RECOMP_GAME_DIR": "not the source"}):
                with patch.object(build.subprocess, "call", return_value=7) as invoke:
                    self.assertEqual(build.main(["--output", str(root), "run"]), 7)
            self.assertEqual(invoke.call_args.args, ([str(binary)],))
            env = invoke.call_args.kwargs["env"]
            self.assertEqual(Path(env["RECOMP_GAME_DIR"]), root / "game")
            self.assertTrue(Path(env["RECOMP_HDD_DIR"]).is_dir())
            self.assertEqual(Path(env["RECOMP_SAVE_DIR"]), root / "saves")
            self.assertTrue((root / "saves").is_dir())
            self.assertTrue((root / "input_bindings.json").is_file())

    def test_explicit_display_options_override_launcher_environment(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            (root / "game").mkdir()
            binary = root / "native/bin" / ("cat-eu_recomp" + build.EXE)
            binary.parent.mkdir(parents=True)
            binary.touch()

            inherited = {"RECOMP_FULLSCREEN": "0", "RECOMP_RES_SCALE": "3", "RECOMP_WIDESCREEN": "1"}
            for flags, fullscreen, scale, widescreen in (
                ([], "0", "3", "1"),
                (["--fullscreen", "--resolution-scale", "2", "--aspect-ratio", "4:3"], "1", "2", "0"),
            ):
                with self.subTest(flags=flags), patch.dict(os.environ, inherited), patch.object(
                    build.subprocess, "call", return_value=0
                ) as invoke:
                    self.assertEqual(build.main(["--output", str(root), "run", *flags]), 0)
                    env = invoke.call_args.kwargs["env"]
                    self.assertEqual(env["RECOMP_FULLSCREEN"], fullscreen)
                    self.assertEqual(env["RECOMP_RES_SCALE"], scale)
                    self.assertEqual(env["RECOMP_WIDESCREEN"], widescreen)

            with patch.dict(os.environ, {"RECOMP_FULLSCREEN": "1"}), patch.object(
                build.subprocess, "call", return_value=0
            ) as invoke:
                build.main(["--output", str(root), "run", "--windowed"])
                self.assertEqual(invoke.call_args.kwargs["env"]["RECOMP_FULLSCREEN"], "0")
                self.assertEqual(os.environ["RECOMP_FULLSCREEN"], "1")

    def test_headless_launch_skips_the_language_screen(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            (root / "game").mkdir()
            binary = root / "headless/bin" / ("cat-eu_recomp" + build.EXE)
            binary.parent.mkdir(parents=True)
            binary.touch()
            with patch.dict(os.environ, {"RECOMP_LANGUAGE": "de"}), patch.object(
                build.subprocess, "call", return_value=0
            ) as invoke:
                self.assertEqual(build.main(["--output", str(root), "run", "--headless"]), 0)
            self.assertEqual(invoke.call_args.kwargs["env"]["RECOMP_LANGUAGE_PROMPT"], "0")
            self.assertEqual(invoke.call_args.kwargs["env"]["RECOMP_LANGUAGE"], "de")

    @unittest.skipUnless(build.sys.platform.startswith("linux"), "Linux desktop entry")
    def test_desktop_shortcut_uses_the_selected_build_and_local_icon(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            data = Path(temp_dir) / "desktop data"
            output = Path(temp_dir) / "local build"
            bin_dir = output / "native/bin"
            bin_dir.mkdir(parents=True)
            (bin_dir / "cat-eu_recomp").touch()
            icon = bin_dir / "cathut.png"
            icon.touch()
            with patch.dict(os.environ, {"XDG_DATA_HOME": str(data)}), contextlib.redirect_stdout(io.StringIO()):
                build.main(["--output", str(output), "install-desktop"])
            entry = (data / "applications/org.cith.Recomp.desktop").read_text(encoding="utf-8")
            self.assertIn(f'"--output" "{output}" "run"\n', entry)
            self.assertIn(f"Icon={icon}\n", entry)
            self.assertIn("StartupWMClass=org.cith.Recomp\n", entry)

    def test_invalid_display_options_fail_before_launch(self):
        for flags, message in ((["--resolution-scale", "0"], "invalid choice"),
                               (["--resolution-scale", "9"], "invalid choice"),
                               (["--resolution-scale", "1.5"], "invalid int value"),
                               (["--windowed", "--fullscreen"], "not allowed"),
                               (["--aspect-ratio", "21:9"], "invalid choice"),
                               (["--headless", "--windowed"], "not available with --headless"),
                               (["--headless", "--aspect-ratio", "16:9"], "not available with --headless"),
                               (["--headless", "--resolution-scale", "2"], "not available with --headless")):
            with self.subTest(flags=flags), patch.object(build, "play") as play, contextlib.redirect_stderr(io.StringIO()) as err:
                with self.assertRaises(SystemExit) as exit_:
                    build.main(["run", *flags])
                self.assertEqual(exit_.exception.code, 2)
                self.assertIn(message, err.getvalue())
                play.assert_not_called()

    def test_prepare_toolkit_patches_bundled_sdl_only(self):
        toolkit = Path("prepared-toolkit")
        for system_sdl in (False, True):
            args = SimpleNamespace(toolkit=toolkit, system_sdl=system_sdl)
            with self.subTest(system_sdl=system_sdl), patch.object(
                build, "git_value", return_value=build.TOOLKIT_REVISION
            ), patch.object(build, "apply_patches") as apply:
                self.assertEqual(build.prepare_toolkit(args, vulkan=False), toolkit)
                checkouts = [call.args[0] for call in apply.call_args_list]
                self.assertEqual(checkouts, [toolkit] if system_sdl else [toolkit, toolkit / "third_party/SDL"])


if __name__ == "__main__":
    unittest.main()
