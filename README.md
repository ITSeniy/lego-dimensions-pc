# LEGO Dimensions PC Enhanced

**English** | [Русский](README.ru.md) | [Português (upstream archive)](README.pt-BR.md)

An unofficial native **Windows x64 & Linux x86-64** port of the PS4 version of **LEGO Dimensions** (`CUSA01176` EU / `CUSA00935` US, update `01.24`).  
This is a community-maintained fork of [`vascon-es/lego-dimensions-pc`](https://github.com/vascon-es/lego-dimensions-pc), continuing development after upstream `v4.5.3` with full native Linux support and major performance, rendering, upscaler, ultrawide, ToyPad, and stability improvements.

It is **not** a PS4 emulator: the game binary runs natively on x64, PS4 system libraries are reimplemented on Windows, GCN graphics are translated to Vulkan 1.3, and shaders are pre-translated from your own dump.

> **No game files included.** You must supply your own decrypted PS4 dump (`CUSA01176` or `CUSA00935`, v01.24) and any DLCs you own. No `eboot.bin`, system modules, saves, or `nvngx_dlss.dll` are distributed here.

---

## What's New in Enhanced

- **Native Linux x86-64 Port:** full native Linux build (SDL3 + Vulkan 1.3, FFmpeg video, hidraw physical ToyPad, native Qt6 `LegoDimensionsLauncher` & `LegoToypad` with Quick-Swap IPC, and Unix-socket Discord Rich Presence) — no Wine or Proton required.
- **Major GPU & CPU Performance Gains (2.3× Faster GPU, +35–110% FPS):**
  - **GPU (`DEVICE_LOCAL` VRAM & Precise Barriers):** moved static/storage/vertex/index buffers from PCIe System RAM into `DEVICE_LOCAL` VRAM (`VRAM-direct` on ReBAR/UMA or batched `VRAM-staged` copies) and replaced `ALL_COMMANDS` barriers with precise stage/access masks — cutting GPU frame time from **9.12 ms → 3.94 ms (2.3× faster)** at native `3440×1440` (**G-Buffer 6.2×**, **Depth Prepass 8.6×**, **Shadows 11.1×** faster, **~109 → 228 FPS**, **+110%** in GPU-bound scenes).
  - **CPU (3-Stage Pipelined Renderer & Stutter Elimination):** Game → Async Submit → Render Thread (2 frames in flight), GNM Submit/traversal optimizations, background live-shader compilation, lazy icon loading, bounded texture/pipeline waits, and async trophy writes/audio for **+35–94% FPS** in CPU-heavy scenes and near-zero stutters.
- **60+/Unlocked FPS Gameplay & Cutscene Fixes:** patches TT Games' `NuCutscene` EDL 30 FPS quantization bug (smooth 60+/Unlocked FPS across 171 of 181 EDL cutscenes), fixes high-FPS Dyno physics clipping & min-dt floor, scales `ButtonMash` decay to real `dt`, bypasses post-hitch main-loop `dt` EMA drift, and syncs cutscene audio decoding to rendered frames.
- **Live Settings (No Restart):** Render Scale (`50%–200%`), Window Resolution, Target Upscale Resolution, Anisotropic Filtering, Upscaler, and Anti-Aliasing apply immediately in-game.
- **NVIDIA DLSS 4 / DLAA & Native-Res UI:**
  - Dynamic **NVIDIA DLSS 4 / DLAA** (auto-selects CNN Preset E on RTX 20/30 and Transformer on RTX 40/50), plus **AMD FSR 1 / 3 / 4**, **Intel XeSS 3.0**, and **TAA x16**.
  - **Native-Resolution UI Separation (UI-SEP):** upscalers and temporal AA run only on the 3D scene while HUD, subtitles, portraits, and 3D hearts render cleanly at native resolution.
  - To enable DLSS 4 / DLAA, place your own `nvngx_dlss.dll` into `build\` next to `lego_dimensions.exe`.
- **Ultrawide (21:9+) & Visual Fixes:** fixed ultrawide dialog portrait rings, loading screen, minimap, build manuals, 1440p SSAO horizontal banding, and Adventure Time / Teen Titans Go cel-outline rendering above 1080p.
- **Native LegoToypad Integration:** bundled updated [`LegoToypad`](https://github.com/ITSeniy/LegoToypad) with zero focus-loss IPC, non-blocking TCP listener, and unified gamepad controls (**short tap `SELECT/BACK`** → Quick-Swap HUD; **hold ≥ 350 ms** → Full Catalog).
- **Discord Rich Presence:** built-in, zero-dependency IPC (Windows Named Pipe / Linux Unix socket) showing your current world/level/arena (100% base + Year 1/2 DLC), active Toy Pad figures, online multiplayer room count, and trophy progress, with live toggle in `F1` / Launcher.
- **Keyboard Remapping, Mouse Look & QoL:** customizable `[keys]` bindings in `launcher.ini`, live `MOUSE LOOK` (`OFF` / `HOLD RMB` / `ALWAYS`) & `MOUSE SENSITIVITY` in `F1`, `QUIT TO DESKTOP` in `F1`, and an automatic crash-report dialog with pre-filled GitHub Issue link + session log highlight.
- **Built-in Profilers:** **F6** GPU pass/bandwidth profiler, **F7** CPU/frame-pipeline profiler, and **F12** forensic Stutter Hunter profiler.
- **Stability & Quality-of-Life:** fixes for rhythmic NGS2 SFX cutouts (#55), `Ngs2WatchThread` crash, boot `MEM1_out_of_memory` crash, black streaming textures, accurate 30/60 FPS pacing, Latin American Spanish (`es-mx`), save sorting, trophy merging, and GitHub updater rate-limit resilience.

See [CHANGELOG.md](CHANGELOG.md) for the full release history.

---

## Download

Grab `LEGO_Dimensions_PC_Setup.exe` (installer) or `LEGO_Dimensions_PC_Portable.zip` from **[Releases](../../releases)**.

> **Optional Castilian Spanish / Italian localization mod:** starting with `v4.5.4`, the ~1.08 GB `mods\idiomas_ps3_es_it` voice/text pack is kept separate from the main packages to keep updates small (~180 MB). Existing installations keep their `mods\idiomas_ps3_es_it` folder untouched across updates.

---

## Requirements

- **OS:** Windows 10 (1803+) / Windows 11 (64-bit) or Linux x86-64 (Vulkan 1.3 + SDL3; Qt6 for the native launcher & ToyPad).
- **GPU:** Vulkan 1.3 capable GPU with up-to-date drivers (tested on AMD Radeon and NVIDIA GeForce RTX).
- **RAM:** 16 GB recommended (8 GB may stutter).
- **Game Dump:** `CUSA01176` (EU) or `CUSA00935` (US) **v01.24** — either merged (`data\chunk1\PATCH.DAT`) or separate base + `*-patch` folder (shadPS4 layout). `.pkg` files can be extracted directly via **Tools → Extract PKG...** in the launcher.
- **Optional:** DLCs (shadPS4 `addcont` layout), Xbox / PlayStation / Switch controllers (up to 4 for local split-screen), USB Toy Pad or the bundled `LegoToypad` app.

---

## Quick Start

1. Run `LEGO_Dimensions_PC_Setup.exe` or extract `LEGO_Dimensions_PC_Portable.zip`, then open **`LegoDimensionsLauncher.exe`**.
2. Open **Settings** and select your game dump folder (separate patch and DLC folders are auto-detected when next to it).
3. Click **Prepare game** (first time only — converts `eboot.bin` and pre-translates shaders to Vulkan; takes ~20–60 min depending on CPU).
4. Click **PLAY**.
5. Use **Tools → Check updates** to pull future Enhanced releases automatically.

---

## Upgrading from the Original Port (`vascon-es`)

**You do not need to re-run Prepare (20–60 min).** All saves, trophies, mods (including `mods\idiomas_ps3_es_it`), settings (`launcher.ini`), `portal.json`, and prepared shaders (`eboot.bin.elf`, `aot_pairs.pak`) are 100% compatible.

- **Option 1 — 1-Click Installer (Recommended, works for both Installed and Portable setups):**
  1. Close the game, launcher, and LegoToypad.
  2. Download and run **`LEGO_Dimensions_PC_Setup.exe`** from **[Releases](../../releases)**.
  3. It automatically detects your previous installation (or click **Browse...** and pick your existing folder), switches to **UPDATE** mode, preserves all saves/mods/configs/shaders, cleans up legacy `tools\python`, and switches **Tools → Check updates** to this fork.
  4. Click **Open Launcher** → **PLAY**.
- **Option 2 — Manual Portable Upgrade:**
  1. Close the game, launcher, and LegoToypad.
  2. Delete the old `tools\python` folder inside your existing port directory (prevents Python version conflicts).
  3. Extract the contents of `LEGO_Dimensions_PC_Portable.zip` over your existing folder and overwrite files.
- **Option 3 — Command-Line Update (on existing `v4.5.3`):**
  Once a non-draft Enhanced release is published, run inside your port folder:
  ```bat
  set LD_REPO=ITSeniy/lego-dimensions-pc && tools\python\python.exe tools\setup\atualizar.py
  ```

---

## In-Game Hotkeys

| Key / Button | Action |
|---|---|
| `F1` / `L3 + R3` | In-game graphics, audio & port settings menu |
| `SELECT` / `BACK` (short tap) | LegoToypad Quick-Swap HUD overlay |
| `SELECT` / `BACK` (hold ≥ 350 ms) | Full LegoToypad Character/Vehicle Catalog |
| `F3` / `F4` | Join / manage Online Multiplayer room (alpha) |
| `F5` | Real-time image & color controls |
| `F6` | GPU pass & bandwidth profiler (`Shift+F6` reset, `Ctrl+F6` save log) |
| `F7` | CPU & frame-pipeline profiler (`Shift+F7` reset, `Ctrl+F7` save log) |
| `F10` | Compact FPS, frametime & hardware telemetry overlay |
| `F11` | Toggle fullscreen / windowed |
| `F12` | Forensic Stutter Hunter HUD (`Alt+F12` tabs, `Shift+F12` reset, `Ctrl+F12` save report) |

---

## Features & Tools

- **Online Multiplayer (Alpha):** up to 16 players per private room with P2P direct connection, shared world/campaign progress, and room chat (`F3`/`F4`). Uses the public relay (`wss://lego-dimensions-mp-server.onrender.com`) or a self-hosted Node.js relay ([tools/mp_server](tools/mp_server/README.md)).
- **Mods & Anomaly Loader:** supports PS4/shadPS4 `.HDR/.DAT` packs, loose files, and [Anomaly](https://github.com/connorh315/anomaly) mod packs without modifying your original game dump.
- **LD PC Transfer:** converts saves between this port, PS4/shadPS4, Xbox 360 (Xenia), Wii U (Cemu), and PS3 (RPCS3, experimental).
- **Real & Virtual ToyPad:** supports the physical USB Toy Pad (default Windows HID driver), bundled `LegoToypad`, or `assets\portal.json`.

---

## Building from Source

### Windows
Requires **Visual Studio 2022+** (C++ workload + **clang-cl**), **CMake**, **Ninja**, and **Python 3**. Vulkan headers are bundled; installing the [Vulkan SDK](https://vulkan.lunarg.com/) is optional for the main port (required only to rebuild `tools/shader_compiler_tool` or enable validation layers).

```bat
build.bat                    :: builds build\lego_dimensions.exe & pkg_extractor.exe
ctest --test-dir build --output-on-failure
tools\dist\build_dist.bat    :: builds launcher, catalog, transfer & installer stub
python tools\dist\montar.py  :: packages Portable.zip & Setup.exe in dist\
```

Pass `--include-es-it` to `montar.py` (with `LD_LOCALIZATION_DIR` if stored outside `mods\idiomas_ps3_es_it`) to include the ES/IT localization mod in the generated package.

### Linux (x86-64)
Requires **Clang** or **GCC** (C++20), **CMake**, **Ninja**, **pkg-config**, **SDL3**, and optionally **Qt6** (Widgets/Network for `LegoDimensionsLauncher` & `LegoToypad`), **FFmpeg**, **Cairo/Pango**, **OpenSSL**, **libcurl**, and **hidapi-hidraw**.

```bash
cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTING=ON
cmake --build build-linux -j
ctest --test-dir build-linux --output-on-failure
```

---

## Credits & License

- Original port by [**vascon-es**](https://github.com/vascon-es/lego-dimensions-pc).
- Enhanced fork maintained by [**ITSeniy**](https://github.com/ITSeniy/lego-dimensions-pc).
- Licensed under **GPL-2.0** — see [LICENSE](LICENSE) and [THIRD_PARTY.md](THIRD_PARTY.md).

**Disclaimer:** Non-profit fan project. Not affiliated with the LEGO Group, TT Games, Warner Bros. Games, or Sony Interactive Entertainment. Use only with a copy of the game you legally own.
