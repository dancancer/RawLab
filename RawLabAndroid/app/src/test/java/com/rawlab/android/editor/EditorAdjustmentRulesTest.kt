package com.rawlab.android.editor

import com.rawlab.android.settings.asNewRaw
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.settings.*
import com.rawlab.android.looks.applyRecipe
import org.junit.Assert.*
import org.junit.Test

class EditorAdjustmentRulesTest {
    private val rules = EditorAdjustmentRules
    private val recipeId = java.io.File("../../Shared/master-recipes.json").readText()
        .let { Regex("\\\"id\\\"\\s*:\\s*\\\"([^\\\"]+)\\\"").find(it)!!.groupValues[1] }
    private fun context(input: PhotoInputKind = PhotoInputKind.RAW, shot: AsShotWhiteBalance? = null) =
        EditorResetContext(input, EditSettings().effectiveFor(input), shot, setOf(recipeId))
    private fun candidate(scope: EditorResetScope, source: EditSettings, ctx: EditorResetContext = context()) =
        (rules.prepareReset(scope, source, ctx) as EditorResetResult.Ready).candidate

    @Test fun lookResetMaterializesRefinedRecipeControlsOnce() {
        val recipe = com.rawlab.android.looks.MasterRecipe.decode(org.json.JSONObject(
            java.io.File("../../Shared/fixtures/master-recipe-v4.json").readText()))
        val state = EditSettings().applyRecipe(recipe)
        val source = state.copy(strength = .5f, tint = 0f)
        val prepared = rules.prepareReset(EditorResetScope.Tool(15), source, context()) as EditorResetResult.Ready
        assertTrue(prepared.requiresConfirmation)
        assertTrue(prepared.convertedFields.containsAll(setOf("blackPoint", "whitePoint", "vibrance", "clarity", "dehaze", "curve", "colorGrading")))
        val result = candidate(EditorResetScope.Group(EditorAdjustmentGroup.LOOKS), source)
        assertNull(result.recipeID)
        assertEquals(source.renderBlackPoint, result.blackPoint); assertEquals(source.renderWhitePoint, result.whitePoint)
        assertEquals(source.renderVibrance, result.vibrance); assertEquals(source.renderClarity, result.clarity)
        assertEquals(source.renderDehaze, result.dehaze); assertEquals(source.renderColorGrading, result.colorGrading)
        assertEquals(source.renderCurve, result.curve)
    }

    @Test fun lookResetMaterializesV5RecipeControlsAndProjectLookPreservesVignette() {
        val recipe = com.rawlab.android.looks.MasterRecipe.decode(org.json.JSONObject(
            java.io.File("../../Shared/fixtures/master-recipe-v5.json").readText()))
        val v5Ctx = EditorResetContext(PhotoInputKind.RAW, EditSettings(), knownRecipeIds = setOf(recipe.id))
        val starting = EditSettings(effects = PhotoEffectsSettings(vignetteAmount = -35f))
        val applied = starting.applyRecipe(recipe)
        val projected = AdjustmentGroup.RECIPE.project(applied, starting, starting)
        assertEquals(5, projected.masterRecipeSettingsVersion)
        assertEquals(recipe.texture, projected.texture)
        assertEquals(recipe.calibration, projected.calibration)
        assertEquals(recipe.selectiveColor, projected.selectiveColor)
        assertEquals(recipe.filmOptics, projected.filmOptics)
        assertEquals(recipe.grain.amount, projected.effects.grainAmount)
        assertEquals(-35f, projected.effects.vignetteAmount)

        val source = applied.copy(strength = 0.5f, tint = 0f)
        val prepared = rules.prepareReset(EditorResetScope.Tool(15), source, v5Ctx) as EditorResetResult.Ready
        assertTrue(prepared.requiresConfirmation)
        assertTrue(prepared.convertedFields.containsAll(setOf(
            "texture", "calibration", "selectiveColor", "halation", "bloom", "grain",
        )))
        val result = prepared.candidate
        assertNull(result.recipeID)
        assertEquals(source.renderTexture, result.texture)
        assertEquals(source.renderCalibration, result.calibration)
        assertEquals(source.renderSelectiveColor, result.selectiveColor)
        assertEquals(source.renderFilmOptics, result.filmOptics)
        assertEquals(source.renderEffects, result.effects)
        assertEquals(-35f, result.effects.vignetteAmount)
    }

    @Test fun allResetCanRemoveUnavailableRecipeWithoutMaterializingIt() {
        val source = EditSettings(recipeID = "unavailable", film = "unavailable", exposure = 3f,
            processing = ProcessingIdentity.LEGACY)
        val outcome = rules.prepareReset(EditorResetScope.All, source, context())
        assertTrue(outcome is EditorResetResult.Ready)
        val reset = outcome as EditorResetResult.Ready
        assertEquals(EditSettings(processing = ProcessingIdentity.LEGACY), reset.candidate)
        assertTrue(reset.requiresConfirmation)
    }

    @Test fun wholeHslToolRequiresTheSameConfirmationAsAllHsl() {
        val settings = EditSettings(hsl = HslSettings().withValue(0, 3, 15f))
        val context = EditorResetContext(PhotoInputKind.RAW, EditSettings())
        val reset = EditorAdjustmentRules.prepareReset(EditorResetScope.Tool(14), settings, context) as EditorResetResult.Ready
        assertTrue(reset.requiresConfirmation)
        assertEquals(HslSettings(), reset.candidate.hsl)
    }

    @Test fun fullResetPreservesLegacyIdentityAndNeutralLegacyIsUnmodified() {
        val legacy = EditSettings(processing = ProcessingIdentity.LEGACY)
        val ctx = context()
        assertFalse(rules.isModified(EditorResetScope.All, legacy, ctx))
        assertTrue(rules.prepareReset(EditorResetScope.All, legacy, ctx) is EditorResetResult.NoChange)
        val reset = candidate(EditorResetScope.All, legacy.copy(exposure = 1f), ctx)
        assertEquals(legacy, reset)
        assertEquals(ProcessingIdentity.LEGACY, SettingsCodec.decode(SettingsCodec.encode(reset)).processing)
    }

    @Test fun rawCameraWhiteBalanceMetadataDoesNotEnableResetScopes() {
        val ctx = context(shot = AsShotWhiteBalance(5200f, 8f))
        val source = EditSettings().asNewRaw()
        for (scope in listOf(EditorResetScope.Tool(8), EditorResetScope.Tool(9),
            EditorResetScope.Group(EditorAdjustmentGroup.COLOR), EditorResetScope.All)) {
            assertFalse(scope.toString(), rules.isModified(scope, source, ctx))
            assertTrue(scope.toString(), rules.prepareReset(scope, source, ctx) is EditorResetResult.NoChange)
        }
        assertEquals(EditSettings().asNewRaw(), source)
    }

    @Test fun rawCustomWhiteBalanceModeAndStoredRecipeTintRemainModified() {
        val ctx = context(shot = AsShotWhiteBalance(5200f, 8f))
        val source = EditSettings(customWb = true, temperature = 5200f, tint = 8f).asNewRaw()
        for (scope in listOf(EditorResetScope.Tool(8), EditorResetScope.Tool(9),
            EditorResetScope.Group(EditorAdjustmentGroup.COLOR), EditorResetScope.All)) {
            assertTrue(scope.toString(), rules.isModified(scope, source, ctx))
            assertEquals(source.copy(customWb = false), candidate(scope, source, ctx))
        }
        val recipe = EditSettings(recipeID = recipeId, strength = 0f, tint = 18f)
        assertTrue(rules.isModified(EditorResetScope.Tool(8), recipe, ctx))
        assertEquals(recipe.copy(temperature = 5200f, tint = 0f), candidate(EditorResetScope.Tool(8), recipe, ctx))
    }

    @Test fun rasterCameraOnlyDifferencesDoNotEnableAnyResetScope() {
        val ctx = context(PhotoInputKind.RASTER)
        val source = EditSettings(exposureMode = 0, customWb = true, temperature = 4200f, tint = 18f)
        val scopes = listOf(EditorResetScope.Tool(2), EditorResetScope.Tool(8), EditorResetScope.Tool(9),
            EditorResetScope.Group(EditorAdjustmentGroup.LIGHT), EditorResetScope.Group(EditorAdjustmentGroup.COLOR), EditorResetScope.All)
        scopes.forEach { scope ->
            assertFalse(scope.toString(), rules.isModified(scope, source, ctx))
            assertTrue(scope.toString(), rules.prepareReset(scope, source, ctx) is EditorResetResult.NoChange)
        }
        assertEquals(EditSettings(exposureMode = 0, customWb = true, temperature = 4200f, tint = 18f), source)
    }

    @Test fun rasterStillMarksStoredRecipeTintAndDisabledAuxiliaryObjects() {
        val ctx = context(PhotoInputKind.RASTER)
        val recipe = EditSettings(recipeID = recipeId, strength = 0f, tint = 18f)
        for (scope in listOf(EditorResetScope.Tool(8), EditorResetScope.Tool(9), EditorResetScope.Group(EditorAdjustmentGroup.COLOR))) {
            assertTrue(rules.isModified(scope, recipe, ctx))
            assertEquals(0f, candidate(scope, recipe, ctx).tint)
        }
        val source = EditSettings(effects = PhotoEffectsSettings(grainSize = 42f),
            denoise = DenoiseSettings(false, 4f, 5f, 6f), lens = LensSettings(autoCrop = false, manual = true, profileId = "saved"))
        for (group in listOf(EditorAdjustmentGroup.EFFECTS, EditorAdjustmentGroup.DETAIL, EditorAdjustmentGroup.GEOMETRY)) {
            assertTrue(rules.isModified(EditorResetScope.Group(group), source, ctx))
            assertTrue(rules.prepareReset(EditorResetScope.Group(group), source, ctx) is EditorResetResult.Ready)
        }
    }

    @Test fun explicitAsShotOverridesWhiteBalanceDefaultsForWbColorAndAll() {
        val ctx = context(shot = AsShotWhiteBalance(5200f, 8f))
        val source = EditSettings(customWb = true, temperature = 4200f, tint = 18f, exposure = .5f, saturation = 1.2f)
        val wb = source.copy(customWb = false, temperature = 5200f, tint = 8f)
        assertEquals(wb, candidate(EditorResetScope.Tool(8), source, ctx))
        assertEquals(wb, candidate(EditorResetScope.Tool(9), source, ctx))
        assertEquals(wb.copy(saturation = 1f), candidate(EditorResetScope.Group(EditorAdjustmentGroup.COLOR), source, ctx))
        assertEquals(EditSettings(temperature = 5200f, tint = 8f).asNewRaw(), candidate(EditorResetScope.All, source, ctx))
        assertFalse(rules.isModified(EditorResetScope.Tool(8), wb, ctx))
        val recipe = source.copy(recipeID = recipeId, strength = 0f)
        assertEquals(recipe.copy(customWb = false, temperature = 5200f, tint = 0f), candidate(EditorResetScope.Tool(8), recipe, ctx))
        assertEquals(EditSettings(temperature = 5200f, tint = 8f).asNewRaw(), candidate(EditorResetScope.All, recipe, ctx))
    }

    @Test fun missingAsShotPreservesResolvedDefaultsAndDoesNotBlockUnrelatedScopes() {
        val ctx = context().copy(defaults = EditSettings(temperature = 5300f, tint = -6f, exposureMode = 0))
        val source = EditSettings(customWb = true, temperature = 4200f, tint = 18f, exposure = .5f)
        assertEquals(source.copy(customWb = false, temperature = 5300f, tint = -6f), candidate(EditorResetScope.Tool(8), source, ctx))
        assertEquals(ctx.defaults.asNewRaw(), candidate(EditorResetScope.All, source, ctx))
        assertEquals(source.copy(exposure = 0f, exposureMode = 0), candidate(EditorResetScope.Tool(2), source, ctx))
        val invalid = ctx.copy(asShot = AsShotWhiteBalance(Float.NaN, 8f))
        assertTrue(rules.prepareReset(EditorResetScope.Tool(8), source, invalid) is EditorResetResult.Blocked)
        assertEquals(source.copy(exposure = 0f, exposureMode = 0), candidate(EditorResetScope.Tool(2), source, invalid))
    }

    @Test fun sixGroupsRetainToolIdsAndTintAliasIsNotVisible() {
        assertEquals(listOf("looks", "light", "color", "effects", "detail", "geometry", "local"),
            rules.visibleGroups(isHDREditing = false).map { it.id })
        assertEquals(listOf("looks", "light", "color", "effects", "detail", "geometry", "local", "hdrRendition"),
            EditorAdjustmentGroup.entries.map { it.id })
        assertEquals(EditorAdjustmentGroup.entries, rules.visibleGroups(isHDREditing = true))
        val expected = listOf(listOf(0, 15, 1), listOf(2, 3, 4, 18, 19, 5, 6), listOf(8, 7, 20, 14, 29, 30, 31, 21, 32),
            listOf(22, 23, 28, 12, 13, 35, 36), listOf(37, 11, 10), listOf(17, 16), listOf(33, 34), listOf(24, 25, 26, 27))
        EditorAdjustmentGroup.entries.zip(expected).forEach { (group, tools) ->
            assertEquals(tools, rules.tools(group)); tools.forEach { assertEquals(group, rules.groupFor(it)) }
        }
        assertEquals(EditorAdjustmentGroup.COLOR, rules.groupFor(9))
        assertNull(rules.groupFor(99))
    }

    @Test fun completeDisabledObjectsAndLegacyDenoiseAreResetWithoutTouchingOtherGroups() {
        val source = EditSettings(film = "velvia", exposure = .5f, displayChromaDenoise = 2,
            denoise = DenoiseSettings(false, 4f, 5f, 6f), sharpening = .5f,
            effects = PhotoEffectsSettings(vignetteMidpoint = 25f, grainSize = 41f),
            lens = LensSettings(autoCrop = false, manual = true, profileId = "saved"),
            geometry = GeometrySettings(flipHorizontal = true))
        assertTrue(rules.isModified(EditorResetScope.Group(EditorAdjustmentGroup.EFFECTS), source, context()))
        assertEquals(source.copy(effects = PhotoEffectsSettings()), candidate(EditorResetScope.Group(EditorAdjustmentGroup.EFFECTS), source))
        assertEquals(source.copy(sharpening = 0f, displayChromaDenoise = 0).asNewRaw(), candidate(EditorResetScope.Group(EditorAdjustmentGroup.DETAIL), source))
        assertEquals(source.copy(lens = LensSettings(), geometry = GeometrySettings()), candidate(EditorResetScope.Group(EditorAdjustmentGroup.GEOMETRY), source))
        assertEquals(EditSettings().asNewRaw(), candidate(EditorResetScope.All, source))
    }

    @Test fun channelResetPreservesFractionalHslAndOtherFields() {
        val hsl = HslSettings(List(24) { (it + 1) * .5f })
        val source = EditSettings(recipeID = recipeId, strength = 0f, saturation = 1.2f, hsl = hsl)
        val scope = EditorResetScope.HslChannel(3)
        assertTrue(rules.isModified(scope, source, context()))
        val result = candidate(scope, source)
        assertEquals(source.copy(hsl = HslSettings(List(24) { if (it % 8 == 3) 0f else (it + 1) * .5f })), result)
        assertEquals(source.copy(hsl = HslSettings()), candidate(EditorResetScope.AllHsl, source))
        assertTrue(rules.prepareReset(EditorResetScope.HslChannel(8), source, context()) is EditorResetResult.Blocked)
    }

    @Test fun trackAColorScienceToolsResetIndividuallyAndWithinColorGroup() {
        val swatch = PointColorSwatch(srcHue = 22f, srcSaturation = 0.45f, srcLuminance = 0.6f,
            hueShift = 12f, variance = -50f, range = 60f)
        val source = EditSettings(
            calibration = CameraCalibrationSettings(shadowTint = -20f, redHue = 15f),
            pointColor = PointColorSettings(listOf(swatch)),
            selectiveColor = SelectiveColorSettings(
                method = SelectiveColorMethod.ABSOLUTE,
                bands = SelectiveColorBands(reds = SelectiveColorBand(cyan = -25f)),
            ),
            bwMixer = BwMixerSettings(enabled = true, mixer = BwMixerWeights(red = 40f, blue = -30f)),
        )
        for (tool in listOf(29, 30, 31, 32)) {
            assertTrue(rules.isModified(EditorResetScope.Tool(tool), source, context()))
            val reset = candidate(EditorResetScope.Tool(tool), source)
            assertFalse(rules.isModified(EditorResetScope.Tool(tool), reset, context()))
        }
        assertEquals(source.copy(pointColor = PointColorSettings()), candidate(EditorResetScope.Tool(29), source))
        assertEquals(source.copy(selectiveColor = SelectiveColorSettings()), candidate(EditorResetScope.Tool(30), source))
        assertEquals(source.copy(bwMixer = BwMixerSettings()), candidate(EditorResetScope.Tool(31), source))
        assertEquals(source.copy(calibration = CameraCalibrationSettings()), candidate(EditorResetScope.Tool(32), source))
        val colorReset = candidate(EditorResetScope.Group(EditorAdjustmentGroup.COLOR), source)
        assertEquals(EditSettings(), colorReset)
    }

    @Test fun recipeMaterializationMatchesIndependentJniVectorsAtFourStrengths() {
        val source = EditSettings(recipeID = recipeId, exposure = .75f, highlights = .25f, shadows = .125f,
            contrast = .75f, saturation = 1.125f, toneCurve = .3f, sharpening = .7f,
            hsl = HslSettings(List(24) { if (it == 0) 80f else .5f }), exposureMode = 0)
        val expected = listOf(
            listOf(0f, 0f, 0f, 1f, 1f, 0f, 0f),
            listOf(.375f, .125f, .0625f, .875f, 1.0625f, 40f, .25f),
            listOf(.75f, .25f, .125f, .75f, 1.125f, 80f, .5f),
            listOf(1.5f, .5f, .25f, .5f, 1.25f, 100f, 1f))
        listOf(0f, .5f, 1f, 2f).zip(expected).forEach { (strength, v) ->
            val result = candidate(EditorResetScope.Group(EditorAdjustmentGroup.LOOKS), source.copy(strength = strength))
            assertEquals(EditSettings(exposure = v[0], highlights = v[1], shadows = v[2], contrast = v[3], saturation = v[4],
                toneCurve = .3f, sharpening = .7f, hsl = HslSettings(List(24) { if (it == 0) v[5] else v[6] }), exposureMode = 0), result)
        }
    }

    @Test fun rawRecipeWbUsesNativeHalfAwayRoundingAndRelativeTintClamp() {
        for ((shotTint, expected) in listOf(2.5f to 4f, -2.5f to -2f, 149.5f to 150f, .49999997f to 1f, -.49999997f to 1f)) {
            val source = EditSettings(recipeID = recipeId, strength = .5f, tint = 2f)
            val result = candidate(EditorResetScope.Tool(15), source, context(shot = AsShotWhiteBalance(5000.5f, shotTint)))
            assertTrue(result.customWb); assertEquals(5001f, result.temperature); assertEquals(expected, result.tint)
        }
        val custom = EditSettings(recipeID = recipeId, customWb = true, temperature = 4200f)
        assertTrue(rules.prepareReset(EditorResetScope.Tool(15), custom, context()) is EditorResetResult.Blocked)
        val result = candidate(EditorResetScope.Tool(15), custom, context(shot = AsShotWhiteBalance(5100f, -2.5f)))
        assertEquals(4200f, result.temperature); assertEquals(-3f, result.tint)
    }

    @Test fun unavailableCalibrationOnlyBlocksDependentRawRecipeConversion() {
        val dependent = EditSettings(recipeID = recipeId, tint = 5f)
        assertTrue(rules.prepareReset(EditorResetScope.Tool(15), dependent, context()) is EditorResetResult.Blocked)
        assertTrue(rules.prepareReset(EditorResetScope.Tool(15), dependent, context(shot = AsShotWhiteBalance(Float.NaN, 0f))) is EditorResetResult.Blocked)
        assertEquals(0f, candidate(EditorResetScope.Tool(15), dependent.copy(strength = 0f)).tint)
        assertEquals(dependent.copy(exposure = 0f), candidate(EditorResetScope.Tool(2), dependent.copy(exposure = 1f)))
        assertEquals(dependent.copy(recipeID = null, tint = 0f), candidate(EditorResetScope.Tool(15), dependent, context(PhotoInputKind.RASTER)))
    }

    @Test fun outOfRangeOrUnknownRecipeIsBlockedAndLightResetNeverReplaysRecipe() {
        val source = EditSettings(recipeID = recipeId, strength = 2f, exposure = 4f, saturation = 1.3f)
        assertTrue(rules.prepareReset(EditorResetScope.Tool(15), source, context()) is EditorResetResult.Blocked)
        assertTrue(rules.prepareReset(EditorResetScope.Tool(2), source.copy(recipeID = "missing"), context()) is EditorResetResult.Blocked)
        assertEquals(source.copy(exposure = 0f), candidate(EditorResetScope.Group(EditorAdjustmentGroup.LIGHT), source))
        assertEquals(EditSettings().asNewRaw(), candidate(EditorResetScope.All, EditSettings(film = "imported")))
    }

    @Test fun defaultsAreRecipeAwareAndPreparationLeavesTheSourceUnchanged() {
        val ctx = context(shot = AsShotWhiteBalance(5100f, 8f)).copy(defaults = EditSettings(temperature = 5100f, tint = 8f))
        val source = EditSettings(recipeID = recipeId, temperature = 5100f)
        assertFalse(rules.isModified(EditorResetScope.Tool(8), source, ctx))
        assertEquals(ctx.defaults.asNewRaw(), candidate(EditorResetScope.All, source, ctx))
        val prepared = rules.prepareReset(EditorResetScope.Tool(15), source, ctx) as EditorResetResult.Ready
        assertEquals(EditSettings(recipeID = recipeId, temperature = 5100f), source)
        assertNull(prepared.candidate.recipeID)
        assertTrue(rules.prepareReset(EditorResetScope.Tool(7), EditSettings(), context()) is EditorResetResult.NoChange)
    }

    @Test fun materializationKeepsFloatMultiplicationAndBlocksEachUnrepresentableRange() {
        val source = EditSettings(recipeID = recipeId, strength = .3f, exposure = .7f)
        assertEquals(.21000001f, candidate(EditorResetScope.Tool(15), source).exposure)
        for (invalid in listOf(EditSettings(recipeID = recipeId, strength = 2f, highlights = .75f),
            EditSettings(recipeID = recipeId, strength = 2f, shadows = -.75f),
            EditSettings(recipeID = recipeId, strength = 2f, contrast = 1.75f),
            EditSettings(recipeID = recipeId, strength = 2f, saturation = .25f))) {
            assertTrue(rules.prepareReset(EditorResetScope.Tool(15), invalid, context()) is EditorResetResult.Blocked)
        }
    }

    @Test fun legacyCsvLoadsWithoutMigrationAndIndependentCandidateSurvivesEditStore() {
        val directory = java.nio.file.Files.createTempDirectory("editor-reset-csv").toFile()
        try {
            val identity = PhotoIdentity("legacy")
            val encoded = java.util.Base64.getUrlEncoder().withoutPadding().encodeToString(identity.value.toByteArray())
            val file = java.io.File(directory, "edits.properties")
            val properties = java.util.Properties().apply {
                setProperty("record.$encoded.values", "1.0,0.5,0.0,0.0,0.0,0.0,0.0,0.0,6500.0,0.0,0.0")
                setProperty("record.$encoded.film", "bmV1dHJhbA")
            }
            file.outputStream().use { properties.store(it, null) }
            val originalBytes = file.readBytes()
            val legacy = EditStore(directory).load(identity)!!
            assertEquals(EditSettings(exposure = .5f, exposureMode = 0, processing = ProcessingIdentity.LEGACY, x3fMode = X3fMode.LEGACY), legacy)
            assertArrayEquals(originalBytes, file.readBytes())
            val source = legacy.copy(recipeID = recipeId, strength = .5f, hsl = HslSettings(List(24) { .5f }))
            val independent = candidate(EditorResetScope.Tool(15), source)
            EditStore(directory).save(identity, independent)
            assertEquals(independent, EditStore(directory).load(identity))
            assertEquals(0, independent.exposureMode)
            assertEquals(.25f, independent.hsl.value(0, 0))
        } finally { directory.deleteRecursively() }
    }

    @Test fun historicalRecordsAndCandidatesRoundTripWithoutMigration() {
        val old = SettingsCodec.decode("neutral|1.0|0.5|0.0|0.0|0.0|0.0|0.0|false|6500.0|0.0|0.0")
        assertEquals(0, old.exposureMode)
        val result = candidate(EditorResetScope.Tool(2), old)
        assertEquals(3, result.exposureMode)
        val source = EditSettings(recipeID = recipeId, strength = .5f, hsl = HslSettings(List(24) { .5f }))
        val independent = candidate(EditorResetScope.Tool(15), source)
        assertEquals(.25f, independent.hsl.value(2, 7))
        assertEquals(independent, SettingsCodec.decode(SettingsCodec.encode(independent)))
        assertEquals(old, SettingsCodec.decode(SettingsCodec.encode(old)))
    }

    @Test fun workspaceOverviewExposesHdrRenditionGroupAndAllResetAndCommitsIsolatedReset() {
        val photo = com.rawlab.android.photo.ImportedPhoto(
            android.net.TestUri.value,
            "hdr.dng",
            java.io.File("hdr.dng"),
            identity = PhotoIdentity("hdr-rendition-overview"),
        )
        val baseHdr = EditSettings().withHDRMode(true, true)
        val hdrEdited = baseHdr.copy(
            hdr = baseHdr.hdr!!.copy(exposure = .4f).withRendition(HDRRenditionSettings(peakLimitEV = 1.8f, sdrExposureEV = -.5f)),
        )
        val readyState = EditorState(photo = photo, edits = hdrEdited, exact = true)

        assertNull(
            EditorWorkspaceResetPresentation.make(
                state = readyState,
                toolOpen = false,
                quickPresetsVisible = true,
                tool = 24,
            ),
        )

        val renditionOverview = EditorWorkspaceResetPresentation.make(
            state = readyState,
            toolOpen = false,
            quickPresetsVisible = false,
            tool = 24,
        )
        assertNotNull(renditionOverview)
        assertTrue(renditionOverview!!.isEnabled)
        val renditionMenu = renditionOverview.style as EditorWorkspaceResetStyle.Menu
        assertEquals(
            listOf(EditorResetScope.Group(EditorAdjustmentGroup.HDR_RENDITION), EditorResetScope.All),
            renditionMenu.items.map { it.scope },
        )
        assertEquals(listOf("editor-reset-group", "editor-reset-all"), renditionMenu.items.map { it.id })
        assertTrue(renditionMenu.items[0].isEnabled)
        assertTrue(renditionMenu.items[1].isEnabled)
        assertTrue(renditionMenu.items[1].isDestructive)

        val renditionOnlyEdited = baseHdr.copy(
            hdr = baseHdr.hdr!!.withRendition(HDRRenditionSettings(sdrContrast = 15f)),
        )
        val lightOverview = EditorWorkspaceResetPresentation.make(
            state = readyState.copy(edits = renditionOnlyEdited),
            toolOpen = false,
            quickPresetsVisible = false,
            tool = 2,
        )!!
        assertTrue(lightOverview.isEnabled)
        val lightMenu = lightOverview.style as EditorWorkspaceResetStyle.Menu
        assertFalse(lightMenu.items[0].isEnabled)
        assertTrue(lightMenu.items[1].isEnabled)

        val prepared = EditorResetTransaction.prepare(
            EditorResetScope.Group(EditorAdjustmentGroup.HDR_RENDITION),
            EditorResetSession(photo.identity, photo.file.absolutePath, 1L, 1L, hdrEdited, null, 0L, readyState.resetContext()),
        )
        val ready = prepared.result as EditorResetResult.Ready
        assertTrue(ready.requiresConfirmation)
        assertEquals(HDRRenditionSettings(), ready.candidate.hdr!!.renditionSettings)
        assertEquals(.4f, ready.candidate.hdr!!.exposure, 0f)

        val draftState = readyState.copy(draft = AdjustmentDraft.begin(AdjustmentGroup.HDR_PEAK_LIMIT, hdrEdited))
        val toolPresentation = EditorWorkspaceResetPresentation.make(
            state = draftState,
            toolOpen = true,
            quickPresetsVisible = false,
            tool = 24,
        )!!
        val toolMenu = toolPresentation.style as EditorWorkspaceResetStyle.Menu
        assertEquals(listOf(EditorResetScope.Tool(24), EditorResetScope.All), toolMenu.items.map { it.scope })
        assertTrue(toolMenu.items.all { it.isEnabled })
    }

    @Test fun rasterRelativeWhiteBalanceMarksColorAndResetsToNeutral() {
        val ctx = context(PhotoInputKind.RASTER)
        val relative = EditSettings(customWb = false, temperature = 5600f, tint = -12f)
        assertTrue(rules.isModified(EditorResetScope.Tool(8), relative, ctx))
        assertTrue(rules.isModified(EditorResetScope.Group(EditorAdjustmentGroup.COLOR), relative, ctx))
        assertTrue(rules.isModified(EditorResetScope.All, relative, ctx))
        val afterWb = candidate(EditorResetScope.Tool(8), relative, ctx)
        assertFalse(afterWb.customWb)
        assertEquals(6500f, afterWb.temperature, 0f)
        assertEquals(0f, afterWb.tint, 0f)
    }
}
