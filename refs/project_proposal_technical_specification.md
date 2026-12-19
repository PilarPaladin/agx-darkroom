# AgX Darkroom — Project Proposal & Technical Specification (v2.1)

**App Name:** AgX Darkroom  
**Repository:** `agx-darkroom` (Public, License: **GPL-3.0**)  
**Target Device:** Samsung Galaxy S23+ (`SM-S916B`, Snapdragon 8 Gen 2 / Adreno 740, One UI / Android 16, SDK 36)  
**Scope:** Native Android Camera + Darkroom Application (Photos Only) + Cross-Platform C++20/Vulkan Core  
**Primary Goal:** A personal daily-driver analog film camera and darkroom engineered from first principles using GPU compute physics, doubling as an in-depth systems/graphics engineering portfolio piece.

---

## 1. Executive Summary

Conventional mobile "film filter" applications operate on heavily processed 8-bit sRGB JPEGs, applying static Look-Up Tables (LUTs) and tiled noise overlays after the device ISP has already applied aggressive tone-mapping, edge sharpening, and multi-frame HDR.

This project bypasses the vendor ISP's destructive post-processing by capturing **true 12 MP linear Bayer RAW (`ImageFormat.RAW_SENSOR`)** directly from the Galaxy S23+ sensors via the **Direct Camera2 API** and running a **Vulkan 1.3 Compute** emulsion simulation on the Adreno 740 GPU.

Rather than forcing a binary choice between overly simplified filters and slow brute-force simulations, the engine implements a **Dual-Mode Emulsion Core** in **Linear ACEScg (AP1)** working space:
1. **Hybrid Analytical Mode (~140–175 ms per 12 MP frame; ~18 ms GPU / ~58 ms wall interactive ~2 MP proxy on Adreno 740):** Models macroscopic film optics and chemistry ($\log_{10} E$ characteristic curves numerically calibrated to Monte Carlo's mean response with RMSE `0.0081–0.0125`, 3×3 DIR coupler cross-talk, linear-space optical halation, and resolution-independent density-dependent stochastic grain) for responsive daily shooting and real-time Darkroom adjustments.
2. **Monte Carlo Reference Mode (Max-Honesty Physics — 128×128 tile-chunked, prioritizing physical fidelity over render time):** Executes a pure, uncheated single-pass **3×3 neighborhood-hashed overlapping dye-cloud simulation** (log-normal virtual silver halide crystals, exact **Erlang-4 / Gamma(4,1)** Poisson photon arrival test, weight-normalized $w \propto r^2$ overlapping Gaussian CMY dye clouds strictly inside the 3×3 stencil, 100% independent C/M/Y layers coupled only via the shared 3×3 DIR coupler matrix, zero Hybrid/`dLuma` blending shortcuts). Designed to stay as physically faithful as possible to 35mm film's ~14.7 billion crystal emulsion — currently running `36–80` crystals/cell (`324–720` evals/layer/px, ~12–27B evaluations/frame in ~4.8–7.1 s on Adreno 740) and architected to push crystal density even higher toward literal 14.7B unique crystal IDs without TDR risk.

---

## 2. Hardware Capabilities & Verified Device Constraints

Hardware probing via the Android Camera2 API on the target Galaxy S23+ (`SM-S916B`, Android 16, SDK 36 — see [api-probe.md](api-probe.md)) confirmed the following baselines:

### 2.1 Camera2 API Capabilities (Rear Logical Camera ID `0`)
* **Hardware Support Level:** `LEVEL_3` (Full RAW + YUV/Private reprocessing).
* **Confirmed Capabilities:** `RAW` (`ImageFormat.RAW_SENSOR`), `MANUAL_SENSOR`, `READ_SENSOR_SETTINGS`, `MANUAL_POST_PROCESSING`, `LOGICAL_MULTI_CAMERA`, `DYNAMIC_RANGE_TEN_BIT`, `STREAM_USE_CASE`, and `BURST_CAPTURE`.
* **Native Main Sensor Resolution:** `4080 × 3060` (4:3, ~12.48 MP) with Optical Image Stabilization (`Optical`).
* **Secondary Sensors (`0.6x` Ultrawide, `Front` Selfie) — Strict RAW-Only Policy:** Secondary physical cameras (`[2, 5, 6]`) and Front (`1`) are probed dynamically at runtime. Only lenses that genuinely expose `REQUEST_AVAILABLE_CAPABILITIES_RAW` are enabled in the lens switcher so the engine remains 100% linear Bayer RAW. *(3x telephoto is explicitly excluded from app scope).*
* **Exposure & Focus Controls:** Manual exposure time, manual ISO sensitivity, `AE Lock`, `AWB Lock`, Exposure Compensation range `[-20, 20]` in `1/10` EV steps (`-2.0` to `+2.0` EV), and `Manual focus` (diopter control).

### 2.2 Known Hardware & Software Constraints (and Mitigations)
* **Logical Multi-Camera Routing:** Rear Camera `0` wraps physical camera IDs `[2, 5, 6]`. Using **Direct Camera2 API**, streams explicitly bind target physical camera IDs (`OutputConfiguration.setPhysicalCameraId`) or lock logical zoom to `1.0x`, with `STATISTICS_LENS_SHADING_MAP_MODE_ON` enabled for paired `DngCreator` capture.
* **No Video Pipeline:** Scope is strictly limited to **still photography**. Streaming 30 fps uncompressed 12 MP Bayer RAW through multi-pass Vulkan compute and Monte Carlo shaders is out of scope due to thermal throttling, memory bandwidth, and battery constraints.
* **Adreno 740 GPU Watchdog (TDR) Protection:** Android's Qualcomm `kgsl` kernel driver resets long-running compute submissions (~2–5s) with `VK_ERROR_DEVICE_LOST`. Pass 3B (Monte Carlo) is strictly dispatched in **128×128 spatial tile chunks** (~50–150 ms per `vkQueueSubmit`) with per-tile fences, cancellation checks, ROI support, and `VkQueryPool` timestamp telemetry.
* **Memory Constraints for Microscopic Simulation:** Simulating ~14.7 billion individual silver halide crystals across a 12.5 MP frame cannot be materialized in device RAM (~14.7 GB required vs. 8 GB physical RAM). Pass 3B runs **statelessly in GPU registers** using deterministic coordinate-seeded PRNGs (PCG/Philox) across a 3×3 neighborhood of virtual micro-cells.
* **DNG Lens Shading & Dual-Format DNG Support (`OpcodeList2` + DNG 1.7 JPEG-XL):**
  * **True Bayer CFA DNGs (`PhotometricInterpretation = 32803`, `SamplesPerPixel = 1`, Uncompressed / Lossless JPEG):** Produced by our Phase 2 Direct Camera2 `DngCreator` and standard Camera2 RAW apps. Embeds radial lens shading in DNG tag `0xC741` (`OpcodeList2` GainMap, opcode ID `9`), which per the DNG spec MUST be applied **before Bayer demosaicing**.
  * **Samsung Expert RAW / Galaxy RAW DNG 1.7 (`PhotometricInterpretation = 34892` `LinearRaw`, `SamplesPerPixel = 3`, `BitsPerSample = 16`, `Compression = 52546` JPEG-XL):** Confirmed via inspection of the 3 sample captures in `refs/dng-samples/` (`ProfileName: Embedded Galaxy RAW`, `DNGVersion = 1.7.0.0`, `4000 × 3000`, dual-illuminant `ColorMatrix1/2` & `ForwardMatrix1/2`, identity `1×1` `OpcodeList2` GainMaps). `film-core/dng/` bundles **`libjxl`** alongside `TinyDNG` + our custom `OpcodeList2` parser so Pass 1 seamlessly ingests both Bayer CFA DNGs (running Bayer demosaic) and Samsung DNG 1.7 JPEG-XL `LinearRaw` DNGs (bypassing Bayer demosaic while applying GainMap if non-identity + color matrices → Linear ACEScg).
* **Negative Storage Footprint:** Uncompressed 12 MP `.dng` negatives consume roughly **24–25 MB per shot** (~1 GB per 40 frames), requiring an automated `WorkManager` purge policy.

---

## 3. System Architecture, Repo Layout & Technology Stack

The native engine is decoupled from Android/JNI so it builds both as an Android NDK library and as a fast desktop Windows Vulkan CLI test harness:

```text
agx-darkroom/
├── LICENSE             # GNU General Public License v3.0 (GPL-3.0)
├── GEMINI.md           # Workspace architectural rules & invariants for coding agents
├── .agents/skills/     # Project-specific agent skills (DNG inspection, Vulkan pipeline, Android Camera2/HEIC)
├── film-core/          # Platform-agnostic C++20 / Vulkan 1.3 Compute engine
│   ├── dng/            # TinyDNG + libjxl (DNG 1.7 JPEG-XL) + custom OpcodeList2 (0xC741) GainMap parser
│   ├── shaders/        # GLSL .comp shaders compiled to SPIR-V (Passes 1–4, 3D LUT baker)
│   ├── pipeline/       # Vulkan compute graph, 128x128 tile scheduler, Pass 1 cache, X-Ray hooks
│   └── stocks/         # FilmStockUBO definitions & MC-calibrated Hybrid curve parameters
├── tools/
│   └── film-cli/       # Windows Vulkan CLI harness (DNG validation, X-Ray PNG dumps, Hybrid-vs-MC parity)
├── android/            # Android 16 (SDK 36) Gradle project ("AgX Darkroom")
│   ├── app/src/main/cpp/jni/  # Thin JNI bridge (buffer handoff, tile callbacks, HW MediaCodec/libheif)
│   └── app/src/main/java/     # Kotlin, Jetpack Compose Darkroom, Direct Camera2, Room Vault, WorkManager
└── refs/               # Technical specs, Camera2 API probe logs, local calibration .dng samples (gitignored)
```

* **UI & App Layer:** Kotlin, Jetpack Compose (pure-black One UI ergonomic theme), Material 3.
* **Camera Capture Layer:** **Direct Camera2 API** (physical camera ID routing, `RAW_SENSOR` + `TotalCaptureResult` → `DngCreator`, full manual 3A controls, GPU preview `Surface` for native Vulkan/GLES 30fps preview shader with auto-baked 33³ 3D LUT and Sobel focus peaking).
* **Native & GPU Compute Layer:** C++20, Vulkan `1.3` Compute Pipelines (GLSL `.comp` → SPIR-V), `RGBA16F` intermediate pass buffers with `FP32` internal shader math, `VkQueryPool` hardware timestamp telemetry.
* **RAW & Image I/O:**
  * **Input:** `TinyDNG` (header-only C++) + **`libjxl`** (for DNG 1.7 `Compression = 52546` JPEG-XL `LinearRaw`) + custom C++ `OpcodeList2` (`0xC741`) binary GainMap parser.
  * **10-bit Wide-Gamut Export:** Vulkan `P010` output → Android hardware `MediaCodec` HEVC Main10 encoder → `libheif` / custom ISOBMFF container muxer writing explicit Display P3 ICC profile (`colr` `prof`) / `nclx` (`primaries=12, transfer=13`) + EXIF metadata.
  * **8-bit Web/Social Export:** `libjpeg-turbo` for 8-bit sRGB JPEG with embedded sRGB ICC profile + EXIF metadata.
* **Persistence & Background Tasks:** Room / SQLite for negative roll indexing and edit parameters; `WorkManager` for scheduled `.dng` auto-purging and background auto-development (which pauses/yields GPU VRAM whenever the user enters the Darkroom).

---

## 4. Physics & Chemistry Compute Pipeline

All passes operate in **Linear ACEScg (AP1)** (`RGBA16F` storage images, `FP32` shader registers) to avoid negative-channel clipping on saturated neon/foliage colors before `log10(E)` and Poisson photon sampling. Both emulsion modes share Passes 1, 2, and 4 via a unified `FilmStockUBO`:

```text
[ .DNG Input (TinyDNG + libjxl for DNG 1.7 JXL + custom OpcodeList2 parser) ]
      │
      ▼
┌─────────────────────────────────────────────────────────────────────────┐
│ Pass 1: Linear Calibration & Demosaic (demosaic.comp) [Cached in VRAM]  │
│ • Black/White level normalization                                       │
│ • OpcodeList2 GainMap lens-shading correction (PRE-demosaic, DNG spec)  │
│ • Bayer CFA (32803): Temp WB -> Malvar-He-Cutler / Hamilton-Adams ->    │
│   undo temp WB  |  LinearRaw (34892): bypass Bayer demosaic             │
│ • Camera Native -> Linear ACEScg (ForwardMatrix/ColorMatrix1/2)         │
│ • Illuminant routing:                                                   │
│   - Assisted (Default): AsShotNeutral vs Stock Native (5500K / 3200K)   │
│     + Darkroom Temp/Tint sliders                                        │
│   - Pure Analog (Toggle): Raw scene illuminant directly into stock      │
└─────────────────────────────────────────────────────────────────────────┘
      │  [X-Ray Hook 1: Linear RAW]
      │  (Interactive Darkroom downsamples once to ~2 MP proxy; 1:1 zoom uses full-res ROI tile)
      ▼
┌─────────────────────────────────────────────────────────────────────────┐
│ Pass 2: 3D Optical Halation (halation.comp)                             │
│ • Linear highlight threshold extraction (resolution-independent radius) │
│ • Multi-radius separable exponential PSF scatter                        │
│ • Red/Green bottom-layer back-reflection injection                      │
└─────────────────────────────────────────────────────────────────────────┘
      │  [X-Ray Hook 2: Halation Map]
      ├─────────────────────────────────┬─────────────────────────────────┐
      ▼ (Hybrid: ~15-40ms proxy / ~1-2s full) ▼ (MC: 128x128 tiles, ~15-30s full)
┌─────────────────────────────────┐ ┌─────────────────────────────────────┐
│ Pass 3A: Hybrid Emulsion        │ │ Pass 3B: Monte Carlo Crystal Sim    │
│ • log10(E) conversion           │ │ • Single-pass 3x3 neighborhood hash │
│ • Per-channel H&D curves        │ │   (stateless PCG/Philox PRNG)       │
│   (calibrated to Pass 3B mean)  │ │ • Log-normal crystal size dist.     │
│ • 3x3 DIR coupler matrix        │ │ • Poisson photon arrivals &         │
│ • Resolution-independent        │ │   4-photon latent image threshold   │
│   density-driven grain          │ │ • Overlapping Gaussian CMY dye      │
│                                 │ │   clouds + shared DIR coupling      │
│                                 │ │ • Per-tile callback + VkQueryPool   │
└─────────────────────────────────┘ └─────────────────────────────────────┘
      │  [X-Ray Hook 3: Emulsion Density]       │
      └────────────────────┬────────────────────┘
                           ▼
┌─────────────────────────────────────────────────────────────────────────┐
│ Pass 4: Enlarger, Print & Gamut Output (output_transform.comp)          │
│ • Optional CMY Enlarger Filtration (exposed in Pure Analog mode)        │
│ • Characteristic print/scanner tone curve & soft ACEScg gamut mapping   │
│ • [X-Ray Hook 4: Final Print]                                           │
│ • Multi-target output:                                                  │
│   1. Display / Proxy RGBA16F or RGBA8 (Display P3 Compose surface)      │
│   2. 10-bit P010 -> HW MediaCodec HEVC Main10 -> Display P3 HEIC        │
│   3. 8-bit sRGB -> libjpeg-turbo JPEG (with sRGB ICC + EXIF)            │
└─────────────────────────────────────────────────────────────────────────┘
```

---

## 5. Initial Film Stock Profiles (`FilmStockUBO`)

Five distinct emulsions are parameterized within the shared shader architecture (with Hybrid H&D curves numerically calibrated against each stock's Monte Carlo mean response for accurate split-screen parity):

| Film Stock | Process | Native Balance | Optical Halation | Sensitometry & Color Chemistry | Grain Structure |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Kodak Portra 400** | C-41 Color Negative | 5500K Daylight | Low (intact anti-halation backing) | Gentle shadow toe, extended highlight latitude, subtle warm skin-tone DIR bias | Fine, low-contrast midtone clumping |
| **CineStill 800T** | Remjet-Stripped Cinema | **3200K Tungsten** | **High** (strong red/orange PSF glow around speculars) | Tungsten-balanced native white point, cool daylight cast / neutral tungsten, high highlight bloom | Medium-coarse cinema grain |
| **Kodak Tri-X 400** | Panchromatic B&W | 5500K Daylight | Low | Steep midtone silver density slope, pronounced S-curve shoulder, monochrome output | Gritty, high-acutance cubic crystal clumps |
| **Fujifilm Velvia 50** | E-6 Reversal (Slide) | 5500K Daylight | Very Low | High gamma, narrow dynamic range (rapid shadow/highlight roll-off), deep dye saturation | Ultra-fine, tight reversal dye clouds |
| **Kodak Gold 200** | C-41 Consumer Negative | 5500K Daylight | Low–Moderate | Warm golden-yellow highlight bias, punchier midtone contrast than Portra | Medium nostalgic consumer grain |

---

## 6. Product & UX Specifications

### 6.1 Non-Destructive Negative Vault & Capture Modes
* **Private Negative Vault:** Captured `.dng` files are always stored privately inside `context.filesDir/negatives/` and indexed in Room/SQLite alongside capture metadata and active stock parameters. Users can re-develop any shot across all 5 stocks or compare Hybrid vs. Monte Carlo without re-shooting.
* **Toggleable Capture Workflow:**
  * **Auto-Develop ON (Default):** Shutter immediately saves the `.dng` to the Vault and enqueues an asynchronous Hybrid develop job (~1–2s) that writes one clean **10-bit Display P3 HEIC** to the public Gallery (`MediaStore`), with one-tap **8-bit sRGB JPEG** share/export from the Darkroom/Vault (plus a setting to swap default format). Background auto-develop jobs automatically **pause/yield** when the user enters the Darkroom so they never contend for Adreno 740 VRAM.
  * **Virtual Film Roll Mode (Auto-Develop OFF):** Shutter saves only the `.dng` + fast thumbnail into the Vault; nothing writes to the public Gallery until manually reviewed and exported from the Darkroom.
* **Auto-Purge Policy:** Configurable `WorkManager` job automatically deleting unpinned `.dng` files older than a chosen threshold (7 / 14 / 30 days) or above a storage cap, while retaining exported Gallery photos.

### 6.2 Darkroom Interactivity & Engineering Visualizations
* **Real-Time Scrubbing & 1:1 Inspection:** Cached Pass 1 linear ACEScg buffer feeds a ~2 MP screen-sized proxy (~15–40 ms) during slider drags (Push/Pull EV, Halation, Grain, Temp/Tint or CMY Enlarger) using resolution-independent spatial parameters. Pinching to 1:1 zoom computes a crisp full-res viewport ROI tile; Export processes the full 12.5 MP frame.
* **Live Progressive Monte Carlo Visualization:** Per-tile Vulkan/JNI completion callbacks (`tileRect`, `gpuDurationMs`) stream completed 128×128 tiles directly into the Darkroom canvas with an optional active-tile overlay and live millisecond/thermal telemetry graph.
* **Pipeline X-Ray Mode:** Optional inspection toggle exposing intermediate buffers across Passes 1–4 (**Linear RAW**, **Halation Map**, **Emulsion Density**, **Final Print**).
* **WB / Color Head Mode Toggle:** Defaults to **Assisted (Stock-Native)** with Temp/Tint sliders; toggles to **Pure Analog + CMY Enlarger** (bypassing `AsShotNeutral` into the emulsion and exposing C/M/Y optical enlarger filtration in Pass 4).

### 6.3 Phase 2 Viewfinder Controls
* **Real-Time Preview Shader:** On stock selection, the Vulkan engine auto-bakes a **33³ 3D LUT** directly from Pass 3A + Pass 4 (~1 ms) and applies it alongside a **Sobel focus-peaking pass** in a native 30fps Vulkan/GLES viewfinder shader.
* **Default Mode (Point-and-Shoot):** Minimalist pure-black viewfinder displaying verified RAW-capable lenses only, active film roll selector, tap-to-focus/meter reticle, EV compensation slider (`-2.0` to `+2.0` EV), and shutter trigger.
* **Collapsible Manual Drawer:** Expandable drawer exposing Direct Camera2 manual shutter speed, analog ISO sensitivity, and manual focus distance with live focus peaking.

---

## 7. Phased Implementation Roadmap

### Phase 1A: Cross-Platform `film-core`, CLI Harness & Hybrid Darkroom
1. Scaffold `film-core/` (C++20, Vulkan 1.3, GLSL→SPIR-V) and `tools/film-cli` (Windows Vulkan CLI).
2. Implement `.dng` ingestion via `TinyDNG` + custom `OpcodeList2` (`0xC741`) GainMap parser and validate on S23+ calibration samples in `refs/dng-samples/`.
3. Build and validate the 4-pass **Hybrid Compute Pipeline** in Linear ACEScg (`demosaic`, `halation`, `emulsion_hybrid`, `output_transform`) with Pass 1 caching, ~2 MP proxy + 1:1 ROI tile support, Assisted vs Pure Analog + CMY Enlarger modes, and Pipeline X-Ray hooks.
4. Build the Android 16 Jetpack Compose Darkroom screen + thin JNI bridge, Vulkan `P010` → HW `MediaCodec` HEVC Main10 → Display P3 HEIC muxer, and `libjpeg-turbo` sRGB JPEG export.

### Phase 1B: Monte Carlo Crystal Engine, Parity Calibration & Telemetry
1. Implement `emulsion_montecarlo.comp` (single-pass 3×3 neighborhood-hashed overlapping dye clouds + shared DIR coupling) scheduled in **128×128 spatial tiles** with fence/cancel support and `VkQueryPool` timestamps.
2. Use `tools/film-cli` to numerically calibrate Pass 3A (Hybrid) H&D curves to match Pass 3B (Monte Carlo) mean tone/color response across all 5 stocks.
3. Build the interactive Darkroom split-screen wipe UI, live progressive MC tile overlay, and per-tile GPU timing/thermal telemetry charts.

### Phase 2: Direct Camera2 RAW Viewfinder & Negative Vault
1. Implement **Direct Camera2 API** capture (`RAW_SENSOR` + `STATISTICS_LENS_SHADING_MAP_MODE_ON` + `DngCreator`) with dynamic RAW-only lens discovery (`1x` and any verified RAW secondary lens).
2. Implement the auto-baked 33³ 3D LUT + Sobel focus-peaking native viewfinder shader and collapsible manual 3A drawer.
3. Build the Room-backed Negative Vault UI (re-develop, pin/protect negative, toggle Auto-Develop vs Virtual Film Roll with Darkroom GPU-yield priority) and `WorkManager` auto-purge scheduling.

---

## 8. Pre-Development Verification Checklist
* [x] Probe Rear Logical Camera `0` on `SM-S916B` (Android 16 / SDK 36) — confirmed `LEVEL_3`, `RAW`, `MANUAL_SENSOR`, `4080×3060`, physical IDs `[2, 5, 6]`.
* [ ] Probe remaining Camera2 IDs (`1` Front, physical IDs `2`, `5`, `6`) to confirm exact `RAW_SENSOR` availability, Bayer CFA pattern (`RGGB`), analog ISO bounds, and minimum focus distances.
* [x] Capture 3 calibration `.dng` negatives (`refs/dng-samples/`) — inspected and confirmed Samsung Galaxy RAW DNG 1.7 (`4000×3000`, `LinearRaw` `34892`, JPEG-XL `52546`, dual-illuminant `ColorMatrix`/`ForwardMatrix`, identity `OpcodeList2`). *(Optional bonus: capture 1 true 1-channel Bayer CFA `32803` `.dng` via Camera2/OpenCamera to unit-test the Bayer demosaic + non-identity radial GainMap path before Phase 2.)*
* [x] Verify Adreno 740 Vulkan extensions (`maintenance4` + `--target-spv=spv1.5` avoiding SPIR-V 1.6 `LocalSizeId` miscompilation, `VkPhysicalDeviceLimits::timestampPeriod`), DNG `BaselineExposure` (`+3.0 EV` on S23+ Galaxy RAW), hardware `MediaCodec` `P010` HEVC Main10 (`c2.qti.hevc.encoder` up to 8192×8192), and Samsung Gallery `512×512` HEIF `grid` zoom compatibility (`8b` Main default for Gallery `Maruchi`/`libhevcd` zoom + `10b` Main10 archival toggle).

---

## 9. Session Checkpoint & v3.0 Overhaul Plan (Resume Here)
* **Current State (`main` @ `e58cd0f`):**
  * Phases 1A, 1B, and 2 implemented, verified on Galaxy S23+ (`26/26 dng_test`, `8/8` SPIR-V 1.5 shaders, `20/20` JUnit tests, live Samsung Gallery `8b P3` `37 ms` zoom verified, 0 TDR).
  * Sensor radiometry (`inpaint opposed` highlight recovery, `ActiveArea`, `AnalogBalance`, `LinearizationTable`, physical `TotalCaptureResult` + analog ISO cap), pure **3-stratum Nutting/Beer-Lambert** Monte Carlo (`108–162` crystals/cell, zero `evalHybrid*`, `RMSE 0.0058–0.0141`, 11–12+ stop latitude), Pass 3C **spatial DIR Mackie-line diffusion**, true subtractive CMY enlarger + CIE D55 Pure Analog, AgX RA-4/2383 print look + optical turbidity, and **35mm default framing (`23/28/35/50mm` + pinch zoom)** are all live on `main`.
* **Next Session — Execute [overhaul_v3_blueprint.md](overhaul_v3_blueprint.md):**
  1. Launch the pre-assigned 5-worker swarm (`ui-researcher`, `vulkan-engineer`, `android-camera-data`, `android-ui-oneui`, `verifier`).
  2. Deliver **full-frame coupled depth + kinetics layer-by-layer Monte Carlo** (replacing spatial tile-slicing animation), **Camera-first launch & Virtual-only Film Roll** (true inverted negative contact sheet + `NEG`/`POS` toggle + direct Quick/MC Gallery Save + `OrientationEventListener` auto-rotate EXIF + Room v3 per-negative edit recipes), and the **Samsung One UI native UI/UX overhaul** (~72% photo canvas, single bottom tool bar, One UI tick-ruler dials, legitimate open-source rounded-stroke icons; app icon left untouched).
