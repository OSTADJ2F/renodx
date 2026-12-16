# Vendored AMD FidelityFX FSR 2.2.1 (DX11)

- Source: https://github.com/GPUOpen-Effects/FidelityFX-FSR2 tag v2.2.1 (commit 1680d1edd5c034f88ebbbb793d8b88f8842cf804), `src/ffx-fsr2-api` only. MIT, see LICENSE.txt.
- DX11 backend: `0001-fsr-2.2-dx11-backend.patch` from https://github.com/GPUOpen-Effects/FidelityFX-FSR2-Unity-URP (`src/patch`, MIT), sha256 257d88c84208825e36c91dd32d26bcccf5dbc911502bf4ac656a1fe942413c8f, applied with `git apply --include='src/ffx-fsr2-api/*'`. Only `dx11/ffx_fsr2_dx11.*` and `dx11/shaders/ffx_fsr2_shaders_dx11.*` are kept.
- `shaders_dx11/*_permutations.h`: generated 2026-12-16 with the repo's `tools/sc/FidelityFX_SC.exe` using the backend's DX11 arguments (`-compiler=fxc -T cs_5_0 -E CS -DFFX_HLSL=1 -DFFX_HLSL_5_0=1 -DSPD_NO_WAVE_OPERATIONS`, the base and permutation defines from `src/ffx-fsr2-api/CMakeLists.txt`, `-Od` for RCAS, `-DFFX_HALF=0/1`). HLSL sources are not vendored: RenoDX's CMake compiles every `*.hlsl` under the game folder.
- Compiled into the addon through `upscale_fsr2.hpp` (single translation unit); no CMake changes.

## Local changes
- `shaders/*.h`: the CPU-side and shared headers of `src/ffx-fsr2-api/shaders` at the same commit (`ffx_core*.h`, `ffx_fsr1.h`, `ffx_spd.h`, `ffx_fsr2_*.h`, ...), unmodified. `ffx_fsr2.cpp` includes them for the SPD and RCAS setup code. The `.hlsl`/`.glsl` files are not vendored.
- `dx11/shaders/ffx_fsr2_shaders_dx11.cpp`: the `*_permutations.h` includes point at `../../shaders_dx11/` (upstream finds them through a CMake include path; game folders cannot change CMake). No other vendored file is edited.
- `upscale_fsr2.hpp` includes `ffx_assert.cpp`, `ffx_fsr2.cpp`, `dx11/shaders/ffx_fsr2_shaders_dx11.cpp`, `dx11/ffx_fsr2_dx11.cpp` in that order (the DX11 backend `#define`s `FSR2_MAX_QUEUED_FRAMES`, which `ffx_fsr2.cpp` declares as a variable) and requests `dxguid.lib` through `#pragma comment`.
