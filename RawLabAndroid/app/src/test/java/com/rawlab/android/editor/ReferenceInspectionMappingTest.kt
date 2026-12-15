package com.rawlab.android.editor

import com.rawlab.android.editor.inspection.InspectionAnchor
import com.rawlab.android.editor.inspection.InspectionColorMath
import com.rawlab.android.editor.inspection.InspectionGeometryMapper
import com.rawlab.android.editor.inspection.ReferenceInspectionTarget
import com.rawlab.android.editor.inspection.resolveActiveOutputFromReference
import com.rawlab.android.editor.inspection.resolveReferenceAnchorOutput
import com.rawlab.android.editor.inspection.resolveReferenceLiveOutput
import com.rawlab.android.geometry.GeometrySettings
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class ReferenceInspectionMappingTest {
    @Test
    fun snapshotReferenceMapsAnchorThroughReferenceGeometryViaLutools() {
        val anchor = InspectionAnchor(id = 1L, sourceX = 0.25f, sourceY = 0.25f)
        val activeGeo = GeometrySettings() // identity
        val refGeo = GeometrySettings(quarterTurns = 1) // 90 deg CW rotation in snapshot
        val refTarget = ReferenceInspectionTarget(
            bitmap = TestBitmaps.stub(),
            sourceWidth = 1000,
            sourceHeight = 800,
            renderedGeometry = refGeo,
            isSnapshot = true,
        )

        val expectedRefOut = InspectionGeometryMapper.sourceNormToOutputNorm(
            anchor.sourceX,
            anchor.sourceY,
            1000,
            800,
            refGeo,
        )!!
        val actual = resolveReferenceAnchorOutput(
            anchor = anchor,
            activeSourceWidth = 1000,
            activeSourceHeight = 800,
            activeGeometry = activeGeo,
            reference = refTarget,
        )!!
        assertEquals(expectedRefOut.first, actual.first, 1e-4f)
        assertEquals(expectedRefOut.second, actual.second, 1e-4f)
        // 90 deg CW moves top-left quadrant (0.25, 0.25) -> (0.75, 0.25).
        assertEquals(0.75f, actual.first, 0.02f)
        assertEquals(0.25f, actual.second, 0.02f)
    }

    @Test
    fun crossPhotoReferenceUsesActiveOutputCoordinatesAndClipsOutOfBounds() {
        val insideAnchor = InspectionAnchor(id = 1L, sourceX = 0.5f, sourceY = 0.5f)
        val outsideAnchor = InspectionAnchor(id = 2L, sourceX = 0.05f, sourceY = 0.05f)
        // Active photo cropped to center [0.25..0.75] x [0.25..0.75]
        val activeCrop = GeometrySettings(cropX = 0.25f, cropY = 0.25f, cropWidth = 0.5f, cropHeight = 0.5f)
        val crossPhotoTarget = ReferenceInspectionTarget(
            bitmap = TestBitmaps.stub(),
            sourceWidth = 1200,
            sourceHeight = 900,
            renderedGeometry = GeometrySettings(),
            isSnapshot = false,
        )

        val insideOut = resolveReferenceAnchorOutput(
            anchor = insideAnchor,
            activeSourceWidth = 1000,
            activeSourceHeight = 800,
            activeGeometry = activeCrop,
            reference = crossPhotoTarget,
        )
        assertNotNull(insideOut)
        assertEquals(0.5f, insideOut!!.first, 0.02f)
        assertEquals(0.5f, insideOut.second, 0.02f)

        val outsideOut = resolveReferenceAnchorOutput(
            anchor = outsideAnchor,
            activeSourceWidth = 1000,
            activeSourceHeight = 800,
            activeGeometry = activeCrop,
            reference = crossPhotoTarget,
        )
        assertNull(outsideOut)
    }

    @Test
    fun lutoolsRgbToHsbReadoutProducesExpectedValues() {
        val pureOrange = InspectionColorMath.fromRgb(255, 128, 0)
        assertEquals("255 128 0", pureOrange.rgbText)
        assertEquals(30.0, pureOrange.hueDeg, 0.5)
        assertEquals(100.0, pureOrange.saturationPct, 0.5)
        assertEquals(100.0, pureOrange.brightnessPct, 0.5)
        assertTrue(pureOrange.luminance > 0.4)
    }

    @Test
    fun liveProbeProjectsBetweenActiveAndCroppedRotatedSnapshotInBothDirections() {
        // Active photo is uncropped (1000x800); snapshot is cropped to [0.2..0.8] x [0.2..0.8] and rotated 90 deg CW.
        val activeGeo = GeometrySettings()
        val snapGeo = GeometrySettings(
            cropX = 0.2f,
            cropY = 0.2f,
            cropWidth = 0.6f,
            cropHeight = 0.6f,
            quarterTurns = 1,
        )
        // Snapshot rendered dimensions after 0.6 crop and 90 deg CW rotation: width=480, height=600.
        val snapRef = ReferenceInspectionTarget(
            bitmap = TestBitmaps.stub(),
            sourceWidth = 480,
            sourceHeight = 600,
            renderedGeometry = snapGeo,
            isSnapshot = true,
        )

        // Forward: Active (0.2, 0.2) -> Source (0.2, 0.2) -> top-left of crop -> after 90 CW = top-right (1.0, 0.0)?
        // Pick an interior point: Active (0.35, 0.2) -> Source (0.35, 0.2) -> rel crop ((0.35-0.2)/0.6=0.25, 0.0) -> 90 CW = (1.0, 0.25).
        val forwardEdge = resolveReferenceLiveOutput(
            activeOutX = 0.35f,
            activeOutY = 0.2f,
            activeSourceWidth = 1000,
            activeSourceHeight = 800,
            activeGeometry = activeGeo,
            reference = snapRef,
        )
        assertNotNull(forwardEdge)
        assertEquals(1.0f, forwardEdge!!.first, 0.02f)
        assertEquals(0.25f, forwardEdge.second, 0.02f)

        // Interior point round-trip: Active (0.65, 0.35) -> Snapshot -> back to Active via reverse drag mapping.
        val projectedSnap = resolveReferenceLiveOutput(
            activeOutX = 0.65f,
            activeOutY = 0.35f,
            activeSourceWidth = 1000,
            activeSourceHeight = 800,
            activeGeometry = activeGeo,
            reference = snapRef,
        )
        assertNotNull(projectedSnap)
        // rel crop before rotation = ((0.65-0.2)/0.6=0.75, (0.35-0.2)/0.6=0.25); 90 deg CW -> (1 - 0.25 = 0.75, 0.75).
        assertEquals(0.75f, projectedSnap!!.first, 0.02f)
        assertEquals(0.75f, projectedSnap.second, 0.02f)

        val reversedActive = resolveActiveOutputFromReference(
            refOutX = projectedSnap.first,
            refOutY = projectedSnap.second,
            activeSourceWidth = 1000,
            activeSourceHeight = 800,
            activeGeometry = activeGeo,
            reference = snapRef,
        )
        assertNotNull(reversedActive)
        assertEquals(0.65f, reversedActive!!.first, 0.02f)
        assertEquals(0.35f, reversedActive.second, 0.02f)

        // Outside snapshot crop bounds -> returns null rather than clamping to edge.
        assertNull(
            resolveReferenceLiveOutput(
                activeOutX = 0.05f,
                activeOutY = 0.05f,
                activeSourceWidth = 1000,
                activeSourceHeight = 800,
                activeGeometry = activeGeo,
                reference = snapRef,
            ),
        )

        // Reverse drag outside cropped active photo returns null.
        val croppedActive = GeometrySettings(cropX = 0.3f, cropY = 0.3f, cropWidth = 0.4f, cropHeight = 0.4f)
        val uncroppedSnap = ReferenceInspectionTarget(
            bitmap = TestBitmaps.stub(),
            sourceWidth = 1000,
            sourceHeight = 800,
            renderedGeometry = GeometrySettings(),
            isSnapshot = true,
        )
        assertNull(
            resolveActiveOutputFromReference(
                refOutX = 0.05f,
                refOutY = 0.05f,
                activeSourceWidth = 400,
                activeSourceHeight = 320,
                activeGeometry = croppedActive,
                reference = uncroppedSnap,
            ),
        )
    }
}
