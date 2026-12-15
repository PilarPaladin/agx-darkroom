package com.agxdarkroom.export

import org.junit.Assert.assertEquals
import org.junit.Test
import java.nio.ByteBuffer

class HeicGridLayoutTest {

    @Test
    fun `computes 8x6 512px grid for 4080x3060 S23 Plus 12MP frame`() {
        val g = HeicGridGeometry.compute(4080, 3060, 512)
        assertEquals(4080, g.outputWidth)
        assertEquals(3060, g.outputHeight)
        assertEquals(512, g.tileWidth)
        assertEquals(512, g.tileHeight)
        assertEquals(8, g.gridCols)
        assertEquals(6, g.gridRows)
        assertEquals(48, g.totalTiles)
    }

    @Test
    fun `rounds odd sensor dimensions down to even for 420 P010 and computes exact grid`() {
        val g = HeicGridGeometry.compute(4001, 3001, 512)
        assertEquals(4000, g.outputWidth)
        assertEquals(3000, g.outputHeight)
        assertEquals(8, g.gridCols)
        assertEquals(6, g.gridRows)
        assertEquals(48, g.totalTiles)
    }

    @Test
    fun `copyP010TileWithStride clamps right and bottom edge pixels and respects odd-width source stride`() {
        // Odd srcWidth = 5 -> alignedSrcWidth = 6 (12 bytes/row), encWidth = 4, encHeight = 4
        val srcWidth = 5
        val alignedW = 6
        val encW = 4
        val encH = 4
        val srcY = ByteArray(alignedW * 2 * encH)
        val srcUV = ByteArray(alignedW * 2 * (encH / 2))

        // Fill valid 4x4 Y pixels with distinct markers; last column x=3 has (0xAA, 0xBB)
        for (y in 0 until encH) {
            for (x in 0 until encW) {
                val off = y * alignedW * 2 + x * 2
                srcY[off] = if (x == 3) 0xAA.toByte() else (x + y * 10).toByte()
                srcY[off + 1] = if (x == 3) 0xBB.toByte() else 0x40.toByte()
            }
        }
        // Fill valid 2x2 UV pairs; last chroma pair (1, 1) has (0x11, 0x22, 0x33, 0x44)
        for (y in 0 until 2) {
            for (x in 0 until 2) {
                val off = y * alignedW * 2 + x * 4
                srcUV[off + 0] = if (x == 1 && y == 1) 0x11.toByte() else 0x01.toByte()
                srcUV[off + 1] = if (x == 1 && y == 1) 0x22.toByte() else 0x02.toByte()
                srcUV[off + 2] = if (x == 1 && y == 1) 0x33.toByte() else 0x03.toByte()
                srcUV[off + 3] = if (x == 1 && y == 1) 0x44.toByte() else 0x04.toByte()
            }
        }

        // Extract a 6x6 tile from origin (0, 0) -> columns 4..5 and rows 4..5 must edge-clamp!
        val tileW = 6
        val tileH = 6
        val dstStrideBytes = 16 // padded stride > tileW * 2 (12)
        val dstSliceHeight = 8  // padded sliceHeight > tileH (6)
        val outBuf = ByteBuffer.allocate(dstStrideBytes * dstSliceHeight + dstStrideBytes * (tileH / 2))

        HeicP3Exporter.copyP010TileWithStride(
            srcY = srcY,
            srcUV = srcUV,
            srcWidth = srcWidth,
            encWidth = encW,
            encHeight = encH,
            tileOriginX = 0,
            tileOriginY = 0,
            tileWidth = tileW,
            tileHeight = tileH,
            dstStrideBytes = dstStrideBytes,
            dstSliceHeight = dstSliceHeight,
            dstBuffer = outBuf
        )

        val bytes = outBuf.array()
        // Row 5 (clamped bottom), col 5 (clamped right) must equal last valid pixel (0xAA, 0xBB)
        val ySampleOff = 5 * dstStrideBytes + 5 * 2
        assertEquals(0xAA.toByte(), bytes[ySampleOff])
        assertEquals(0xBB.toByte(), bytes[ySampleOff + 1])

        // UV plane starts at dstStrideBytes * dstSliceHeight; UV row 2 (clamped from 1), col 2 (clamped from 1)
        val uvSampleOff = dstStrideBytes * dstSliceHeight + 2 * dstStrideBytes + 2 * 4
        assertEquals(0x11.toByte(), bytes[uvSampleOff + 0])
        assertEquals(0x22.toByte(), bytes[uvSampleOff + 1])
        assertEquals(0x33.toByte(), bytes[uvSampleOff + 2])
        assertEquals(0x44.toByte(), bytes[uvSampleOff + 3])
    }

    @Test
    fun `copyP010TileToNv12WithStride converts 10-bit P010 to 8-bit NV12 with edge clamping`() {
        val srcWidth = 4
        val encW = 4
        val encH = 4
        val srcY = ByteArray(srcWidth * 2 * encH)
        val srcUV = ByteArray(srcWidth * 2 * (encH / 2))

        // Full white 10-bit sample (1023 << 6 = 0xFFC0) in col 3, mid-gray (512 << 6 = 0x8000) elsewhere
        for (y in 0 until encH) {
            for (x in 0 until encW) {
                val u16 = if (x == 3) (1023 shl 6) else (512 shl 6)
                val off = y * srcWidth * 2 + x * 2
                srcY[off] = (u16 and 0xFF).toByte()
                srcY[off + 1] = ((u16 ushr 8) and 0xFF).toByte()
            }
        }
        // Neutral chroma (512 << 6) at (0,0), max chroma (1023 << 6, 0) at (1,1)
        for (y in 0 until 2) {
            for (x in 0 until 2) {
                val u16 = if (x == 1 && y == 1) (1023 shl 6) else (512 shl 6)
                val v16 = if (x == 1 && y == 1) 0 else (512 shl 6)
                val off = y * srcWidth * 2 + x * 4
                srcUV[off + 0] = (u16 and 0xFF).toByte()
                srcUV[off + 1] = ((u16 ushr 8) and 0xFF).toByte()
                srcUV[off + 2] = (v16 and 0xFF).toByte()
                srcUV[off + 3] = ((v16 ushr 8) and 0xFF).toByte()
            }
        }

        val tileW = 6
        val tileH = 6
        val dstStrideBytes = 8
        val dstSliceHeight = 8
        val outBuf = ByteBuffer.allocate(dstStrideBytes * dstSliceHeight + dstStrideBytes * (tileH / 2))

        HeicP3Exporter.copyP010TileToNv12WithStride(
            srcY = srcY,
            srcUV = srcUV,
            srcWidth = srcWidth,
            encWidth = encW,
            encHeight = encH,
            tileOriginX = 0,
            tileOriginY = 0,
            tileWidth = tileW,
            tileHeight = tileH,
            dstStrideBytes = dstStrideBytes,
            dstSliceHeight = dstSliceHeight,
            dstBuffer = outBuf
        )

        val bytes = outBuf.array()
        // Clamped bottom-right Y pixel (row 5, col 5) comes from col 3 (1023) -> 255
        assertEquals(255, bytes[5 * dstStrideBytes + 5].toInt() and 0xFF)
        // Mid-gray Y pixel (row 0, col 0) comes from 512 -> 127 or 128 depending on Bayer threshold
        val midY = bytes[0].toInt() and 0xFF
        assertEquals(true, midY in 127..128)
        // Clamped bottom-right UV pair (uvRow 2, uvCol 2) comes from (1,1) -> U=255, V=0
        val uvOff = dstStrideBytes * dstSliceHeight + 2 * dstStrideBytes + 2 * 2
        assertEquals(255, bytes[uvOff].toInt() and 0xFF)
        assertEquals(0, bytes[uvOff + 1].toInt() and 0xFF)
    }
}
