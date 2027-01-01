LEGO Dimensions PC Enhanced - Unofficial Native Windows Port
============================================================

Community fork of vascon-es/lego-dimensions-pc maintained at:
  https://github.com/ITSeniy/lego-dimensions-pc

WHAT IS INCLUDED
  The port (build\lego_dimensions.exe), launcher (LegoDimensionsLauncher.exe),
  preparation tools, portable Python, AMD FSR / Intel XeSS DLLs, LD PC Transfer,
  and the updated LegoToypad app (tools\LegoToypad.exe).
  The game dump, DLCs, and NVIDIA nvngx_dlss.dll are NOT included: provide your own files.

REQUIREMENTS
  - Windows 10 (1803+) or Windows 11, 64-bit.
  - Vulkan 1.3 GPU with up-to-date drivers (AMD Radeon / NVIDIA GeForce RTX).
  - 16 GB RAM recommended.
  - Decrypted PS4 dump of LEGO Dimensions: CUSA01176 (EU) or CUSA00935 (US), version 01.24
    (either update merged into data\chunk1 or separate *-patch folder in shadPS4 layout).
  - Optional: DLCs in shadPS4 addcont layout, controllers (up to 4), USB Toy Pad.

QUICK START
  1. Open LegoDimensionsLauncher.exe.
     If your game/update/DLCs are .pkg files, use Tools -> Extract PKG... first.
  2. In Settings, select your game folder (separate patch & DLC folders are auto-detected).
  3. Click Prepare game (first time only; takes ~20-60 min depending on CPU).
  4. Click PLAY.
  5. Use Tools -> Check updates to install newer Enhanced releases automatically.
     Saves, configs, prepared shaders, portal.json, and installed mods are preserved.

UPGRADING FROM ORIGINAL PORT (vascon-es)
  No re-Prepare needed! All saves, trophies, mods, launcher.ini, and prepared shaders are compatible.
  - Recommended: close the game/launcher/ToyPad and run LEGO_Dimensions_PC_Setup.exe over your
    existing folder (it auto-detects previous installs, preserves user data, and cleans old tools\python).
  - Portable: close running apps, delete old tools\python, then extract LEGO_Dimensions_PC_Portable.zip
    over your existing folder.

IN-GAME HOTKEYS
  - F1 / L3 + R3                In-game settings menu (live resolution, scale, upscaler, AA, FPS, HDR)
  - SELECT / BACK (short tap)   LegoToypad Quick-Swap HUD overlay
  - SELECT / BACK (hold >=350ms) Full LegoToypad Character/Vehicle Catalog
  - F3 / F4                     Join / manage Online Multiplayer room (alpha)
  - F5                          Real-time image & color controls
  - F6                          GPU pass & bandwidth profiler (Shift+F6 reset, Ctrl+F6 save log)
  - F7                          CPU & frame-pipeline profiler (Shift+F7 reset, Ctrl+F7 save log)
  - F10                         FPS, frametime & hardware telemetry counter
  - F11                         Toggle fullscreen / windowed
  - F12                         Stutter Hunter HUD (Alt+F12 tabs, Shift+F12 reset, Ctrl+F12 save)

UPSCALERS & NVIDIA DLSS 4 / DLAA
  - Supported: NVIDIA DLSS 4 / DLAA, AMD FSR 1 / 3 / 4, Intel XeSS 3.0, TAA x16, Spatial AA.
  - All upscalers and temporal AA run on the 3D scene before UI rendering (Native-Res UI Separation),
    keeping HUD, subtitles, and 3D hearts sharp during motion.
  - To enable NVIDIA DLSS 4 / DLAA, place your own nvngx_dlss.dll into build\ next to lego_dimensions.exe.
    CNN (Preset E) is auto-selected on RTX 20/30 and Transformer on RTX 40/50.

TIPS
  - Render Scale, Window Resolution, Target Upscale Resolution, Anisotropic Filtering, Upscaler,
    and Anti-Aliasing apply live without restarting.
  - Ultrawide (21:9+) is supported natively (Aspect Ratio: Fill the screen).
  - Real USB Toy Pad works automatically using the default Windows HID driver (if you previously
    installed WinUSB via Zadig for Cemu/RPCS3, restore the default driver). Pass --no-real-toypad
    to force the virtual portal.
  - Mods: install PS4/shadPS4 .HDR/.DAT packs, Anomaly packs, or loose files via the Mods button.
    Original game files are never modified.
  - Saves live in assets\savedata0. Use LD_PC_Transfer.exe to convert saves to/from PS4, Xbox 360,
    Wii U, or PS3.
  - Session logs are saved in build\logs\ for troubleshooting.
