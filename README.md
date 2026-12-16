# AgX Darkroom

**AgX Darkroom** is an open-source, first-principles analog film camera and darkroom engineered around **Vulkan 1.3 Compute** and the **Direct Camera2 API** (targeted at Samsung Galaxy S23+ / Snapdragon 8 Gen 2 / Adreno 740, Android 16 / SDK 36).

Instead of applying static LUTs and tiled noise to 8-bit ISP-processed JPEGs, AgX Darkroom ingests linear **12 MP Bayer CFA (`RAW_SENSOR`)** and **Samsung DNG 1.7 JPEG-XL `LinearRaw`** negatives directly into a **Linear ACEScg (AP1)** compute pipeline with two selectable emulsion solvers:

- **Pass 3A — Hybrid Analytical Mode (Fast Daily Shooting):** Resolution-independent optical halation, Monte Carlo-calibrated $\log_{10} E$ H&D characteristic curves (RMSE `0.0081–0.0125`), 3×3 DIR coupler cross-talk, and density-dependent stochastic grain (~18 ms GPU / ~58 ms wall ~2 MP proxy; ~140–175 ms full 12 MP on Adreno 740).
- **Pass 3B — Monte Carlo Reference Mode (Max-Honesty Physics):** No-compromises, physics-honest silver halide simulation — stateless single-pass 3×3 neighborhood-hashed overlapping dye clouds (log-normal crystal radii, exact Erlang-4 / Gamma(4,1) Poisson photon arrival threshold, weight-normalized $w \propto r^2$ dye clouds, 100% independent C/M/Y emulsion layers coupled only via 3×3 DIR inhibition, zero Hybrid blending shortcuts) scheduled in **128×128 spatial tiles** (Adreno 740 TDR-safe) with `VkQueryPool` GPU telemetry and live progressive rendering (~4.8–7.1 s full 12 MP at 324–720 crystal evals/layer/px, extendable toward literal 14.7B unique 35mm crystal density without TDR risk).

## Film Stocks
- **Kodak Portra 400** (C-41, 5500K)
- **CineStill 800T** (Remjet-stripped cinema, 3200K tungsten, high halation)
- **Kodak Tri-X 400** (Panchromatic B&W, 5500K)
- **Fujifilm Velvia 50** (E-6 slide, 5500K)
- **Kodak Gold 200** (C-41 consumer negative, 5500K)

## Architecture
- [`film-core/`](film-core/) — Platform-agnostic C++20 / Vulkan 1.3 Compute engine (zero Android/JNI dependencies): dual DNG ingestion (`TinyDNG` + `libjxl` + Big-Endian `OpcodeList2` GainMap parser), GLSL compute shaders (Passes 1–4 + 33³ 3D LUT baker), tile scheduler, Pass 1 VRAM cache, and Pipeline X-Ray hooks.
- [`tools/film-cli/`](tools/film-cli/) — Desktop/CLI Vulkan harness for DNG validation, X-Ray stage dumps, and numerical Hybrid-vs-Monte Carlo H&D parity calibration.
- [`android/`](android/) — Android 16 (SDK 36) Jetpack Compose pure-black Darkroom, Direct Camera2 strict RAW-only viewfinder (auto-baked 33³ 3D LUT + Sobel focus peaking), Room Negative Vault + `WorkManager` auto-purge, 10-bit Display P3 HEIC export (`P010` → HW `MediaCodec` HEVC Main10 → ISOBMFF Display P3 ICC/`nclx` + EXIF), and 8-bit sRGB JPEG export (`libjpeg-turbo`).
- [`refs/`](refs/) — Technical specification (`v2.1`) and Galaxy S23+ Camera2 API probe baseline.

## License
Licensed under the **GNU General Public License v3.0** — see [LICENSE](LICENSE).
