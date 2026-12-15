package com.agxdarkroom.camera

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class RawLensDiscoveryTest {

    @Test
    fun `excludes 3x telephoto even when reporting RAW capability on S23 Plus`() {
        // Mirrors Galaxy S23+ (SM-S916B) logical camera 0 with physical IDs [2, 5, 6]
        val candidates = listOf(
            RawLensCandidate(
                logicalCameraId = "0",
                physicalCameraId = "2",
                facing = LensFacing.BACK,
                focalLengthMm = 5.4f,
                hasRawCapability = true,
                rawMaxWidth = 4080,
                rawMaxHeight = 3060
            ),
            RawLensCandidate(
                logicalCameraId = "0",
                physicalCameraId = "5",
                facing = LensFacing.BACK,
                focalLengthMm = 2.2f,
                hasRawCapability = true,
                rawMaxWidth = 4000,
                rawMaxHeight = 3000
            ),
            RawLensCandidate(
                logicalCameraId = "0",
                physicalCameraId = "6",
                facing = LensFacing.BACK,
                focalLengthMm = 6.3f, // 3x telephoto must be excluded
                hasRawCapability = true,
                rawMaxWidth = 4000,
                rawMaxHeight = 3000
            ),
            RawLensCandidate(
                logicalCameraId = "1",
                physicalCameraId = null,
                facing = LensFacing.FRONT,
                focalLengthMm = 3.2f,
                hasRawCapability = true,
                rawMaxWidth = 4000,
                rawMaxHeight = 3000
            )
        )

        val verified = RawLensFilter.filterRawLenses(candidates)
        assertEquals(listOf("0.6x", "1x", "Front"), verified.map { it.label })
        assertFalse(verified.any { it.physicalCameraId == "6" })
        assertTrue(verified.filter { it.facing == LensFacing.BACK }.all { it.focalLengthMm <= 5.5f })
    }

    @Test
    fun `excludes lenses missing REQUEST_AVAILABLE_CAPABILITIES_RAW or RAW_SENSOR sizes`() {
        val candidates = listOf(
            RawLensCandidate(
                logicalCameraId = "0",
                physicalCameraId = "2",
                facing = LensFacing.BACK,
                focalLengthMm = 5.4f,
                hasRawCapability = true,
                rawMaxWidth = 4080,
                rawMaxHeight = 3060
            ),
            RawLensCandidate(
                logicalCameraId = "0",
                physicalCameraId = "5",
                facing = LensFacing.BACK,
                focalLengthMm = 2.2f,
                hasRawCapability = false, // No RAW capability
                rawMaxWidth = 4000,
                rawMaxHeight = 3000
            ),
            RawLensCandidate(
                logicalCameraId = "1",
                physicalCameraId = null,
                facing = LensFacing.FRONT,
                focalLengthMm = 3.2f,
                hasRawCapability = true,
                rawMaxWidth = 0, // Missing RAW_SENSOR output sizes
                rawMaxHeight = 0
            )
        )

        val verified = RawLensFilter.filterRawLenses(candidates)
        assertEquals(1, verified.size)
        assertEquals("1x", verified.first().label)
        assertEquals("2", verified.first().physicalCameraId)
    }

    @Test
    fun `prefers explicit physical camera binding over logical duplicate`() {
        val candidates = listOf(
            RawLensCandidate(
                logicalCameraId = "0",
                physicalCameraId = null,
                facing = LensFacing.BACK,
                focalLengthMm = 5.4f,
                hasRawCapability = true,
                rawMaxWidth = 4080,
                rawMaxHeight = 3060
            ),
            RawLensCandidate(
                logicalCameraId = "0",
                physicalCameraId = "2",
                facing = LensFacing.BACK,
                focalLengthMm = 5.4f,
                hasRawCapability = true,
                rawMaxWidth = 4080,
                rawMaxHeight = 3060
            )
        )

        val verified = RawLensFilter.filterRawLenses(candidates)
        assertEquals(1, verified.size)
        assertEquals("2", verified.first().physicalCameraId)
    }
}
