---
name: vulkan-emulsion-pipeline
description: >-
  Author, compile, profile, and calibrate the Vulkan 1.3 Compute film emulation
  pipeline (Passes 1–4, 128x128 Monte Carlo tile scheduler, Pipeline X-Ray hooks,
  and Hybrid-vs-MC parity) in film-core/ and tools/film-cli/.
---

# Vulkan 1.3 Film Emulsion Compute Pipeline Runbook

Use this skill when building or modifying GLSL compute shaders (`film-core/shaders/`), `FilmStockUBO` definitions, the tile scheduler, or `tools/film-cli/`.

## 1. Shader Compilation & UBO Discipline

- Compile all `.comp` shaders to SPIR-V (`--target-env=vulkan1.3`) at CMake configure/build time via `glslc`:
  - Windows fallback if `VULKAN_SDK` is unset: `%LOCALAPPDATA%\Android\Sdk\ndk\29.0.14206865\shader-tools\windows-x86_64\glslc.exe`
- Enforce strict **`std140`** alignment on `FilmStockUBO` with `static_assert(sizeof(FilmStockUBO) % 16 == 0)` and `alignas(16)` on every `vec3`/`vec4`/matrix member in C++.
- Keep all intermediate pass storage images as **`VK_FORMAT_R16G16B16A16_SFLOAT`** (`rgba16f`), while keeping internal math, `log10(E)`, PSF accumulation, and PRNG state strictly in **`float` / `uint` (FP32 / 32-bit)**.

## 2. Linear ACEScg (AP1) Working Space & Illuminant Routing

- Pass 1 outputs scene-referred **Linear ACEScg (AP1)** normalized around mid-gray (`0.18`).
- Clamp tiny negative matrix noise to `max(rgb, 0.0)` only *after* converting to ACEScg (where real-world scene colors rarely go negative).
- **Illuminant Routing (Pass 1 → Pass 2):**
  - **Assisted Mode (Default):** Chromatically adapt `AsShotNeutral` to the stock's native illuminant (`5500K` for Portra/Tri-X/Velvia/Gold; `3200K` for CineStill 800T) + apply user Darkroom Temp/Tint multipliers.
  - **Pure Analog Mode (Toggle):** Skip `AsShotNeutral` adaptation so the raw physical illuminant exposes the stock directly; apply Darkroom CMY Enlarger filtration in Pass 4 right before the print tone curve.

## 3. Resolution-Independent Spatial Parameters

Because interactive Darkroom scrubbing uses a **~2 MP proxy** while Export & 1:1 ROI zoom use **12.5 MP full-res**:
- Never hardcode halation blur radii or grain scales in raw pixels.
- Express radii/grain pitch as a fraction of the image short edge (`min(width, height)`) or physical 35mm sensor width (`36 mm`), converting to pixel units via push constants (`pixelScale = min(fullWidth, fullHeight) / float(min(curWidth, curHeight))`).

## 4. Pass 3B (Monte Carlo) — 3×3 Neighborhood Hash & 128×128 Tile Chunking

- **TDR Safety:** Dispatch Pass 3B strictly in **`128×128` spatial tiles** (push constants: `tileOriginX`, `tileOriginY`, `tileWidth`, `tileHeight`). Submit 1 tile (or a tiny batch calibrated to <150 ms) per `vkQueueSubmit`, wait on `VkFence`, check atomic `cancelRequested`, and invoke the tile-completion callback with `{tileRect, gpuDurationMs}` read from `VkQueryPool`.
- **Single-Pass 3×3 Neighborhood Dye Clouds:**
  - Divide the frame into virtual crystal micro-cells; for each output pixel `(x, y)`, iterate over the 3×3 neighborhood of adjacent micro-cells `(cx + dx, cy + dy)` for `dx, dy ∈ {-1, 0, +1}`.
  - Seed a stateless 32-bit PCG/Philox PRNG deterministically from `(cellX, cellY, layerIdx, crystalIdx, stockSeed)`.
  - Sample log-normal crystal radius `r`, compute effective capture area `A ∝ r²`, sample Poisson photon arrivals `k ~ Poisson(E_layer * sensitivity * A)`, test latent image threshold `k >= 4` (or stock-specific threshold), and accumulate a Gaussian dye cloud weight `exp(-dist² / (2 * sigma(r)²))` into pixel `(x, y)`.
  - Apply the stock's shared **3×3 DIR coupler inhibition matrix** across the accumulated C/M/Y dye densities before outputting to Pass 4.

## 5. Hybrid-vs-MC Parity Calibration (`tools/film-cli`)

Before locking any stock's `FilmStockUBO`:
1. Generate a synthetic 16-stop linear exposure wedge (`.exr`/float ramp from `-8 EV` to `+8 EV`) inside `tools/film-cli --calibrate-stock <name>`.
2. Run Pass 3B (Monte Carlo) across each exposure patch and record the spatial mean C/M/Y density per stop.
3. Fit Pass 3A's analytical H&D curve parameters (`dMin`, `dMax`, `gamma`, `toe`, `shoulder`, `logEOffset`) to minimize MSE against Pass 3B's mean curve so split-screen comparisons match in macro exposure and color.

## 6. Pipeline X-Ray Verification

`tools/film-cli` and the JNI bridge MUST expose an `XRayStage` enum (`FINAL`, `PASS1_LINEAR_RAW`, `PASS2_HALATION_MAP`, `PASS3_EMULSION_DENSITY`) allowing instant inspection/dumping of each stage with a consistent display-transform visualizer.
