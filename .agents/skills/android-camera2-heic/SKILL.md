---
name: android-camera2-heic
description: >-
  Implement Android 16 (SDK 36) hardware MediaCodec P010 -> Display P3 HEIC
  export, libjpeg-turbo sRGB export, Direct Camera2 strict RAW-only capture,
  auto-baked 33x33x33 LUT viewfinder shader, and GPU-yielding background tasks.
---

# Android 16 (SDK 36) Camera2, Viewfinder & 10-bit Display P3 HEIC Runbook

Use this skill when working inside `android/` (JNI bridge, HEIC/JPEG encoders, Direct Camera2 capture, viewfinder preview shader, Room Vault, or `WorkManager`).

## 1. 10-bit Display P3 HEIC Export (Avoid the `MediaFormat` P3 Trap)

Android's `MediaFormat.KEY_COLOR_STANDARD` only defines `BT709`, `BT601`, and `BT2020` — **there is no Display P3 constant**. Relying on `MediaMuxer` alone will mis-tag Display P3 HEICs in Samsung Gallery.

Required pipeline:
1. **Pass 4 (`output_transform.comp`):** Output full-range 10-bit YUV 4:2:0 (`P010` — `Y` plane `uint16` shifted left by 6 bits, interleaved `UV` plane `uint16` shifted left by 6 bits) computed directly from sRGB-transfer Display P3 RGB using exact BT.601/BT.709 full-range matrix coefficients matching the container `nclx` box.
2. **Hardware Encoder:** Feed `P010` buffers into Android `MediaCodec` (`MIMETYPE_VIDEO_HEVC`, `HEVCProfileMain10`, `COLOR_FormatYUVP010`, intra-only still frame) on the S23+ Qualcomm hardware encoder.
3. **Container Muxing:** Wrap the encoded HEVC Main10 bitstream using **`libheif`** (or minimal ISOBMFF `.heic` muxer) in C++, explicitly writing:
   - `colr` (`prof`) box containing the canonical **Display P3 ICC profile** (plus optional `nclx` with `colour_primaries = 12`, `transfer_characteristics = 13`, `matrix_coefficients = 6`, `full_range_flag = 1`)
   - `Exif` item containing camera exposure time, ISO, focal length, lens/device model, orientation, and active AgX Darkroom film stock metadata.
4. **8-bit sRGB JPEG:** Encode via `libjpeg-turbo` with embedded sRGB ICC profile (`APP2` marker) and matching EXIF.

## 2. Direct Camera2 API & Strict RAW-Only Lenses

- **Do NOT use CameraX.** Use `android.hardware.camera2.*` directly.
- **Dynamic Strict RAW-Only Lens Discovery:**
  - Iterate `cameraManager.cameraIdList` and physical camera IDs (`CameraCharacteristics.getPhysicalCameraIds()`).
  - Verify `REQUEST_AVAILABLE_CAPABILITIES_RAW` AND `ImageFormat.RAW_SENSOR` output sizes.
  - Explicitly exclude 3x telephoto (`focalLength` > ~5.5–6mm on S23+).
  - Expose only verified RAW-capable lenses (`1x`, and `0.6x` / `Front` *only* if they report `RAW_SENSOR`).
- **Session & Capture Guarantees:**
  - Always set `CaptureRequest.STATISTICS_LENS_SHADING_MAP_MODE = STATISTICS_LENS_SHADING_MAP_MODE_ON` on RAW capture requests so `DngCreator` writes valid `OpcodeList2` radial GainMaps.
  - Lock zoom to `1.0x` (or bind the exact physical camera ID via `OutputConfiguration.setPhysicalCameraId()`) during RAW sessions so the HAL never silently switches sensors mid-capture.
  - Pair each `RAW_SENSOR` `Image` with its exact `TotalCaptureResult` by matching `CaptureResult.SENSOR_TIMESTAMP` == `image.timestamp` before calling `DngCreator.writeImage()`.

## 3. Real-Time 30fps Viewfinder Preview (Auto-Baked 33³ 3D LUT + Focus Peaking)

- Never ship static hand-authored `.cube` files for the viewfinder.
- On stock change (or app startup), run a lightweight Vulkan compute pass (`bake_lut3d.comp`, ~1 ms) that evaluates Pass 3A + Pass 4 across a 33×33×33 identity RGB cube and outputs a `RGBA16F` / `RGBA8` 3D texture.
- Feed the Camera2 preview `Surface` (`SurfaceTexture` / `AHardwareBuffer`) into a single native 30fps GPU pass that applies the 33³ 3D LUT + an optional **Sobel gradient focus-peaking overlay** (enabled when Manual Focus is active).

## 4. Background Auto-Develop vs Darkroom GPU Contention

- Maintain a single native Vulkan compute queue arbiter (`GpuScheduler`) with two priority lanes:
  1. **Foreground Darkroom (High Priority):** Interactive proxy scrubbing, 1:1 ROI zoom, Monte Carlo tiles, manual export.
  2. **Background Auto-Develop (Low Priority):** `WorkManager` / coroutine queue triggered by shutter press when `Auto-Develop = ON`.
- Whenever the user opens the Darkroom screen, immediately **pause/yield** background Auto-Develop jobs between passes (or before starting) and release idle temporary buffers so Adreno 740 VRAM stays dedicated to foreground Darkroom work.
