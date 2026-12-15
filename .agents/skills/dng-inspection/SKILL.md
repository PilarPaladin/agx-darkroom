---
name: dng-inspection
description: >-
  Inspect DNG/TIFF headers, compression codecs, color matrices, and Big-Endian
  OpcodeList2 GainMaps on calibration samples, and enforce dual Bayer CFA vs
  Samsung DNG 1.7 JPEG-XL LinearRaw ingestion rules in film-core/dng/.
---

# DNG Inspection & Dual-Format Ingestion Runbook

Use this skill whenever working on `film-core/dng/`, adding new calibration `.dng` files to `refs/dng-samples/`, or debugging black/white levels, GainMaps, or color matrix math.

## 1. Quick DNG Inspection Script

Run the bundled PowerShell inspector against any `.dng` file or directory:

```powershell
powershell -ExecutionPolicy Bypass -File .agents/skills/dng-inspection/scripts/inspect_dng.ps1 "refs\dng-samples"
```

It reports:
- TIFF endianness, `DNGVersion`, `ImageWidth × ImageLength`, `BitsPerSample`, `SamplesPerPixel`
- `Compression` (`1` = Uncompressed, `7` = Lossless JPEG, `52546` = DNG 1.7 JPEG-XL)
- `PhotometricInterpretation` (`32803` = Bayer CFA, `34892` = LinearRaw)
- `BlackLevel`, `WhiteLevel`, `ActiveArea`, `CFAPattern`
- `ColorMatrix1/2`, `CameraCalibration1/2`, `ForwardMatrix1/2`, `CalibrationIlluminant1/2`, `AsShotNeutral`
- Decoded **Big-Endian** `OpcodeList2` (`0xC741`) GainMap rectangles, planes, grid dimensions, and sample gain floats

## 2. Dual-Input Handling Rules (`film-core/dng/`)

Both DNG flavors exist on the Samsung Galaxy S23+ and MUST decode cleanly into a unified `RawImage` struct:

| Field | Flavor A: Camera2 / Bayer CFA DNG | Flavor B: Samsung Expert RAW DNG 1.7 |
| :--- | :--- | :--- |
| `PhotometricInterpretation` | `32803` (CFA) | `34892` (LinearRaw) |
| `SamplesPerPixel` | `1` (mosaic) | `3` (interleaved linear RGB) |
| `Compression` | `1` (Uncompressed) or `7` (Lossless JPEG) | `52546` (`0xCD42` JPEG-XL) |
| Decoder | `TinyDNG` | `libjxl` (decoded from strip/tile byte ranges) |
| `OpcodeList2` GainMap | Real radial lens-shading grids (e.g., 17×13 per CFA phase) | Often 4 dummy `1×1` identity maps (`gain = 1.0`) — still parse & apply cleanly |
| Pass 1 Shader Path | Normalize → GainMap → Temp WB → Bayer Demosaic → Undo WB → ACEScg | Normalize → GainMap (if non-identity) → Bypass Demosaic → ACEScg |

## 3. DNG Spec Traps to Avoid

1. **OpcodeList Endianness:** Even when the TIFF header is Little-Endian (`II`), DNG `OpcodeList1/2/3` binary payloads are **ALWAYS Big-Endian** per DNG spec section "Opcode Lists".
2. **GainMap Application Stage:** `OpcodeList2` MUST be applied **before** Bayer demosaicing (`OpcodeList1` = pre-linearization, `OpcodeList2` = post-linearization / pre-demosaic, `OpcodeList3` = post-demosaic).
3. **Color Matrix Selection:** Prefer `ForwardMatrix1/2` (interpolated between `CalibrationIlluminant1` and `CalibrationIlluminant2` via correlated color temperature from `AsShotNeutral`) when present; fall back to `invert(CameraCalibration * ColorMatrix)` when `ForwardMatrix` is absent.
4. **Orientation:** Respect TIFF tag `274` (`Orientation`, e.g., `6` = 90° CW portrait on S23+) in Display/Export metadata or rotation without corrupting Bayer CFA phase before demosaic.
