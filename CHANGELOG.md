# Changelog

All notable changes to **LEGO Dimensions PC Enhanced** (community fork of `vascon-es/lego-dimensions-pc` starting after upstream `v4.5.3`).

## [4.5.4] - 2026-12-31

### Performance & Engine (2.3× Faster GPU, +35–110% FPS)
- **`DEVICE_LOCAL` VRAM buffers & Vulkan barrier batching (2.3× GPU speedup):** moved `statics`, `storage`, `vertices`, and `indices` buffers from host System RAM (PCIe-bound) into `DEVICE_LOCAL` VRAM (`VRAM-direct` on ReBAR/UMA or batched `vkCmdCopyBuffer` staging), and replaced unbatched `ALL_COMMANDS` barriers with precise stage/access masks (`92 ALL_CMD → 0 ALL_CMD`). At native `3440×1440` (RTX 3070 Laptop), GPU frame time dropped from **9.12 ms → 3.94 ms (2.3× faster)**: **G-Buffer 6.2×** (`3.47 → 0.56 ms`), **Depth Prepass 8.6×** (`1.09 → 0.13 ms`), **Shadows 11.1×** (`1.11 → 0.10 ms`), lifting GPU-bound scenes from **~109 FPS → 228 FPS (+110%, 1% Low 189 FPS)**.
- **3-stage pipelined renderer & CPU GNM Submit optimizations:** Game Thread → Async Submit Thread → Render Thread with 2 frames in flight, compact `vertex_arena` & traversal hitch elimination, expanded ring buffers (512 / 256 / 1024 MiB), vertex/index/CB deduplication, DMA range cache invalidation, and async DCB/CCB snapshotting — yielding **+35–94% FPS** in CPU-bound open-world scenes and major stutter reductions.
- **Live settings without restart:** Render Scale (`50%–200%`), Window Resolution, Target Upscale Resolution, Anisotropic Filtering, Upscaler, and Anti-Aliasing apply immediately.
- **Accurate 30 / 60 FPS frame pacing:** fixed 60/30 FPS cap ignoring `blank_frequency=900`.
- **Major stutter elimination pass:**
  - Moved live shader compilation to background workers by default (`g_live_sync_budget_ms = 0`, 10 ms batch coalesce), eliminating 60–175 ms mid-gameplay compile freezes.
  - Switched `LoadIconSheets()` to lazy on-demand `fread` loading (cutting ~70 ms startup `TEX_WAIT` stall down to ~6 ms).
  - Bounded `WaitFrameTextures()` inline worker help (`<= 256 KB` with `>= 2 ms` deadline headroom), restored 2× geometric growth + 8 MiB/frame promotion cap for `g.statics`, fixed `WaitFramePipelines()` to inspect current-frame `draw_queue_game` with a 4 ms burst wait cap, and moved `TrophyManager` XML/`trophies.dat` disk flushes + sound playback off `m_mutex`/RenderThread with atomic fast-paths (eliminating 14–47 ms trophy unlock stalls).
- **Smooth 60+/Unlocked FPS cutscenes & high-FPS gameplay fixes (#44):**
  - Patched a register typo (`vaddss xmm1, xmm1` → `vaddss xmm1, xmm4`) in `NuCutscene`'s EDL evaluator (`eboot+0x00C71EF0` in `CUSA01176`, region-safe pattern match, `LD_CUTSCENE_EDL_FIX=0` to toggle), fixing 30 FPS stepping across 171 of 181 EDL cutscenes.
  - Added region-safe high-FPS stability patches (`src/common/high_fps_patch.h`, unit-tested in `region_patch_test`): bypassed both main-loop `dt` EMA sites to eliminate post-hitch phantom time (`LD_FPS_DT_EMA_FIX=0`), capped Dyno Baumgarte `inv_dt` to `min(inv_dt, 30.0f)` for hard penetration/bilateral joints while keeping speculative contacts/friction/soft springs intact and lowering DynoWorld `min-dt` floor `0.001s → 0.0001s` (`LD_FPS_DYNO_FIX=0`), and scaled `MechInputButtonMashAddOn` per-frame decay by `min(dt * 30.0f, 1.0f)` (`LD_FPS_MASH_FIX=0`).
  - Unified `sceNgs2VoiceGetState` decoded samples/bytes advancement with `MixVoices()` rendered frames (`src/hle/ngs2_voice_state.h`, tested in `audio_voice_test`) for exact cutscene audio sync and zero wall-clock vs mixer drift.
- **Built-in profilers:**
  - **F6 GPU Profiler:** per-pass GPU timing, draw/triangle/bandwidth breakdown (`Shift+F6` reset, `Ctrl+F6` dump).
  - **F7 CPU & Frame-Pipeline Profiler:** full CPU/GPU bottleneck breakdown and hitch diagnostics (`Shift+F7` reset, `Ctrl+F7` dump).
  - **F12 Stutter Hunter Profiler:** always-on low-overhead session stutter recorder with 64-bin percentiles (1% / 0.1% / 0.01% Low), 18-category root-cause classifier, burst clustering, and forensic report export (`Alt+F12` tabs, `Shift+F12` reset, `Ctrl+F12` dump, `--stutter-profiler` / `--stutter-autosave`).

### Upscalers, DLSS 4, HDR & Native-Resolution UI
- **Dynamic NVIDIA DLSS 4 & DLAA:** loads user-supplied `nvngx_dlss.dll` from `build\`; auto-selects CNN Preset E on RTX 20/30 and Transformer on RTX 40/50. Added DLSS 4 / DLAA options to both the in-game menu and `LegoDimensionsLauncher`.
- **Native-Resolution UI Separation (UI-SEP) for SDR & Native HDR:** runs DLSS 4 / DLAA / FSR 3 / 4 / XeSS / TAA / FSR 1 on the 3D scene before HUD/UI draws (including pixel-accurate pre/post-UI masking in `hdr_output.frag` for Native HDR, #23), keeping subtitles, menus, portraits, and 3D HUD hearts razor-sharp during motion.
- **Anti-ringing Lanczos2 downscaler:** replaced tent `downscale.frag` with exact-texel Lanczos2 filtering (#27), plus automatic negative `mipLodBias` scaling, dynamic hiding of unavailable upscalers in `F1`, thread-safe menu option refresh, and CLI `--upscaler`/`--aa` ordering fix.
- **Vulkan GPU accuracy & 2-FIF hardening:** deferred mid-frame retirement for FSR/Own/Depth/TAA images, per-slot 2-FIF descriptor sets, hardened static geometry promotion gate, `PA_CL_CLIP_CNTL` depth clamp, `PA_SU_POLY_OFFSET_*` dynamic depth bias, 3D sampler `addressModeW` & separate min/mag filters, `dualSrcBlend` factors 15..18 (#20), and 30-frame 3D scene gate before disabling `native_boot_raster` (#21).

### Ultrawide (21:9+) & Graphics Fixes
- Fixed Adventure Time / Teen Titans Go cel-outline shader (`VS dfc4db6e27485ce5`) producing dashed/broken outlines at resolutions other than 1080p by scaling `cb0[4..7]` to the active render target scale.
- Fixed 1440p dark horizontal SSAO banding on distant terrain via half-res depth downsample viewport offset.
- Fixed ultrawide dialog portrait frame clipping, stretched boot/shader loading screen, minimap oval distortion, and build-manual background flicker; excluded 3D world cameras from HUD sub-scissor narrowing.

### Native Linux x86-64 Port
- Added full native Linux x86-64 support (`src/common/platform.h`, POSIX TLS/crash handler, SDL3 windowing/input/audio compatible with SDL 3.2+, FFmpeg video playback, Cairo/Pango trophy popups, OpenSSL/libcurl networking, `hidapi-hidraw` physical ToyPad, and Unix-socket Discord Rich Presence IPC).
- Added native Qt6 Linux launcher (`tools/launcher_linux`) with 1:1 Windows feature parity and native Qt6 Linux `LegoToypad` (`tools/toypad_linux`) with persistent keep-alive TCP, Quick-Swap IPC, `--parent-pid` lifecycle tracking, and cursor auto-hide.
- Added automated `ubuntu-24.04` native Linux CI build & test job alongside Windows CI.

### Native LegoToypad Integration
- Bundled updated `LegoToypad.exe` with zero focus-loss native IPC and non-blocking concurrent TCP listener (up to 16 clients).
- Unified gamepad workflow: short tap `SELECT/BACK` opens Quick-Swap HUD; hold (≥ 350 ms) opens Full Catalog.
- Fixed SDL gamepad `BUTTON_DOWN` race and kept `MAILBOX` present mode at 30/60 FPS so fullscreen overlays remain visible on NVIDIA GPUs.
- Fixed English character/vehicle display-name typos in `toypad_portraits.tsv` (e.g. `Unikitty`, `Beetlejuice`).

### Discord Rich Presence, Input & QoL
- Added zero-dependency native IPC **Discord Rich Presence** (`src/runtime/discord_rpc.cpp`, Windows Named Pipe & Linux Unix socket): maps 100% of base + Year 1/2 DLC worlds, story/level/story-pack levels, and battle arenas, shows live Toy Pad figures, online multiplayer party size (without exposing room code/password), and trophy progress.
- Added live `DISCORD RICH PRESENCE` toggle in the `F1` menu, Advanced tab toggle in `LegoDimensionsLauncher` (Windows & Linux), `--no-discord-rpc` CLI flag, and optional `launcher.ini` customization keys.
- Added `NvOptimusEnablement` and `AmdPowerXpressRequestHighPerformance` exports to prefer the discrete GPU on hybrid laptops.
- Added async-signal-safe cross-platform **Crash Report Dialog** (`--crash-report` in `src/runtime/crash_popup.cpp`): on unhandled crash, offers to open a pre-filled GitHub Issue (with version, OS, GPU, crash address, and log excerpt) and reveal the session log.
- Added **`QUIT TO DESKTOP`** to the `F1` menu for clean keyboard/gamepad shutdown.
- Added customizable **`[keys]` keyboard bindings** in `launcher.ini` (Windows & Linux, with UTF-16LE/comment/mouse-button support) and live **`MOUSE LOOK`** (`OFF` / `HOLD RMB` / `ALWAYS`) + **`MOUSE SENSITIVITY`** (`25%–250%`) in `F1`.

### Stability, Saves, Trophies, Localization & Packaging
- Fixed rhythmic SFX cutouts in menus, character wheel, LEGO building, and stud counting (#55): unified `libSceNgs2` sampler voice state advancement with `sceNgs2SystemRender` mixing (eliminating wall-clock vs mixer drift and premature `kEventStop` tail cutoffs), honored `SceNgs2SamplerWaveformBlocksParam::flags` (`CONTINUE`/`ADD`) so finite 2-block SFX terminate immediately instead of occupying polyphony slots as 500 ms zombie voices, and re-anchored `sceAudioOutOutput` pacing after queue-depth throttle waits.
- Fixed `Ngs2WatchThread` dangling-handle crash (#19), boot `MEM1_out_of_memory` crash with corrupt/modded DLC archives (#45), Windows `clang-cl` SEH elision in `GuardedMemcpy`/`GuardedMemset`, black/stale streaming textures (#30), `mp_net` UDP/WebSocket & `crash_handler` DbgHelp concurrency races, and HLE handle/transfer leaks.
- Fixed GitHub updater HTTP 403/429 rate-limit handling (ETag caching + web-redirect fallback), preserved user settings/trophies during updates, OR-merged all `trophies.dat` locations, added Latin American Spanish (`es-mx`, #42), fixed save sorting/mtime (#20), and regional DLC detection (#46).
- Upgraded Windows `LegoDimensionsLauncher.exe` to crisp ClearTypeGridFit text + `WM_DPICHANGED` handling (#27) and pointed the fork auto-updater to `ITSeniy/lego-dimensions-pc` by default (`LD_REPO` override supported).
- Made bundling the ~1.08 GB ES/IT localization mod opt-in (`--include-es-it`) in `montar.py` (with auto VC redist discovery) so default release packages stay compact (~202 MB) while keeping existing users' installed mod intact.
- Upgraded `LEGO_Dimensions_PC_Setup.exe` (`installer.cpp`) for 1-click migration from upstream `vascon-es`: auto-detects existing install path from registry, fixes `Browse...` nested folder bug, switches to **UPDATE** mode preserving saves/trophies/mods/configs/prepared shaders (no re-Prepare needed), checks for running game/launcher/ToyPad processes, and cleans legacy `tools\python` before extracting.
- Enabled unit tests (`ctest`) and Python syntax checks in GitHub Actions CI (Windows & Linux).
