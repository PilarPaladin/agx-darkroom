# AgX Darkroom — v3.0 Overhaul Blueprint (One UI Identity, True Film Roll & Layer-by-Layer Physics)

**Status:** Design Locked (via `/grill-me`, ready for immediate next-session swarm execution)  
**Baseline Commit:** `e58cd0f` on `main`  
**Target Device:** Samsung Galaxy S23+ (`SM-S916B`, Snapdragon 8 Gen 2 / Adreno 740, Android 16 / SDK 36)  
**License:** GPL-3.0 (all bundled third-party icon assets MUST be Apache-2.0 / MIT / CC0 with attribution)

---

## 1. Locked Product & UX Decisions

### 1.1 Launch Flow & Removal of Auto-Develop
- **Camera-First Launch:** App opens immediately into the **Camera** screen (no persistent bottom navigation bar on Camera).
- **Virtual Film Roll Only:** Remove `Auto-Develop` completely (no background Gallery auto-export on shutter press). Every RAW capture saves its full linear `.dng` privately into `context.filesDir/negatives/` and enqueues a lightweight negative thumbnail job only.
- **Native Samsung Camera Navigation:** A circular **Film Roll** thumbnail sits beside the tactile shutter button (mirroring Samsung Camera). Tapping it opens **Film Roll**; tapping any shot opens **Darkroom**.

### 1.2 Camera Auto-Rotate (Portrait & Landscape EXIF + UI)
- Attach an Android `OrientationEventListener` (`0° / 90° / 180° / 270°` with hysteresis) to `CameraViewfinderScreen` & `Camera2RawController`.
- **UI:** Smoothly animate rotation (`animateFloatAsState`) of all Camera icons/pills in place without tearing down the Camera2/GLES session (identical to Samsung Camera).
- **Capture EXIF:** Combine `sensorOrientation` + `deviceOrientation` (`(sensorOrientation ± deviceRotation + 360) % 360`) before calling `DngCreator.setOrientation(...)` so landscape photos open upright in Film Roll, Darkroom, and Samsung Gallery.
- **Framing Default:** Keep **35mm (`1.52×` non-destructive linear RAW crop)** as rear `1x` default with `23mm · 28mm · 35mm · 50mm` pills + pinch-to-zoom (`1×–3×`).

### 1.3 "Film Roll" (Accurate Physical Negative Lightbox Contact Sheet)
- Rename Vault → **Film Roll**.
- **True Physical Negative Thumbnails (Fixing v2 Positive-Only Thumbnails):**
  - Previously `AutoDevelopWorker` generated `XRayStage.FINAL` (positive prints).
  - Replace with **`NegativeThumbnailWorker`** generating the true **physical negative thumbnail** via `XRayStage.PASS3_EMULSION_DENSITY` (**inverted orange-masked C-41 negative** for Portra 400 / CineStill 800T / Gold 200, **silver B&W negative** for Tri-X 400, and **positive E-6 slide transparency** for Velvia 50) PLUS a cached positive preview (`XRayStage.FINAL`).
  - Provide a **1-tap Lightbox Toggle (`NEG` / `POS`)** in the Film Roll header so users can inspect authentic film strips or flip to positive previews instantly.
- **Direct Save to Gallery from Film Roll:**
  - Every Film Roll item / quick-viewer exposes:
    1. **Quick Save (`Hybrid · 8b P3 HEIC`)** — fast ~150 ms Gallery-zoomable Display P3 HEIC.
    2. **Develop Full Physics (`Monte Carlo · 8b P3 HEIC`)** — full 3-stratum Nutting/Beer-Lambert + spatial DIR Monte Carlo export with clean progress indicator.
    3. **Share (`8b sRGB JPEG`)** — `libjpeg-turbo` with sRGB ICC + EXIF.
    4. **Edit in Darkroom**, **Pin/Protect**, and **Delete** (preserving `AutoPurgeWorker` for unpinned negatives).
- **Per-Negative Edit Recipe Persistence (Room v3):**
  - Persist full `DarkroomControlsState` per negative in `NegativeEntity` (`stockId`, `wbMode`, `exposureEv`, `halationStrength`, `grainStrength`, `tempShiftK`, `tintShift`, `enlargerC/M/Y`, `cropFactor`, `emulsionMode`) so re-opening any shot restores its exact darkroom state.

### 1.4 Darkroom Editor Overhaul (Samsung Gallery Photo Editor Native One UI)
- **Photo-First Canvas (~72% Screen Real Estate):**
  - Clean minimal top bar (`Back`, active filename/stock pill, `Split`, `X-Ray`, `Export` menu with `8b P3` / `10b P3` / `sRGB JPEG`).
  - **Zero stacked slider clutter over the photo.**
- **Single Bottom One UI Tool Bar (One Compact Tray Open at a Time):**
  - Bottom horizontal icon bar with 5–6 crisp One UI icons opening **ONE** compact rounded `#17171A` tray (`~110–130 dp` height) directly above the bar:
    1. **`Stocks`** — Compact horizontal film roll strip (smaller sleek One UI chips for Portra 400, 800T, Tri-X 400, Velvia 50, Gold 200).
    2. **`Light`** — Custom One UI **horizontal tick-mark ruler dial** with subtle haptic detents for Push/Pull EV (`-3.0 .. +3.0 EV`).
    3. **`Color`** — Compact segmented pill (`Assisted` / `Pure Analog`) + One UI tick-rulers for Temp/Tint (Assisted) or subtractive C / M / Y Enlarger (Pure Analog).
    4. **`Optics`** — Optional **Lens selector** (`Native Off` · `Auto-Pair` · `Summilux 35` · `Super Speed 35` · `Nikkor-O 35` · `Biogon 35`) + **`Optical Stop`** dial (`f/1.4 → f/8`, *"Controls spherical glow, coma, flare & vignetting — no fake bokeh"*), One UI tick-rulers for Halation & Grain, and `23/28/35/50mm` framing pills.
    5. **`Physics`** — `Hybrid` vs `Monte Carlo` selector, Split-Screen Wipe toggle, X-Ray stage pills (`Final`, `Linear RAW`, `Halation`, `Density`), **3D Grain Microscope** button, and expandable **Live Bath Telemetry** card.

### 1.5 Full-Frame Layer-by-Layer 1:1 Direct Monte Carlo (~14.7B Unique Crystals)
- **True 1:1 Physical Crystal Population (No Downscaled Crystal Budget):**
  - Because Hybrid (`~32 ms`) handles all fast shooting and live slider scrubbing, **Pass 3B (Direct Monte Carlo)** simulates the **literal 35mm crystal population** with zero speed compromises:
    - At full 12.5 MP (`4080×3060`, `cellPitchPx = 1.0 px` → `12.48M` virtual cells): **`crystalsPerCell ≈ 392`/layer** across the 3 speed strata for Portra 400 (`12.48M × 392 × 3 ≈ 14.68 billion` unique crystal IDs; stock-scaled ~`8B–10B` for coarser CineStill 800T / Tri-X 400, ~`14.7B` for Portra 400 / Gold 200, ~`18B–20B` for ultra-fine Velvia 50!).
    - Stateless GPU-register PCG32 hashing keeps VRAM overhead at **0 bytes** regardless of crystal count; ~60–90 s full 12 MP render time (plus thermal throttling behavior) is explicitly accepted and surfaced in live thermal telemetry.
- **Eliminate the `128×128` Spatial Tile-Slicing Animation in Darkroom:** Real photographic development happens across the **entire frame simultaneously** — never tile-by-tile and never as a crossfade.
- **Physically Accurate Coupled Development Order (~16–24 Full-Frame Passes on 2 MP Proxy):**
  - Because our Nutting / Beer-Lambert optical density equation is strictly additive across strata and crystal batches:
    $$D_{\text{raw}}(\mathbf{x}) = 0.4343 \sum_{s=1}^{3} \sum_{c=0}^{N_s - 1} \mathbf{1}_{\text{dev},s,c}\, d_{s,c}\, e^{-\|\mathbf{x}-\mathbf{x}_{s,c}\|^2 / 2\sigma_{s,c}^2}$$
  - Add a persistent `RGBA16F` raw-density accumulator buffer (`uPass3Accum`) and dispatch **~16–24 full-frame passes** (`~100–160 ms/pass` on Adreno 740, ~10× below TDR, cancellable between every pass!):
    - **Early Bath (Passes 1–5 — Surface Penetration + Fast Strata):** Developer wets top Blue/Yellow layer first (fast grains reduce) and begins penetrating Green/Magenta.
    - **Mid Bath (Passes 6–14 — Full Tri-Pack + Medium Strata):** All 3 layers actively developing (Yellow + Magenta + Cyan fast+medium crystals building optical density across the full image; coarse grain refines smoothly).
    - **Late Bath (Passes 15–24 — Deep Red/Cyan + Slow Fine Strata + Pass 3C Spatial DIR):** Bottom Red/Cyan fine slow grains complete, coupler exhaustion settles, and **Pass 3C Spatial DIR** snaps in final color purity & Mackie-line edge acutance!
  - **Minimal Physics Showcase Pill:** Compact Samsung-style floating pill at bottom of canvas (e.g. `"Bath 58% · Medium Strata · 14.7B Crystals"`), tappable to expand live GPU ms / crystal count / thermal headroom telemetry.
  - **12 MP Full-Res Export:** Uses hidden internal TDR-safe chunking (`64×64` tiles or crystal-batch slices keeping every `vkQueueSubmit < 150 ms` even when thermally throttled, zero grid overlay, clean progress bar) producing exact 1:1 Direct Monte Carlo physics.

### 1.6 Samsung One UI Visual Identity & Legitimate Icons
- **Design Language:** Pure-black `#000000` OLED canvas, `#17171A` One UI rounded sheets (`24dp` corners), `#242428` pill chips, Samsung One UI typography weights, rounded `1.75dp` stroke iconography, horizontal tick-mark scrub rulers with subtle `HapticFeedbackType.TextHandleMove` detents.
- **Icons:** Dedicated `ui-researcher` worker audits legitimate open-source rounded-stroke icon packs closely matching Samsung One UI Camera & Gallery Photo Editor (e.g. `Samsung/oneui-icons` if permissively licensed, Microsoft Fluent System Icons [MIT], Phosphor / Lucide [MIT/ISC]) and imports clean Android `VectorDrawable` XMLs (`ic_agx_*.xml`) with attribution in `THIRD_PARTY_NOTICES.md`.
- **App Launcher Icon:** **DO NOT TOUCH** — leave blank/default for the user to supply their own custom design later.

### 1.7 Cross-Device Capability-Driven Portability (S23 Series → S24/S25/S26 & Snapdragon 8 Gen 2+)
- **Zero Per-Device Model Hardcoding:** Never branch on `Build.MODEL` allowlists; query sensor & GPU capabilities dynamically at runtime so S23 / S23+ / S23 Ultra → S24 / S25 / S26 → any Snapdragon 8 Gen 2+ Vulkan 1.3 phone auto-optimizes cleanly:
  1. **Dynamic 35mm-Equivalent Focal Length (`android-camera-data`):** Compute $f_{35\text{mm}} = f \times \frac{43.27}{\sqrt{w^2 + h^2}}$ from `SENSOR_INFO_PHYSICAL_SIZE` + `LENS_INFO_AVAILABLE_FOCAL_LENGTHS` to replace hardcoded `5.5 mm` / `23 mm` constants (`35mm` crop factor = `35.0 / f_35mm_main`, telephoto exclusion by `f_35mm <= 32mm`).
  2. **Adaptive GPU Batch Auto-Sizing (`vulkan-engineer`):** Measure early `VkQueryPool` GPU pass time and dynamically adjust Monte Carlo crystals-per-submit to target **`~80–120 ms/submit`** — staying 100% TDR-safe on S23 / 8 Gen 2 (Adreno 740) while automatically scaling 2×–3× faster on S25/S26 (Adreno 830+).
  3. **Dynamic Device EXIF Fallback (`android-camera-data`):** Replace `"samsung" / "SM-S916B"` synthetic fallback with `Build.MANUFACTURER` / `Build.MODEL`.
  4. **Graceful HAL Lens Discovery:** Any physical lens exposing `REQUEST_AVAILABLE_CAPABILITIES_RAW` + `RAW_SENSOR` (e.g. S23 Ultra 12MP binned HP2 or unlocked secondary lenses) auto-registers; HAL-locked lenses skip cleanly with zero crashes.

### 1.8 Interactive 3D Grain Microscope (Emulsion Cross-Section Inspector)
- **Physical Micron Coordinate Contract (Locked in Pass 3B from Day 1):**
  - Anchor Pass 3B crystal generation to physical 35mm film coordinates (**`36,000 × 24,000 µm`** XY) and true 3-layer emulsion Z-depth (**`Red · base 0–3 µm`**, **`Green · mid 4–7 µm`**, **`Blue · lens 8–11 µm`**) using the deterministic `PCG32` + `Erlang-4` crystal hash.
- **One-Tap Button in Darkroom (`Physics` tray / top bar) → Real-Time 60–120 fps 3D Microscope:**
  - Samples a microscopic **`~60×60 µm`** patch of the photo's cached Pass 2 Linear ACEScg exposure (`uPass2Out`) via a fast Vulkan compute pass running the **exact same Pass 3B crystal hash**, emitting the **~10,000–25,000 actual 3D crystals** `(x_µm, y_µm, z_µm, radius_µm, layer, exposed, dyeOpacity)` at that exact point on the negative.
  - Renders an interactive 3D emulsion slab (GLES3 / Vulkan instanced renderer) with Samsung One UI styling:
    - **Modes:** `Photo | Grain` top toggle; **`Crystals`** (crisp 3D silver-halide grains) vs. **`Dye clouds`** (overlapping translucent Gaussian dye clouds).
    - **Camera Views:** `3D` (free drag-to-orbit + pinch-to-zoom `100×–800×`), `Top`, `Side` (cross-section), `Orbit` (auto-turntable).
    - **Layer Filters & Toggles:** `All layers` / `Red (0–3 µm)` / `Green (4–7 µm)` / `Blue (8–11 µm)`, **`Show negative`** (true C/M/Y dyes vs. R/G/B), and **`Unexposed crystals`** (dormant crystals that didn't hit the 4-photon `Erlang-4` threshold).
    - **HUD:** Top-left zoom + 3-layer Z-depth legend, bottom-left dynamic **`10 µm` physical scale bar**, bottom-right **`Full frame` crosshair minimap** (tap/drag to inspect any part of the photo live), and `-` / `+` zoom buttons.

### 1.9 Optional Patent Lens Optics (`Pass 1.5A/B/C` — Linear ACEScg Pre-Film Light Transport)
- **Optional Toggle (Avoids Forced Double-Convolution):** Default/toggleable `Native (Off)` | `Auto-Pair` | Custom lens + **`Optical Stop`** dial (`f/1.4 → f/8`, explicitly labeled as controlling spherical glow, coma, flare & vignetting — **never fake 3D AI bokeh**).
- **4 Patent-Traced 35mm Pairings (Mix-and-Matchable with Any Stock):**
  1. **Leica Summilux-M 35mm f/1.4 (Pre-ASPH) ↔ Portra 400** (Mandler spherical aberration "Leica Glow", 10-blade iris).
  2. **Arriflex / Zeiss Distagon 35mm T1.3 (Super Speed) ↔ CineStill 800T** (edge coma/astigmatism, warm early-coating glare, **3-blade triangular** aperture ghosts feeding into 800T halation).
  3. **Nikkor-O Auto 35mm f/2 (1965) ↔ Kodak Tri-X 400** (high center micro-contrast, retrofocus barrel distortion, strong corner vignetting, 7-blade iris).
  4. **Zeiss Biogon 35mm f/2.8 ↔ Fujifilm Velvia 50** (`<0.3%` distortion, corner-to-corner sharpness, deep natural $\cos^4\theta$ vignetting, Zeiss T\* contrast, 10-blade iris).
- **Offline Spectral Ray-Tracer (`tools/lens-raytrace/`):**
  - Traces published optical patent element prescriptions (radii, thickness, $n_d$, $V_d$) across **7–9 spectral wavelengths (`400–680 nm`)** integrated against **CIE 1931 $\bar{x},\bar{y},\bar{z}(\lambda)$** (NOT sRGB wavelengths applied blindly to AP1 — prevents imaginary-primary AP1 Blue fringing!).
  - Bakes radial distortion, spectral LCA, differential core coma/astigmatism PSF, spherical-halo/glare mip weights, $\cos^4\theta$ + cat's-eye vignetting, and the **top 4–6 two-bounce reflection transfer matrices** into `film-core/optics/lens_profiles.cpp`.
- **Free 24mm → 35mm Overscan (Crop *Inside* Pass 1.5, Never Before):**
  - Pass 1.5 samples directly from the **uncropped full-sensor `uPass1Out` VRAM cache** and outputs the target 35mm (`1.52×`) crop — eliminating clamped/smeared borders on barrel distortion/LCA and letting bright **off-frame streetlights** physically cast real veiling glare and two-bounce ghosts into the 35mm shot.
- **3 Modular Sub-Passes (`~3–4.5 ms` total on 2 MP proxy in Linear ACEScg before Pass 2/3):**
  1. **`lens_core.comp` (Pass 1.5A, ~1.5–2 ms):** Uncropped overscan sample → Brown-Conrady distortion, physical CIE XYZ/LMS spectral LCA, tight 5×5/7×7 differential off-axis coma/astigmatism PSF (preserving center sharpness to avoid double-blur), and $\cos^4\theta$ + cat's-eye vignetting.
  2. **`lens_glare_mip.comp` (Pass 1.5B, ~1–1.5 ms):** 5-level **Dual-Kawase** Linear ACEScg mip-pyramid (from overscanned frame) weighted by patent spherical-aberration ("Leica Glow") and veiling-glare curves, blended energy-conservingly.
  3. **`lens_ghosts.comp` (Pass 1.5C, ~0.5–1 ms):** Downsampled overscanned bright-emitter grid (`~96×72`) thresholding hot Linear ACEScg sources → instanced polygon aperture-blade two-bounce ghosts across the optical axis with real coating tint & pupil clipping.
- **Radiometry Invariant:** Continue reading `BaselineExposure` (DNG tag `50730`) dynamically per file (never hardcode `+3.0 EV`) with Camera2 `CONTROL_POST_RAW_SENSITIVITY_BOOST = 100`.

---

## 2. Next-Session Swarm Roster & Strict File Ownership

Launch a **lean 5-agent swarm** with zero overlapping file writes *(token-efficiency rule: fold portability/perf directly into the owning engineers + `verifier`'s final Perf & Portability Checklist rather than keeping a 6th idle optimization worker on the board; only spawn a short-lived `perf-optimizer` if profiling reveals a real bottleneck)*:

| Worker Name | Role & Responsibility (Commits 1–5) | Exclusive Owned Paths |
| :--- | :--- | :--- |
| **`ui-researcher`** | Research Samsung One UI Camera & Photo Editor proportions, ruler dial ergonomics, and legitimate MIT/Apache rounded-stroke icons closely matching One UI (including Microscope & Lens/Optical Stop icons); deliver clean `VectorDrawable` XMLs + `THIRD_PARTY_NOTICES.md`. | `android/app/src/main/res/drawable/ic_agx_*.xml`, `THIRD_PARTY_NOTICES.md` (read-only elsewhere) |
| **`vulkan-engineer`** | **Commit 1:** Pass 3B 1:1 literal ~14.7B MC anchored in physical microns (`36,000×24,000 µm` XY, `0–3/4–7/8–11 µm` Z), full-frame coupled depth+kinetics accumulator, adaptive GPU batching (`~80–120 ms/submit`), `DevelopmentPassEvent`, 5-stock Hybrid re-calibration. **Commit 4:** `microscope_sample.comp` (deterministic 60×60 µm 3D crystal SSBO from Pass 2 + Pass 3B hash). **Commit 5:** Offline CIE spectral Snell's-law raytracer (`tools/lens-raytrace/`) + `film-core/optics/` + Pass 1.5A/B/C (`lens_core`, `lens_glare_mip`, `lens_ghosts`) using uncropped `uPass1Out` overscan. | `film-core/include/agx/film_pipeline.h`, `film-core/shaders/{emulsion_montecarlo,microscope_sample,lens_core,lens_glare_mip,lens_ghosts}.comp`, `film-core/stocks/film_stocks.cpp`, `film-core/optics/**`, `film-core/pipeline/{film_pipeline.cpp, tile_scheduler.h, tile_scheduler.cpp}`, `tools/film-cli/**`, `tools/lens-raytrace/**` |
| **`android-camera-data`** | **Commit 2:** Remove Auto-Develop; `OrientationEventListener` auto-rotate EXIF; dynamic 35mm-equiv focal math + `Build.MANUFACTURER`/`Build.MODEL` EXIF fallback; `NegativeThumbnailWorker` (true `PASS3_EMULSION_DENSITY` negative + positive cache); Room DB v3 recipe persistence (including `lensProfileId` + `opticalStopF` columns upfront to avoid a v4 migration); JNI `DevelopmentPassCallback`. **Commits 4–5:** JNI bindings for `sampleMicroscopeSlab(...)` and Pass 1.5 lens/stop uniforms in `agx_jni.cpp` + `AgxNativeBridge.kt` + JUnit tests. | `android/app/src/main/cpp/jni/agx_jni.cpp`, `android/app/src/main/java/com/agxdarkroom/{camera,data,nativebridge,export}/**`, `android/app/src/test/**` |
| **`android-ui-oneui`** | **Commit 3:** One UI Camera-first launch, Film Roll negative lightbox (`NEG`/`POS` + Direct Quick/MC Save), Samsung Photo Editor-style Darkroom (~72% canvas, custom One UI tick-ruler dial, full-frame bath pill). **Commit 4:** 60–120 fps interactive 3D Grain Microscope (`GrainMicroscopeScreen.kt` + GLES3 instanced slab: `3D/Top/Side/Orbit`, `Crystals`/`Dye clouds`, `All/R/G/B`, `Show negative`, `Unexposed`, `10 µm` bar, `Full frame` minimap). **Commit 5:** Darkroom `Optics` Lens selector + honest `Optical Stop` dial. | `android/app/src/main/java/com/agxdarkroom/MainActivity.kt`, `android/app/src/main/java/com/agxdarkroom/ui/**`, `android/app/src/main/res/values/**` |
| **`verifier`** | Read-only QA & live S23+ hardware verifier across Commits 1–5: checks SPIR-V 1.5 (`--target-spv=spv1.5`), UBO/JNI parity, icon licenses, `gradlew assembleDebug testDebugUnitTest`, installs APK via ADB, verifies zero crashes/TDR, negative contact sheet accuracy, landscape auto-rotate EXIF, Samsung Gallery `8b P3` zoom, 60–120 fps Microscope slab, and Pass 1.5 GPU timings (`~3–4.5 ms` proxy, zero border smear). | Read-only (no source edits; reports bugs by `@name`) |

---

## 3. Execution Order & Split Commit Plan (Next Session)

1. **Phase 1 (Parallel):**
   - `ui-researcher` delivers One UI icon `VectorDrawable`s + style tokens.
   - `vulkan-engineer` implements full-frame Coupled Depth + Kinetics Pass 3B + `DevelopmentPassEvent` + verifies on S23+ Adreno 740.
   - `android-camera-data` implements Camera auto-rotate EXIF, removes Auto-Develop, adds `NegativeThumbnailWorker` + Room v3 edit recipe persistence + JNI callback.
2. **Commit 1 (`feat(physics): full-frame coupled depth+kinetics Monte Carlo development passes`):** Land `vulkan-engineer` changes after S23+ verification.
3. **Commit 2 (`feat(camera,roll): auto-rotate EXIF, virtual-only Film Roll negative thumbnails, and Room edit recipes`):** Land `android-camera-data` changes + JUnit tests.
4. **Phase 2 (`android-ui-oneui`):** Consume `ui-researcher` icons + `android-camera-data` + `vulkan-engineer` progressive callback to deliver the full Samsung One UI Camera, Film Roll, and Darkroom overhaul.
5. **Commit 3 (`feat(ui): Samsung One UI overhaul for Camera, Film Roll negative lightbox, and Darkroom editor`):** Land `android-ui-oneui` + `ui-researcher` icons after `verifier` signs off on full APK build, JUnit tests, and live S23+ hardware test!
6. **Commit 4 (`feat(microscope): interactive 3D Grain & Dye-Cloud Microscope from deterministic Pass 3B crystal hash`):** Add the real-time 60–120 fps 3D Emulsion Microscope compute sampler (`film-core/`) + interactive 3D slab viewer & One UI controls (`android/`), launched directly from the Darkroom `Microscope` button and verified on S23+.
7. **Commit 5 (`feat(optics): optional Pass 1.5A/B/C patent-traced vintage lens simulation with free overscan, Dual-Kawase glow/glare, and two-bounce ghosts`):** Add offline spectral Snell's-law raytracer (`tools/lens-raytrace/`), `film-core/optics/` + `lens_core.comp` / `lens_glare_mip.comp` / `lens_ghosts.comp` (with CIE XYZ/LMS dispersion and uncropped sensor overscan), Darkroom `Optics` lens selector + `Optical Stop` dial, and S23+ GPU timing verification (`~3–4.5 ms` proxy).

---

## 4. Non-Negotiable Guardrails & Rules

1. **Zero Spaghetti Code:** Extract reusable One UI composables (`OneUiRulerDial.kt`, `OneUiToolTray.kt`, `OneUiPill.kt`) and keep shaders modular (no monolithic 500-line shaders or giant Compose files).
2. **Zero Regressions on Verified Physics:**
   - Pass 3B remains **100% pure uncheated 3-stratum Nutting/Beer-Lambert Monte Carlo** — NEVER call `evalHybrid*` inside `emulsion_montecarlo.comp`.
   - Final accumulated density from full-frame progressive passes MUST match single-shot/tiled Pass 3B within FP16/FP32 tolerance (verify via `film-cli` parity test!).
   - Keep `glslc --target-env=vulkan1.3 --target-spv=spv1.5 -O` + `maintenance4`.
   - Keep every Vulkan submit strictly `< 250 ms` on Adreno 740 (zero `VK_ERROR_DEVICE_LOST` TDR).
3. **Zero Android/JNI Dependencies in `film-core/`.**
4. **Gallery Zoom Compatibility Preserved:** Default `8b P3 HEIC` (512×512 HEIF `grid`, `HEVCProfileMain`, Display P3 ICC + `nclx`) + optional `10b P3` Archival toggle + `libjpeg-turbo` sRGB JPEG.
5. **App Icon Untouched:** Leave launcher icon blank/default for the user's custom artwork.
6. **Git Hygiene:** Keep `*.dng`, `build/`, `cli-out/`, `android/local.properties`, and `.kotlin/` gitignored; split commits cleanly per milestone.
