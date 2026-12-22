#!/usr/bin/env python3
"""The Cat in the Hat — Cross-Platform Bring-Your-Own-ISO Builder & Launcher.

Drag and drop your retail disc image (Xbox PAL/NTSC or PS2 PAL) onto the OS
launcher script (or select it in this window) to natively recompile the game
with built-in 8-player LAN and optional online Co-op for Linux, macOS (Apple
Silicon / MoltenVK), or Windows (D3D11).

- Selecting "Start Game" in the title menu runs untouched Singleplayer (Co-op inactive).
- Selecting "Multiplayer" opens Host, Server Browser, Join via Room Code / IP, and Edit Profile.
"""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import queue
import re
import shutil
import subprocess
import sys
import threading

ROOT = Path(__file__).resolve().parent
RECOMP_DIR = ROOT / "cith-recomp"
COOP_DIR = ROOT / "coop"
DEFAULT_OUTPUT = RECOMP_DIR / "out"
EXE = ".exe" if os.name == "nt" else ""
TITLE = "The Cat in the Hat"


def config_path(output: Path) -> Path:
    return output / "launcher_settings.json"


def load_settings(output: Path) -> dict:
    path = config_path(output)
    if path.is_file():
        try:
            return json.loads(path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            pass
    return {
        "fullscreen": False,
        "aspect_ratio": "16:9",
        "resolution_scale": 2,
        "ffmpeg": "",
    }


def save_settings(output: Path, settings: dict) -> None:
    output.mkdir(parents=True, exist_ok=True)
    config_path(output).write_text(json.dumps(settings, indent=2), encoding="utf-8")


def built_binary(output: Path) -> Path:
    if sys.platform == "darwin":
        bundled = output / f"{TITLE}.app" / "Contents" / "MacOS" / "cat-eu_recomp"
        if bundled.is_file():
            return bundled
    return output / "native" / "bin" / ("cat-eu_recomp" + EXE)


def is_built(output: Path) -> bool:
    return (output / "game" / "default.xbe").is_file() and built_binary(output).is_file()


def find_macos_vulkan_sdk() -> str | None:
    if os.environ.get("VULKAN_SDK"):
        return os.environ["VULKAN_SDK"]
    candidates = sorted((Path.home() / "VulkanSDK").glob("*/macOS"), reverse=True)
    candidates.append(Path("/usr/local"))
    for cand in candidates:
        if (cand / "lib" / "libMoltenVK.dylib").is_file() and (cand / "lib" / "libdxcompiler.dylib").is_file():
            return str(cand)
    return None


def find_ffmpeg_prefix(configured: str = "") -> str | None:
    if configured and (Path(configured) / "include" / "libavcodec" / "avcodec.h").is_file():
        return configured
    if sys.platform.startswith("linux"):
        if Path("/usr/include/libavcodec/avcodec.h").is_file():
            return "/usr"
    elif sys.platform == "darwin":
        brew = shutil.which("brew")
        if brew:
            try:
                prefix = subprocess.check_output([brew, "--prefix", "ffmpeg"], text=True).strip()
                if (Path(prefix) / "include" / "libavcodec" / "avcodec.h").is_file():
                    return prefix
            except subprocess.CalledProcessError:
                pass
    elif os.name == "nt":
        for guess in (
            Path("C:/ffmpeg"),
            Path("C:/tools/ffmpeg"),
            Path.home() / "ffmpeg",
            ROOT / "ffmpeg",
        ):
            if (guess / "include" / "libavcodec" / "avcodec.h").is_file():
                return str(guess)
    return None


def check_prerequisites(ffmpeg_override: str = "") -> list[str]:
    missing = []
    if not shutil.which("git"):
        missing.append("Git is required (install git and ensure it is on PATH).")
    if not shutil.which("cmake"):
        missing.append("CMake 3.20+ is required (install cmake and ensure it is on PATH).")
    if sys.platform == "darwin":
        if not shutil.which("clang"):
            missing.append("Xcode Command Line Tools are required (run: xcode-select --install).")
        if not find_macos_vulkan_sdk():
            missing.append("LunarG Vulkan SDK for macOS is required (https://vulkan.lunarg.com/sdk/home#mac).")
        if not find_ffmpeg_prefix(ffmpeg_override):
            missing.append("FFmpeg is required (run: brew install ffmpeg).")
    elif sys.platform.startswith("linux"):
        if not (shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")):
            missing.append("A C/C++ compiler (clang or gcc) is required.")
        if not find_ffmpeg_prefix(ffmpeg_override):
            missing.append("FFmpeg development headers are required (e.g. libavcodec-dev / ffmpeg).")
    return missing


def ensure_capstone_python(output: Path, log) -> Path:
    """Return a Python executable that has Capstone installed, bootstrapping a local venv if needed."""
    def has_capstone(py: Path) -> bool:
        try:
            r = subprocess.run([str(py), "-c", "import capstone"], capture_output=True)
            return r.returncode == 0
        except OSError:
            return False

    current = Path(sys.executable)
    if has_capstone(current):
        return current

    venv_dir = output / ".venv"
    venv_py = venv_dir / ("Scripts/python.exe" if os.name == "nt" else "bin/python3")
    if venv_py.is_file() and has_capstone(venv_py):
        return venv_py

    log("Setting up private Python environment with Capstone...")
    output.mkdir(parents=True, exist_ok=True)
    uv = shutil.which("uv")
    if not venv_py.is_file():
        if uv:
            subprocess.run([uv, "venv", str(venv_dir)], check=True)
        else:
            subprocess.run([str(current), "-m", "venv", str(venv_dir)], check=True)
    if uv:
        subprocess.run([uv, "pip", "install", "--python", str(venv_py), "capstone"], check=True)
    else:
        subprocess.run([str(venv_py), "-m", "pip", "install", "--upgrade", "capstone"], check=True)
    if not has_capstone(venv_py):
        raise RuntimeError("Failed to install Capstone into local Python environment.")
    return venv_py


def run_build(
    iso_path: Path | None,
    output: Path,
    *,
    ffmpeg: str = "",
    on_log=None,
    on_progress=None,
) -> None:
    log = on_log or (lambda line: print(line, flush=True))
    progress = on_progress or (lambda pct, label: None)

    missing = check_prerequisites(ffmpeg)
    if missing:
        raise RuntimeError("Missing build prerequisites:\n- " + "\n- ".join(missing))

    progress(5, "Checking Python & Capstone...")
    py = ensure_capstone_python(output, log)

    env = dict(os.environ)
    if sys.platform == "darwin":
        sdk = find_macos_vulkan_sdk()
        if sdk:
            env["VULKAN_SDK"] = sdk
        env["PATH"] = "/opt/homebrew/bin:/usr/local/bin:" + env.get("PATH", "")

    cmd = [str(py), str(RECOMP_DIR / "build.py"), "--output", str(output), "build"]
    if iso_path is not None and not (output / "game" / "default.xbe").is_file():
        cmd.append(str(iso_path))
    ff = find_ffmpeg_prefix(ffmpeg)
    if ff:
        cmd.extend(["--ffmpeg", ff])
    jobs = max(1, os.cpu_count() or 2)
    cmd.extend(["--jobs", str(jobs)])

    log("Running: " + " ".join(cmd))
    progress(10, "Importing ISO & preparing toolkit...")

    proc = subprocess.Popen(
        cmd,
        cwd=str(RECOMP_DIR),
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        bufsize=1,
    )
    assert proc.stdout is not None
    ninja_re = re.compile(r"^\[(\d+)/(\d+)\]")
    make_re = re.compile(r"^\[\s*(\d+)%\]")
    for line in proc.stdout:
        text = line.rstrip()
        log(text)
        if "Importing " in text or "Unpacked " in text:
            progress(15, "Extracting Xbox PAL disc image...")
        elif "XBE Analysis Report" in text:
            progress(28, "Analyzing executable & lifting x86 code...")
        elif "Symbol catalog:" in text:
            progress(45, "Configuring native CMake build (with Co-op)...")
        elif m := ninja_re.match(text):
            cur, total = int(m.group(1)), max(1, int(m.group(2)))
            progress(48 + int(47 * cur / total), f"Compiling native game + Co-op ({cur}/{total})...")
        elif m := make_re.match(text):
            pct = int(m.group(1))
            progress(48 + int(47 * pct / 100), f"Compiling native game + Co-op ({pct}%)...")
        elif "Native program:" in text:
            progress(94, "Installing application & shortcuts...")
        elif "Installed macOS app:" in text or "Desktop shortcut:" in text or "Windows shortcut:" in text:
            progress(98, text)

    rc = proc.wait()
    if rc != 0:
        raise RuntimeError(f"Build failed with exit code {rc}. Check the log above for details.")

    progress(100, "Ready to Play!")


def launch_game(output: Path, settings: dict) -> int:
    cmd = [sys.executable, str(RECOMP_DIR / "build.py"), "--output", str(output), "run"]
    cmd.append("--fullscreen" if settings.get("fullscreen") else "--windowed")
    if aspect := settings.get("aspect_ratio"):
        cmd.extend(["--aspect-ratio", str(aspect)])
    if scale := settings.get("resolution_scale"):
        cmd.extend(["--resolution-scale", str(scale)])
    return subprocess.call(cmd, cwd=str(RECOMP_DIR))


def open_folder(path: Path) -> None:
    path.mkdir(parents=True, exist_ok=True)
    if os.name == "nt":
        os.startfile(str(path))  # type: ignore[attr-defined]
    elif sys.platform == "darwin":
        subprocess.Popen(["open", str(path)])
    else:
        subprocess.Popen(["xdg-open", str(path)])


def saves_folder(output: Path) -> Path:
    if str(COOP_DIR) not in sys.path:
        sys.path.insert(0, str(COOP_DIR))
    try:
        from session_launcher import default_data_home, pal_profile_path
        storage = pal_profile_path(default_data_home() / "cith", "coop-host-pal", "coop-host-xbox-pal")
        return storage / "saves"
    except Exception:
        return output / "saves"


def run_gui(initial_iso: Path | None, output: Path, auto_build: bool) -> int:
    try:
        import tkinter as tk
        from tkinter import filedialog, messagebox, scrolledtext, ttk
    except ImportError as exc:
        print(f"Tkinter GUI unavailable ({exc}); falling back to CLI mode.", file=sys.stderr)
        return run_cli(initial_iso, output, build_only=False)

    # Optional drag-and-drop support if tkinterdnd2 is installed; OS droplet/file-picker always works.
    dnd_available = False
    try:
        from tkinterdnd2 import DND_FILES, TkinterDnD  # type: ignore
        root = TkinterDnD.Tk()
        dnd_available = True
    except Exception:
        root = tk.Tk()

    root.title(f"{TITLE} — Native Recomp & Co-op")
    root.geometry("740x580")
    root.minsize(640, 500)
    root.configure(bg="#171923")

    icon_png = ROOT / "cathut.png"
    if icon_png.is_file():
        try:
            root._icon_img = tk.PhotoImage(file=str(icon_png))  # type: ignore[attr-defined]
            root.iconphoto(True, root._icon_img)  # type: ignore[attr-defined]
        except Exception:
            pass

    settings = load_settings(output)
    iso_var = tk.StringVar(value=str(initial_iso) if initial_iso else "")
    ffmpeg_var = tk.StringVar(value=settings.get("ffmpeg") or (find_ffmpeg_prefix() or ""))
    fullscreen_var = tk.BooleanVar(value=bool(settings.get("fullscreen", False)))
    aspect_var = tk.StringVar(value=str(settings.get("aspect_ratio", "16:9")))
    scale_var = tk.IntVar(value=int(settings.get("resolution_scale", 2)))
    status_var = tk.StringVar(value="Ready to Play!" if is_built(output) else "Drop or select your Xbox PAL ISO (VU-040)")
    progress_var = tk.IntVar(value=100 if is_built(output) else 0)

    style = ttk.Style(root)
    try:
        style.theme_use("clam")
    except Exception:
        pass
    style.configure("TFrame", background="#171923")
    style.configure("Card.TFrame", background="#1f2333")
    style.configure("TLabel", background="#171923", foreground="#edf2f7", font=("TkDefaultFont", 10))
    style.configure("Card.TLabel", background="#1f2333", foreground="#edf2f7", font=("TkDefaultFont", 10))
    style.configure("Title.TLabel", background="#171923", foreground="#ffffff", font=("TkDefaultFont", 16, "bold"))
    style.configure("Sub.TLabel", background="#171923", foreground="#a0aec0", font=("TkDefaultFont", 10))
    style.configure("Play.TButton", font=("TkDefaultFont", 12, "bold"), padding=10)
    style.configure("Build.TButton", font=("TkDefaultFont", 11, "bold"), padding=8)

    main = ttk.Frame(root, padding=18)
    main.pack(fill="both", expand=True)

    ttk.Label(main, text=f"{TITLE} — Native Port + 8-Player Co-op", style="Title.TLabel").pack(anchor="w")
    ttk.Label(
        main,
        text="Bring your own retail Xbox PAL ISO (VU-040). Start Game = Singleplayer, Multiplayer = LAN / IP Co-op.",
        style="Sub.TLabel",
    ).pack(anchor="w", pady=(2, 12))

    # ISO Drop / Picker Card
    iso_card = ttk.Frame(main, style="Card.TFrame", padding=12)
    iso_card.pack(fill="x", pady=(0, 10))
    drop_hint = (
        "Drop your .iso here or click Browse:"
        if dnd_available
        else "Select your Xbox PAL .iso (or drag it onto the launcher file):"
    )
    ttk.Label(iso_card, text=drop_hint, style="Card.TLabel").pack(anchor="w")
    iso_row = ttk.Frame(iso_card, style="Card.TFrame")
    iso_row.pack(fill="x", pady=(6, 0))
    iso_entry = ttk.Entry(iso_row, textvariable=iso_var)
    iso_entry.pack(side="left", fill="x", expand=True, padx=(0, 8))

    def browse_iso():
        chosen = filedialog.askopenfilename(
            title="Select Retail Xbox PAL ISO (VU-040)",
            filetypes=[("Xbox Disc Images", "*.iso *.xiso"), ("All Files", "*.*")],
        )
        if chosen:
            iso_var.set(chosen)

    ttk.Button(iso_row, text="Browse ISO...", command=browse_iso).pack(side="left")

    if dnd_available:
        def on_drop(event):
            raw = event.data.strip()
            if raw.startswith("{") and raw.endswith("}"):
                raw = raw[1:-1]
            iso_var.set(raw)
        iso_card.drop_target_register(DND_FILES)  # type: ignore[attr-defined]
        iso_card.dnd_bind("<<Drop>>", on_drop)  # type: ignore[attr-defined]

    if os.name == "nt":
        ff_row = ttk.Frame(iso_card, style="Card.TFrame")
        ff_row.pack(fill="x", pady=(8, 0))
        ttk.Label(ff_row, text="FFmpeg folder:", style="Card.TLabel").pack(side="left", padx=(0, 8))
        ttk.Entry(ff_row, textvariable=ffmpeg_var).pack(side="left", fill="x", expand=True, padx=(0, 8))

        def browse_ffmpeg():
            chosen = filedialog.askdirectory(title="Select FFmpeg Dev Folder (containing include/libavcodec)")
            if chosen:
                ffmpeg_var.set(chosen)

        ttk.Button(ff_row, text="Browse...", command=browse_ffmpeg).pack(side="left")

    # Display Settings Row
    opt_card = ttk.Frame(main, style="Card.TFrame", padding=10)
    opt_card.pack(fill="x", pady=(0, 10))
    ttk.Checkbutton(opt_card, text="Fullscreen", variable=fullscreen_var).pack(side="left", padx=(0, 14))
    ttk.Label(opt_card, text="Aspect:", style="Card.TLabel").pack(side="left", padx=(0, 4))
    ttk.Combobox(opt_card, textvariable=aspect_var, values=("16:9", "4:3"), width=6, state="readonly").pack(side="left", padx=(0, 14))
    ttk.Label(opt_card, text="Render Scale:", style="Card.TLabel").pack(side="left", padx=(0, 4))
    ttk.Spinbox(opt_card, from_=1, to=8, textvariable=scale_var, width=4).pack(side="left", padx=(0, 14))
    ttk.Button(opt_card, text="Saves Folder", command=lambda: open_folder(saves_folder(output))).pack(side="right")

    # Action buttons
    btn_row = ttk.Frame(main)
    btn_row.pack(fill="x", pady=(0, 10))

    play_btn = ttk.Button(btn_row, text=f"Play {TITLE}", style="Play.TButton")
    play_btn.pack(side="left", fill="x", expand=True, padx=(0, 8))

    build_btn = ttk.Button(btn_row, text="Build / Rebuild", style="Build.TButton")
    build_btn.pack(side="left")

    # Progress + Log
    ttk.Label(main, textvariable=status_var).pack(anchor="w")
    pbar = ttk.Progressbar(main, variable=progress_var, maximum=100)
    pbar.pack(fill="x", pady=(4, 8))

    log_box = scrolledtext.ScrolledText(
        main, height=13, bg="#0f111a", fg="#cbd5e0", insertbackground="#ffffff",
        font=("TkFixedFont", 9), state="disabled",
    )
    log_box.pack(fill="both", expand=True)

    events: queue.Queue = queue.Queue()
    busy = {"active": False}

    def append_log(text: str):
        log_box.configure(state="normal")
        log_box.insert("end", text + "\n")
        log_box.see("end")
        log_box.configure(state="disabled")

    def refresh_buttons():
        ready = is_built(output)
        if busy["active"]:
            play_btn.configure(state="disabled")
            build_btn.configure(state="disabled")
        else:
            play_btn.configure(state="normal" if ready else "disabled")
            build_btn.configure(state="normal")
            build_btn.configure(text="Rebuild" if ready else "Build Game (with Co-op)")

    def current_settings() -> dict:
        return {
            "fullscreen": bool(fullscreen_var.get()),
            "aspect_ratio": aspect_var.get(),
            "resolution_scale": int(scale_var.get()),
            "ffmpeg": ffmpeg_var.get().strip(),
        }

    def start_build():
        if busy["active"]:
            return
        iso_text = iso_var.get().strip()
        iso = Path(iso_text).expanduser().resolve() if iso_text else None
        if not (output / "game" / "default.xbe").is_file() and (iso is None or not iso.is_file()):
            messagebox.showwarning(TITLE, "Please drop or select your retail Xbox PAL ISO (VU-040) first.")
            return
        st = current_settings()
        save_settings(output, st)
        busy["active"] = True
        refresh_buttons()
        log_box.configure(state="normal")
        log_box.delete("1.0", "end")
        log_box.configure(state="disabled")

        def worker():
            try:
                run_build(
                    iso,
                    output,
                    ffmpeg=st["ffmpeg"],
                    on_log=lambda line: events.put(("log", line)),
                    on_progress=lambda pct, lbl: events.put(("progress", pct, lbl)),
                )
                events.put(("done", None))
            except Exception as exc:
                events.put(("error", str(exc)))

        threading.Thread(target=worker, daemon=True).start()

    def start_play():
        if busy["active"] or not is_built(output):
            return
        st = current_settings()
        save_settings(output, st)
        busy["active"] = True
        status_var.set("Game running (Multiplayer lobby active)...")
        refresh_buttons()

        def worker():
            rc = launch_game(output, st)
            events.put(("play_done", rc))

        threading.Thread(target=worker, daemon=True).start()

    play_btn.configure(command=start_play)
    build_btn.configure(command=start_build)
    refresh_buttons()

    def poll_events():
        while True:
            try:
                item = events.get_nowait()
            except queue.Empty:
                break
            kind = item[0]
            if kind == "log":
                append_log(item[1])
            elif kind == "progress":
                progress_var.set(item[1])
                status_var.set(item[2])
            elif kind == "done":
                busy["active"] = False
                progress_var.set(100)
                status_var.set("Build complete! Click Play to launch.")
                refresh_buttons()
            elif kind == "error":
                busy["active"] = False
                status_var.set("Build failed — see log below.")
                append_log("\nERROR: " + item[1])
                refresh_buttons()
                messagebox.showerror(f"{TITLE} — Build Error", item[1])
            elif kind == "play_done":
                busy["active"] = False
                status_var.set("Ready to Play!")
                refresh_buttons()
        root.after(80, poll_events)

    root.after(80, poll_events)
    if auto_build and initial_iso and not is_built(output):
        root.after(250, start_build)
    root.mainloop()
    return 0


def run_cli(iso: Path | None, output: Path, *, build_only: bool) -> int:
    settings = load_settings(output)
    if iso is not None or not is_built(output):
        run_build(iso, output, ffmpeg=settings.get("ffmpeg", ""))
    if build_only:
        return 0
    return launch_game(output, settings)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("iso", nargs="?", type=Path, help="Optional retail Xbox PAL ISO (VU-040) to import & build")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT, help="Build & import directory")
    parser.add_argument("--no-gui", action="store_true", help="Run in terminal/CLI mode")
    parser.add_argument("--build-only", action="store_true", help="Build without launching the game (CLI mode)")
    args = parser.parse_args(argv)

    iso = args.iso.expanduser().resolve() if args.iso else None
    output = args.output.expanduser().resolve()
    if args.no_gui or args.build_only:
        return run_cli(iso, output, build_only=args.build_only)
    return run_gui(iso, output, auto_build=iso is not None)


if __name__ == "__main__":
    raise SystemExit(main())
