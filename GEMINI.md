# AgX Darkroom (`agx-darkroom`) — Engineering Rules & Architecture Invariants

**App Name:** AgX Darkroom  
**Repository:** `agx-darkroom` (Public, **GPL-3.0**)  
**Target Hardware:** Samsung Galaxy S23+ (`SM-S916B`, Snapdragon 8 Gen 2 / Adreno 740, Android 16 / SDK 36)  
**Source of Truth:** [refs/project_proposal_technical_specification.md](refs/project_proposal_technical_specification.md) and [refs/api-probe.md](refs/api-probe.md)

---

## 1. Non-Negotiable Architecture Invariants

1. **Decoupled Core (`film-core/`):**
   - `film-core/` (C++20, Vulkan 1.3 Compute, GLSL `.comp` → SPIR-V) MUST have **zero Android/JNI/Java dependencies**.
   - It builds both as an Android NDK static library (via `android/app/src/main/cpp/jni/`) and as a Windows desktop Vulkan CLI harness (`tools/film-cli/`).
2. **Dual-Format DNG Ingestion (`film-core/dng/`):**
   - Must support **both**:
     1. **1-Channel Bayer CFA DNGs** (`PhotometricInterpretation = 32803`, `SamplesPerPixel = 1`, Uncompressed / Lossless JPEG) via `TinyDNG` + custom Big-Endian `OpcodeList2` (`0xC741`, GainMap opcode ID `9`) parser.
     2. **Samsung Galaxy RAW / Expert RAW DNG 1.7** (`PhotometricInterpretation = 34892` `LinearRaw`, `SamplesPerPixel = 3`, `16-bit`, `Compression = 52546` JPEG-XL) via **`libjxl`** + the same metadata/`OpcodeList2` parser.
   - Never assume `OpcodeList2` goes after demosaicing. Per DNG spec, GainMaps are ALWAYS applied **pre-demosaic** (right after Black/White normalization).
3. **Pass 1 Calibration & Dual WB Modes:**
   - Order: `Black/White normalize → OpcodeList2 GainMap → (CFA only: temp WB gains → Malvar-He-Cutler / Hamilton-Adams Bayer demosaic → undo temp WB) → Camera Native to Linear ACEScg (AP1)` using dual-illuminant `ColorMatrix1/2`, `CameraCalibration1/2`, `ForwardMatrix1/2`, and DNG tag `50730` (`BaselineExposure`, e.g. `+3.0 EV` = `8×` linear gain on S23+ Galaxy RAW).
   - Support two toggleable Darkroom modes:
     - **Assisted / Stock-Native (Default):** Applies `AsShotNeutral` relative to stock native balance (`5500K` daylight vs `3200K` CineStill 800T) + Temp/Tint override sliders.
     - **Pure Analog + CMY Enlarger (Toggle):** Bypasses `AsShotNeutral` into the emulsion and exposes CMY enlarger filtration in Pass 4 before the print curve.
4. **Working Color Space & Buffer Precision:**
   - All compute passes run in **Linear ACEScg (AP1)** to avoid negative-channel clipping before `log10(E)` and Poisson photon sampling.
   - Intermediate pass storage images use **`RGBA16F`** (`VK_FORMAT_R16G16B16A16_SFLOAT`); internal shader math, PRNG, and accumulators MUST stay in **`FP32`**.
   - Soft gamut-map from ACEScg to Display P3 / sRGB only in Pass 4 (`output_transform.comp`).
5. **Pass 3B (Monte Carlo — Max-Honesty Physics) & Adreno 740 TDR Safety:**
   - **Design Philosophy:** Pass 3A (Hybrid) is for fast daily shooting; **Pass 3B (Monte Carlo) is the no-compromises, physics-honest reference simulator** — prioritize maximum physical fidelity over render time. Never blend Pass 3B with Pass 3A (`evalHybrid*`) or artificially couple R/G/B into shared `dLuma` at `Grain = 1.0`.
   - Implement Pass 3B as a **single-pass 3×3 neighborhood-hashed overlapping dye-cloud simulation**: stateless PCG32 PRNG, log-normal crystal radius distribution, exact **Erlang-4 / Gamma(4,1)** Poisson photon arrival threshold ($-\sum_{i=1}^4 \ln u_i \le \lambda$), weight-normalized overlapping Gaussian CMY dye clouds ($w \propto r^2$, `sigma ∈ [0.28, 0.48]` strictly inside 3×3 stencil), 100% independent C/M/Y emulsion layers coupled only via the shared 3×3 DIR coupler matrix, targeting 35mm-scale ~14.7B crystal fidelity (future work can push crystal density even higher toward literal 14.7B unique crystal IDs without TDR risk).
   - **MANDATORY TDR & Driver Guardrails:**
     - Never dispatch a full 12.5 MP Monte Carlo frame in one `vkQueueSubmit`. Chunk Pass 3B into **`128×128` spatial tiles** per submission with fence wait, cancellation check, ROI support, and per-tile `VkQueryPool` GPU timestamps.
     - Always compile shaders with **`glslc --target-env=vulkan1.3 --target-spv=spv1.5 -O`** (plus enable `maintenance4` when supported) so Adreno 740 never hits SPIR-V 1.6 `LocalSizeId` 1/16th-row miscompilation.
   - **Hybrid Parity:** Calibrate Pass 3A (Hybrid) H&D curves via `tools/film-cli` to match Pass 3B's mean tone/color response across all 5 stocks (`Portra 400`, `CineStill 800T`, `Tri-X 400`, `Velvia 50`, `Gold 200`; verified RMSE `0.0081–0.0125` on S23+).
6. **Darkroom Interactivity & Visualizations:**
   - Cache Pass 1 full-res Linear ACEScg in VRAM.
   - Live slider scrubbing runs Passes 2–4 on a **~2 MP screen-sized proxy** (~15–40 ms) using resolution-independent halation/grain units (`mm` / image-fraction). Pinch-to-1:1 zoom computes a crisp full-res viewport ROI tile; Export runs full 12.5 MP.
   - Wire JNI/Vulkan hooks for:
     - **Live Progressive MC Tile Visualization** (per-tile completion callback with `tileRect` + `gpuDurationMs` + active-tile overlay).
     - **Pipeline X-Ray Mode** (inspect intermediate Pass 1–4 buffers: Linear RAW, Halation Map, Emulsion Density, Final Print).
7. **Pass 4 Dual-Format Export (512×512 Tiled HEIF `grid`, No `MediaFormat` P3 Pitfall):**
   - **Display P3 HEIC (512×512 Tiled HEIF `grid`):** Pass 4 outputs **`P010`** (10-bit YUV 4:2:0) from Vulkan → Android HW `MediaCodec` (`512×512` intra tiles) → custom ISOBMFF `grid` muxer (`ispe` `essential = false`, `dimg`, hidden `hvc1` tiles, explicit Display P3 ICC `colr` `prof` + `colr` `nclx` `primaries=12, transfer=13, matrix=6, full_range=1` + `irot` + `Exif`).
     - **Samsung Gallery Hardware Constraint (Verified on S23+):** Samsung Gallery's tiled zoom engine (`SimbaDecoderHeif` / `Maruchi` / `libhevcd`) only decodes 8-bit `HEVCProfileMain` (rejects 10-bit `Main10` with `0x43dd` while HW `c2.qti.hevc.decoder` decodes 10-bit previews). Therefore Darkroom exposes both **`8b` (default, Bayer-dithered from `P010` → `HEVCProfileMain`, full 1:1 Samsung Gallery pinch-to-zoom in Display P3)** and **`10b` (Archival `HEVCProfileMain10` `P010`, `RGBA_1010102` Display P3 for Lightroom/desktop/Google Photos)**.
   - **8-bit sRGB JPEG:** `libjpeg-turbo` with embedded sRGB ICC profile + EXIF.
8. **Phase 2 Direct Camera2 & Viewfinder:**
   - Use **Direct Camera2 API** (not CameraX) for deterministic physical lens IDs, `STATISTICS_LENS_SHADING_MAP_MODE_ON`, paired `RAW_SENSOR` + `TotalCaptureResult` → `DngCreator`, and full manual 3A.
   - **Strict RAW-only lens policy:** Dynamically expose only lenses reporting `REQUEST_AVAILABLE_CAPABILITIES_RAW` on-device (3x telephoto excluded).
   - **Live Viewfinder Shader:** Auto-bake a **33³ 3D LUT** directly from Vulkan Pass 3A+4 (~1 ms on stock switch) and run it + a **Sobel focus-peaking pass** in a native 30fps Vulkan/GLES viewfinder shader.
   - **Capture Modes:** Default **Auto-Develop ON** (async Hybrid develop → 10-bit HEIC to Gallery, one-tap 8-bit sRGB JPEG share/export; background develop **pauses/yields GPU** when entering Darkroom) with toggleable **Virtual Film Roll (OFF)** (DNG + fast thumbnail in Vault only until manual export).

---

## 2. Local Environment & Repo Conventions

- **OS / Shell:** Windows PowerShell 5.1 (avoid bash `&&` / `||` chaining in PowerShell commands).
- **Installed Toolchains:**
  - Android SDK: `%LOCALAPPDATA%\Android\Sdk` (`android-36`, `build-tools 35.0.0/36.0.0`, `ndk/29.0.14206865`, `cmake/3.31.6`, `platform-tools/adb.exe`)
  - Shader Compiler (`glslc`): `%LOCALAPPDATA%\Android\Sdk\ndk\29.0.14206865\shader-tools\windows-x86_64\glslc.exe` (or `%VULKAN_SDK%\Bin\glslc.exe` once Vulkan SDK is installed)
  - Windows build tools: `cmake`, `ninja`, `gh`, `git`, `android` CLI (`android.exe`)
  - Desktop GPU: NVIDIA GeForce RTX 3050 6GB (Vulkan 1.4) + AMD Radeon 760M (Vulkan 1.3)
- **Git / Binary Hygiene:**
  - Keep `refs/dng-samples/*.dng` (80+ MB raw files), build directories (`build/`, `android/.gradle/`, `android/app/build/`, `.cxx/`), and CLI output dumps out of Git via `.gitignore`.
  - Keep `.agents/`, `GEMINI.md`, `LICENSE` (GPL-3.0), and `refs/*.md` tracked in Git.
- **Project Skills:** Check `.agents/skills/` before working on DNG parsing (`dng-inspection`), Vulkan shaders/pipeline (`vulkan-emulsion-pipeline`), or Android HEIC/Camera2 (`android-camera2-heic`).
