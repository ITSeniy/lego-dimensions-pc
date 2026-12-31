# Third-party components

| Component | Where | License |
|---|---|---|
| [shadPS4](https://github.com/shadps4-emu/shadPS4): shader recompiler, commit `eeecd10` | built in `tools/shader_compiler_tool` (prebuilt copy in `tools/shader_compiler_tool/prebuilt`) | GPL-2.0-or-later |
| shadPS4: NID names (`aerolib`) | `tools/data/aerolib.csv` | GPL-2.0-or-later |
| shadPS4 v0.7.0: PKG extraction (`pkg.cpp`, `pfs.h`, `pkg_type`, `keys.h`, crypto rewritten on Windows CNG) | `tools/pkg_extractor` (`build/pkg_extractor.exe`) | GPL-2.0-or-later |
| [miniz](https://github.com/richgel999/miniz): inflate (`tinfl`) only | `tools/pkg_extractor/miniz` | MIT |
| [Zydis](https://github.com/zyantific/zydis) and Zycore | `externals/zydis` | MIT |
| [SDL 3](https://github.com/libsdl-org/SDL) | `externals/sdl3` (static library) | zlib |
| [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | `externals/vulkan-headers` | Apache-2.0 / MIT |
| Python (portable runtime, only in the distribution package) | `tools/python` in the installer | PSF License |
| [Anomaly](https://github.com/connorh315/anomaly) v1.1 by connorh315: LEGO Dimensions PS4 mod loader, reimplemented inside the port | `src/hle/overrides/hle_anomaly.cpp` | GPL-2.0-or-later |
| [7-Zip](https://www.7-zip.org) 26.03 (`7z.exe` + `7z.dll`) | `tools/7zip` | GNU LGPL (with unRAR restriction) and BSD |
| [LegoToypad](https://github.com/ITSeniy/LegoToypad) (fork of [harrysof/LegoToypad](https://github.com/harrysof/LegoToypad); portal emulator app bundled in release packages) | `tools/LegoToypad.exe` | its authors' terms |
| [AMD FidelityFX FSR 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR) (`ffx_a.h`, `ffx_fsr1.h`) | `externals/fidelityfx-fsr1` | MIT |
| [AMD FSR SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) 2.4.0 (`amd_fidelityfx_loader_vk.dll`, `amd_fidelityfx_upscaler_vk.dll`) | `externals/fidelityfx-sdk` | MIT (headers); AMD binary redistribution terms (DLLs), see `license.md` |
| [Intel XeSS SDK](https://github.com/intel/xess) 3.0 (`libxess.dll`) | `externals/xess-sdk` | MIT / Intel XeSS SDK license, see `LICENSE.txt` |
| NVIDIA DLSS / NGX Vulkan ABI definitions (runtime DLL `nvngx_dlss.dll` is **not** bundled; optionally supplied by user) | `src/render/ngx_vk_abi.h` | NVIDIA DLSS SDK terms (user-supplied runtime DLL) |
| Microsoft Visual C++ Redistributable (DLLs in the package) | `build/` in the installer | Microsoft redistribution license |

Each license text ships with the component in its folder. This project's license (GPL-2.0) is in [LICENSE](LICENSE).

Portuguese version: [TERCEIROS.md](TERCEIROS.md).
