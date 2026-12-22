# The Cat in the Hat Recomp

Native desktop recomp for *The Cat in the Hat* (2003), supporting retail Xbox PAL/NTSC (via DirectXbox-Recomp) and PS2 PAL (via PS2Recomp) disc images. No game executable, assets, or generated game code are included.

## Source layout

- `build.py` — Imports an Xbox PAL/NTSC disc image, applies `patches/recomp-toolkit-*.patch` to the pinned DirectXbox-Recomp checkout, lifts the x86 code, and builds the native binary with embedded co-op.
- `ps2/` — PS2 host bridge, OpenGL GS renderer, FMV decoder, settings, and co-op integration (see `patches/ps2/README.md` for the pinned PS2Recomp patch).
- `shared/` — Shared menu core and localization tables used across targets.
- `targets/` — Target detection, symbol tables, address maps, and PS2 SNR1 / VU1 AOT generators.
- `builder/` — Standalone self-contained Setup builders and packagers (`build_ps2_kit.py`, `build_ffmpeg_static.py`, `build_raylib_macos.py`, `cith_local_build.py`, `cith_ps2_build.py`, `package_builder_release.py`).
- `installer_main.c` — Zero-dependency SDL3 drag-and-drop Setup GUI.

## Building an Xbox target directly

Install Python 3.10+ with Capstone, Git, CMake 3.20+, a C/C++ toolchain (Ninja recommended), FFmpeg dev libraries, and optionally [xdvdfs](https://github.com/antangelo/xdvdfs) (a built-in reader is included as fallback).

```sh
python3 -m pip install capstone
python3 build.py build '../Cat in the Hat - Xbox.iso'
python3 build.py run
```

Saves and the virtual HDD live under `out/hdd` and `out/saves`, separate from the extracted `out/game` directory. Use `--output /path/to/dir` before the subcommand to keep a separate install.

| Host | Renderer and prerequisites |
| --- | --- |
| Linux x86-64 | Vulkan driver, SDL3 build deps, FFmpeg dev libraries (`--ffmpeg PREFIX` if not under `/usr`). DXC is fetched automatically unless `VULKAN_SDK` is set. |
| Windows x64 | Visual Studio 2022 Desktop C++ and Windows SDK; D3D11; pass `--ffmpeg PREFIX` pointing to a shared FFmpeg build. |
| macOS arm64 | Apple Clang, LunarG Vulkan SDK (`VULKAN_SDK` with MoltenVK + DXC), and Homebrew FFmpeg or `--ffmpeg PREFIX`. |

Useful runtime flags:

```sh
python3 build.py run --fullscreen --aspect-ratio 16:9 --resolution-scale 3
```

Most settings (Display aspect ratio & render resolution, Controls, Language) are also available in-game under **Options**. Keyboard defaults can be edited in `out/input_bindings.json`. On Linux, `python3 build.py install-desktop` adds a desktop entry.

## Packaging the standalone Setup

The scripts in `builder/` assemble the copyright-free Setup archive (portable Zig + Python + Capstone + prebuilt runtime libraries + optional PS2 kit) so end users can drag-and-drop their own disc without installing any compiler or Python:

- `builder/build_ffmpeg_static.py` — Minimal static FFmpeg (MPEG-2 video decoder only) for PS2 FMV playback.
- `builder/build_ps2_kit.py` — Prebuilt PS2Recomp runtime kit (`ps2_recomp`, `libps2_runtime.a`, `libps2_iop.a`, raylib, FFmpeg).
- `builder/package_builder_release.py` — Assembles and copyright-audits the final Setup archive for `linux-x64`, `windows-x64`, or `macos-arm64`.

## Tests

The Python unit tests do not require a disc image:

```sh
python3 -m unittest discover -s tests -v
```

To build and run the C unit test fixtures against a patched DirectXbox-Recomp checkout:

```sh
cmake -S . -B out/test -DCITH_TOOLKIT_DIR=/path/to/toolkit
cmake --build out/test
ctest --test-dir out/test --output-on-failure
```

To probe portal symbols from a PAL disc image without unpacking the full game:

```sh
python3 portal_symbols.py '../Cat in the Hat - Xbox.iso' --output out/portal-symbols.json
```
