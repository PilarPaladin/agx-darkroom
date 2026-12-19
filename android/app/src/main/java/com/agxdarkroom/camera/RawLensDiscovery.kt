package com.agxdarkroom.camera

import android.graphics.ImageFormat
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CameraMetadata
import android.util.Range
import android.util.Size

enum class LensFacing {
    BACK,
    FRONT
}

data class RawLensCandidate(
    val logicalCameraId: String,
    val physicalCameraId: String?,
    val facing: LensFacing,
    val focalLengthMm: Float,
    val hasRawCapability: Boolean,
    val rawMaxWidth: Int,
    val rawMaxHeight: Int,
    val minFocusDistance: Float = 0f,
    val isoMin: Int = 50,
    val isoMax: Int = 3200,
    val maxAnalogIso: Int = 3200,
    val exposureNsMin: Long = 100_000L,
    val exposureNsMax: Long = 1_000_000_000L,
    val evRangeMin: Int = -20,
    val evRangeMax: Int = 20,
    val evStepNumerator: Int = 1,
    val evStepDenominator: Int = 10,
    val sensorOrientation: Int = 90
)

data class VerifiedRawLens(
    val logicalCameraId: String,
    val physicalCameraId: String?,
    val label: String,
    val facing: LensFacing,
    val focalLengthMm: Float,
    val rawMaxWidth: Int,
    val rawMaxHeight: Int,
    val minFocusDistance: Float,
    val isoMin: Int,
    val isoMax: Int,
    val maxAnalogIso: Int,
    val exposureNsMin: Long,
    val exposureNsMax: Long,
    val evRangeMin: Int,
    val evRangeMax: Int,
    val evStepNumerator: Int,
    val evStepDenominator: Int,
    val sensorOrientation: Int
) {
    val stableKey: String
        get() = "${logicalCameraId}:${physicalCameraId ?: "logical"}"
}

/**
 * Pure Kotlin strict RAW-only lens filtering logic (independently unit-testable).
 * Enforces AgX Darkroom invariant:
 * - Only lenses reporting REQUEST_AVAILABLE_CAPABILITIES_RAW AND non-empty RAW_SENSOR sizes.
 * - Explicitly excludes 3x telephoto on S23+ rear (focalLengthMm > 5.5mm).
 */
object RawLensFilter {
    const val MAX_BACK_RAW_FOCAL_LENGTH_MM = 5.5f
    const val ULTRAWIDE_FOCAL_THRESHOLD_MM = 3.2f

    fun filterRawLenses(candidates: List<RawLensCandidate>): List<VerifiedRawLens> {
        val eligible = candidates.filter { c ->
            if (!c.hasRawCapability) return@filter false
            if (c.rawMaxWidth <= 0 || c.rawMaxHeight <= 0) return@filter false
            if (c.facing == LensFacing.BACK && c.focalLengthMm > MAX_BACK_RAW_FOCAL_LENGTH_MM) {
                // Strictly exclude 3x telephoto (e.g. ~6.3-7.0mm on SM-S916B)
                return@filter false
            }
            true
        }

        val labeled = eligible.map { c ->
            val label = when {
                c.facing == LensFacing.FRONT -> "Front"
                c.focalLengthMm < ULTRAWIDE_FOCAL_THRESHOLD_MM -> "0.6x"
                else -> "1x"
            }
            VerifiedRawLens(
                logicalCameraId = c.logicalCameraId,
                physicalCameraId = c.physicalCameraId,
                label = label,
                facing = c.facing,
                focalLengthMm = c.focalLengthMm,
                rawMaxWidth = c.rawMaxWidth,
                rawMaxHeight = c.rawMaxHeight,
                minFocusDistance = c.minFocusDistance,
                isoMin = c.isoMin,
                isoMax = c.isoMax,
                maxAnalogIso = c.maxAnalogIso.coerceIn(c.isoMin, c.isoMax),
                exposureNsMin = c.exposureNsMin,
                exposureNsMax = c.exposureNsMax,
                evRangeMin = c.evRangeMin,
                evRangeMax = c.evRangeMax,
                evStepNumerator = c.evStepNumerator,
                evStepDenominator = c.evStepDenominator,
                sensorOrientation = c.sensorOrientation
            )
        }

        // Deduplicate by (facing, label), preferring explicit physical camera binding when available
        val bySlot = linkedMapOf<Pair<LensFacing, String>, VerifiedRawLens>()
        for (lens in labeled) {
            val key = lens.facing to lens.label
            val existing = bySlot[key]
            if (existing == null) {
                bySlot[key] = lens
            } else if (existing.physicalCameraId == null && lens.physicalCameraId != null) {
                bySlot[key] = lens
            } else if (lens.rawMaxWidth * lens.rawMaxHeight > existing.rawMaxWidth * existing.rawMaxHeight) {
                bySlot[key] = lens
            }
        }

        // Order predictably: 0.6x, 1x, Front
        val order = mapOf("0.6x" to 0, "1x" to 1, "Front" to 2)
        return bySlot.values.sortedBy { order[it.label] ?: 99 }
    }
}

object RawLensDiscovery {

    fun discoverVerifiedRawLenses(cameraManager: CameraManager): List<VerifiedRawLens> {
        val candidates = mutableListOf<RawLensCandidate>()
        val cameraIds = try {
            cameraManager.cameraIdList
        } catch (_: Throwable) {
            emptyArray()
        }

        for (logicalId in cameraIds) {
            val logicalChars = try {
                cameraManager.getCameraCharacteristics(logicalId)
            } catch (_: Throwable) {
                continue
            }

            val physicalIds = logicalChars.physicalCameraIds
            if (physicalIds.isNotEmpty()) {
                for (physId in physicalIds) {
                    val physChars = try {
                        cameraManager.getCameraCharacteristics(physId)
                    } catch (_: Throwable) {
                        continue
                    }
                    extractCandidate(logicalId, physId, physChars)?.let(candidates::add)
                }
            }
            // Also evaluate logical camera itself as candidate (in case physical IDs omit RAW tag)
            extractCandidate(logicalId, null, logicalChars)?.let(candidates::add)
        }

        return RawLensFilter.filterRawLenses(candidates)
    }

    private fun extractCandidate(
        logicalId: String,
        physicalId: String?,
        chars: CameraCharacteristics
    ): RawLensCandidate? {
        val lensFacingInt = chars.get(CameraCharacteristics.LENS_FACING) ?: return null
        val facing = when (lensFacingInt) {
            CameraMetadata.LENS_FACING_BACK -> LensFacing.BACK
            CameraMetadata.LENS_FACING_FRONT -> LensFacing.FRONT
            else -> return null
        }

        val capabilities = chars.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES) ?: IntArray(0)
        val hasRaw = capabilities.contains(CameraMetadata.REQUEST_AVAILABLE_CAPABILITIES_RAW)

        val streamMap = chars.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)
        val rawSizes: Array<Size> = streamMap?.getOutputSizes(ImageFormat.RAW_SENSOR) ?: emptyArray()
        val largestRaw = rawSizes.maxByOrNull { it.width.toLong() * it.height.toLong() }

        val focalLengths = chars.get(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)
        val focalMm = focalLengths?.firstOrNull() ?: 5.4f

        val isoRange: Range<Int>? = chars.get(CameraCharacteristics.SENSOR_INFO_SENSITIVITY_RANGE)
        val maxAnalogIso = chars.get(CameraCharacteristics.SENSOR_MAX_ANALOG_SENSITIVITY)
            ?: (isoRange?.upper ?: 3200)
        val expRange: Range<Long>? = chars.get(CameraCharacteristics.SENSOR_INFO_EXPOSURE_TIME_RANGE)
        val aeRange: Range<Int>? = chars.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE)
        val aeStep = chars.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_STEP)
        val minFocus = chars.get(CameraCharacteristics.LENS_INFO_MINIMUM_FOCUS_DISTANCE) ?: 0f
        val orientation = chars.get(CameraCharacteristics.SENSOR_ORIENTATION) ?: 90

        return RawLensCandidate(
            logicalCameraId = logicalId,
            physicalCameraId = physicalId,
            facing = facing,
            focalLengthMm = focalMm,
            hasRawCapability = hasRaw,
            rawMaxWidth = largestRaw?.width ?: 0,
            rawMaxHeight = largestRaw?.height ?: 0,
            minFocusDistance = minFocus,
            isoMin = isoRange?.lower ?: 50,
            isoMax = isoRange?.upper ?: 3200,
            maxAnalogIso = maxAnalogIso,
            exposureNsMin = expRange?.lower ?: 100_000L,
            exposureNsMax = expRange?.upper ?: 1_000_000_000L,
            evRangeMin = aeRange?.lower ?: -20,
            evRangeMax = aeRange?.upper ?: 20,
            evStepNumerator = aeStep?.numerator ?: 1,
            evStepDenominator = aeStep?.denominator ?: 10,
            sensorOrientation = orientation
        )
    }
}
