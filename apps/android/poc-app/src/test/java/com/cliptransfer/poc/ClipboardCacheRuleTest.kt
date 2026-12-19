package com.cliptransfer.poc

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Test

class ClipboardCacheRuleTest {
    @Test
    fun mimeMappingCoversSupportedImageTypes() {
        assertEquals("image/png", ClipboardImageProvider.mimeFromFileName("abc.png"))
        assertEquals("image/jpeg", ClipboardImageProvider.mimeFromFileName("abc.jpg"))
        assertEquals("image/jpeg", ClipboardImageProvider.mimeFromFileName("abc.JPEG"))
        assertEquals("image/webp", ClipboardImageProvider.mimeFromFileName("abc.webp"))
        assertEquals("application/octet-stream", ClipboardImageProvider.mimeFromFileName("abc.bin"))
    }

    @Test
    fun validateImageDimensionsBlocksDecompressionBombAndOversize() {
        val limits = ImageLimits()
        assertNull(ClipboardPocHelper.validateImageDimensions(1920, 1080, 1024 * 1024, limits))
        assertNotNull(ClipboardPocHelper.validateImageDimensions(20000, 100, 1024, limits))
        assertNotNull(ClipboardPocHelper.validateImageDimensions(10000, 10000, 1024, limits))
        assertNotNull(ClipboardPocHelper.validateImageDimensions(100, 100, limits.maxBytes + 1, limits))
        assertNotNull(ClipboardPocHelper.validateImageDimensions(0, 100, 1024, limits))
    }
}
