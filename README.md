<img width="3600" height="1632" alt="cat-coop-banner" src="https://github.com/user-attachments/assets/2014a15c-888f-43b9-b0c7-9d140e147a52" />

# The Cat in the Hat Co-op

Native PC recomp and online co-op for *The Cat in the Hat* (2003), up to 8 players. Everyone gets their own camera, coat and nametag, and the host keeps pickups, switches, crates, enemies and level progress in sync.

No game files are included. You need your own disc image (Xbox PAL/NTSC `.iso`/`.xiso`, or PS2 PAL `.iso`). The setup extracts what it needs from your disc and builds a native binary for your machine. Crossplay works between Windows, macOS and Linux, and across disc versions.

## Install

Grab the setup for your OS below and have your own disc image ready. The setup contains no copyrighted game files.

<p align="center">
  <a href="https://github.com/x0rp01s0n/cat-in-the-hat-multiplayer/releases/latest/download/The-Cat-in-the-Hat-Setup-Windows-x64.zip"><img src="https://img.shields.io/badge/Download-Windows-0078D6?style=for-the-badge" alt="Download for Windows"></a>
  <a href="https://github.com/x0rp01s0n/cat-in-the-hat-multiplayer/releases/latest/download/The-Cat-in-the-Hat-Setup-macOS-arm64.zip"><img src="https://img.shields.io/badge/Download-macOS%20(Apple%20Silicon)-555555?style=for-the-badge" alt="Download for macOS (Apple Silicon)"></a>
  <a href="https://github.com/x0rp01s0n/cat-in-the-hat-multiplayer/releases/latest/download/The-Cat-in-the-Hat-Setup-Linux-x64.tar.gz"><img src="https://img.shields.io/badge/Download-Linux-E95420?style=for-the-badge" alt="Download for Linux"></a>
</p>

- **Step 1:** Download and extract the setup for your OS, then start it.
- **Step 2:** Drag your `.iso` or `.xiso` onto the setup window (or pick it with the browse button). It unpacks what it needs and compiles the game locally.
- **Step 3:** Start the game from the shortcut or app that gets created. Running a newer setup later updates the existing install without wiping your saves.

The buttons point to the latest release; older builds live on the [Releases](https://github.com/x0rp01s0n/cat-in-the-hat-multiplayer/releases) page.

- **Windows:** the exe isn't signed, so SmartScreen will warn you. Click "More info", then "Run anyway".
- **macOS:** Apple Silicon only for now. If macOS blocks the app, go to System Settings > Privacy & Security and click "Open Anyway".
- **Linux:** extract the archive and run `The-Cat-in-the-Hat-Setup`.

## Playing

Pick **Start Game** in the title menu for plain singleplayer (co-op stays off). Pick **Multiplayer** to host a lobby, browse servers, join by room code or IP, or edit your profile (name and coat). Everyone needs to be on the same release. Crossplay works across Windows, macOS (Apple Silicon) and Linux, and across Xbox PAL/NTSC and PS2 PAL disc images.

- **LAN & Direct IP** works out of the box with no external connections. Games on your LAN show up automatically (UDP `43725`, LAN discovery `43724`).
- **Online Co-op (optional, opt-in):** uses a community rendezvous/relay server (`coop-forwarder`) with direct P2P and automatic relay fallback so you don't need port-forwarding or a VPN. It stays completely disabled until you opt in, and you can opt out anytime in **Edit Profile**. Hosts can create public lobbies (listed in the Server Browser with search, filter and sort) or private/unlisted lobbies (joinable via 6-character room code, optional password, and a code-censor toggle for streams), adjust lobby settings in-game, and right-click players to kick them. To self-host a relay, drop a `coopnet_endpoint.txt` (`host:port`) next to the game binary.

Display settings (16:9 / 4:3, render resolution scaling from SD up to 4K), controls (Modern WASD + mouse or Classic) and language selection are in **Options**.

## Building from source

You need Python 3.10+, Git, CMake 3.20+, a C/C++ compiler and FFmpeg dev libraries (plus the Vulkan SDK on macOS).

The launcher lives at `cith_launcher.py` (supports drag-and-drop or headless `--no-gui`):

```sh
python3 cith_launcher.py /path/to/your-disc.iso --no-gui
```

To bake in a custom `coop-forwarder` endpoint when building from source, copy `coop/coopnet_local_config.h.example` to `coop/coopnet_local_config.h` (gitignored) and fill in your settings.

The standalone setup build and packaging scripts are in `cith-recomp/builder/`.

## License

Made by null234. GPLv3, see [LICENSE](LICENSE). The setup bundles/uses open-source tools including Zig, raylib, FFmpeg and Capstone under their respective licenses. *The Cat in the Hat* belongs to its respective rights holders. This is an unofficial fan project with no game files included.
