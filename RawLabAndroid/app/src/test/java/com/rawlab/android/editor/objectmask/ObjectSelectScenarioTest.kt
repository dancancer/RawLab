package com.rawlab.android.editor.objectmask

import com.rawlab.android.adjustments.resolveSharedFixture
import com.rawlab.android.settings.*
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

/** 回放跨端共享契约 Shared/fixtures/object-select-v1.json，并验证额度与 selectsOnlyObjects 规则。 */
class ObjectSelectScenarioTest {
    private data class Look(
        val effects: List<String>,
        val tool: String,
        val hint: String?,
        val slowHint: String?,
        val can: List<String>,
        val box: List<Double>?,
        val points: List<List<Double>>,
        val mask: String?,
        val answer: Boolean?,
    )

    private val photos = mapOf(
        "a" to ObjectMaskPhoto(1L, SubjectMaskLensMark(EditSettings(), isX3f = false), X3fMode.NORMAL),
        "aLens" to ObjectMaskPhoto(1L, SubjectMaskLensMark(EditSettings(lens = LensSettings(distortion = true)), isX3f = false), X3fMode.NORMAL),
        "aX3f" to ObjectMaskPhoto(1L, SubjectMaskLensMark(EditSettings(), isX3f = false), X3fMode.LEGACY),
        "b" to ObjectMaskPhoto(2L, SubjectMaskLensMark(EditSettings(), isX3f = false), X3fMode.NORMAL),
    )

    private val allEvents = setOf(
        "open", "draw", "click", "stepBack", "finish", "cancel", "leave", "photoChanged", "modelInstalled",
        "suspend", "resume", "opened", "selected", "settled", "refined", "mayWrite", "written", "notWritten",
    )

    @Test
    fun replaySharedScenarios() {
        val root = JSONObject(resolveSharedFixture("object-select-v1.json").readText())
        assertEquals(1, root.getInt("schemaVersion"))
        verifyInside(root.getJSONObject("inside"))

        val scenarios = root.getJSONArray("scenarios")
        val seenIds = mutableSetOf<String>()
        val seenEvents = mutableSetOf<String>()
        for (i in 0 until scenarios.length()) {
            val scenario = scenarios.getJSONObject(i)
            val id = scenario.getString("id")
            assertTrue("duplicate scenario id: $id", seenIds.add(id))
            replay(id, scenario.getJSONArray("steps"), seenEvents)
        }
        assertEquals("missing events: ${allEvents - seenEvents}", allEvents, seenEvents)
    }

    @Test
    fun hasRoomForObjectMaskRespectsLayersPixelsAndChars() {
        assertTrue(LocalMaskStackSettings().hasRoomForObjectMask)

        val fifteenLayers = LocalMaskStackSettings(List(LocalMaskConstants.MAX_LAYERS - 1) { LocalMaskLayer(id = "l$it") })
        assertTrue(fifteenLayers.hasRoomForObjectMask)
        val sixteenLayers = LocalMaskStackSettings(List(LocalMaskConstants.MAX_LAYERS) { LocalMaskLayer(id = "l$it") })
        assertFalse(sixteenLayers.hasRoomForObjectMask)

        // 2 张 2048x2048 恰好用掉全部 8,388,608 像素额度
        val bigRaster = RasterMask(2048, 2048, "AAAA")
        val twoBig = LocalMaskStackSettings(List(2) {
            LocalMaskLayer(id = "p$it", components = listOf(LocalMaskComponent(id = "c$it", kind = MaskComponentKind.RASTER, raster = bigRaster)))
        })
        assertFalse(twoBig.hasRoomForObjectMask)

        // 剩 512x512 像素时刚好放得下；再少 1 像素就放不下
        val almostFullPixels = RasterMask.MAX_STACK_PIXELS - 512L * 512L
        val exactPixels = listOf(
            RasterMask(2048, 2048, "AAAA"),
            RasterMask(2048, 1920, "AAAA"),
        )
        assertEquals(almostFullPixels, exactPixels.sumOf { it.width.toLong() * it.height })
        assertTrue(stackOf(exactPixels).hasRoomForObjectMask)
        assertFalse(stackOf(exactPixels + RasterMask(1, 1, "AAAA")).hasRoomForObjectMask)

        // 字符额度：655,360 - 32,768 = 622,592，刚好够；多 4 字符就不够
        val chunk = "A".repeat(207_532)
        val almostFullChars = listOf(
            RasterMask(1, 1, chunk),
            RasterMask(1, 1, chunk),
            RasterMask(1, 1, "A".repeat(622_592 - chunk.length * 2)),
        )
        assertTrue(stackOf(almostFullChars).hasRoomForObjectMask)
        assertFalse(stackOf(almostFullChars + RasterMask(1, 1, "AAAA")).hasRoomForObjectMask)
    }

    @Test
    fun selectsOnlyObjectsDistinguishesObjectAndSubjectStacks() {
        assertFalse(LocalMaskStackSettings().selectsOnlyObjects)
        assertTrue(stackOf(listOf(RasterMask(2, 2, "AAAA", "sam2.1-small/object/1;edge=sam"))).selectsOnlyObjects)
        assertFalse(stackOf(listOf(RasterMask(2, 2, "AAAA", "birefnet-768/subject/1"))).selectsOnlyObjects)
        assertFalse(
            stackOf(
                listOf(
                    RasterMask(2, 2, "AAAA", "sam2.1-small/object/1;edge=sam"),
                    RasterMask(2, 2, "AAAA", "birefnet-768/subject/1"),
                ),
            ).selectsOnlyObjects,
        )
    }

    private fun stackOf(rasters: List<RasterMask>): LocalMaskStackSettings = LocalMaskStackSettings(
        rasters.mapIndexed { idx, raster ->
            LocalMaskLayer(id = "l$idx", components = listOf(LocalMaskComponent(id = "c$idx", kind = MaskComponentKind.RASTER, raster = raster)))
        },
    )

    private fun verifyInside(inside: JSONObject) {
        val rect = inside.getJSONArray("rect").toDoubles()
        val coverageArr = inside.getJSONArray("coverage")
        val coverage = ByteArray(coverageArr.length()) { coverageArr.getInt(it).toByte() }
        val raster = RasterMask(inside.getInt("width"), inside.getInt("height"), "eA==", rect = RasterMaskRect(rect[0], rect[1], rect[2], rect[3]))
        val selection = ObjectSelection(raster, coverage, hasFineEdge = true)
        val points = inside.getJSONArray("points")
        assertEquals(6, points.length())
        for (i in 0 until points.length()) {
            val pt = points.getJSONArray(i).toDoubles()
            assertEquals("inside $pt", pt[2] == 1.0, selection.contains(pt[0], pt[1]))
        }
    }

    private fun replay(id: String, steps: JSONArray, seenEvents: MutableSet<String>) {
        val state = ObjectSelectState()
        val tickets = mutableMapOf<String, ObjectSelectState.Ticket>()
        for (index in 0 until steps.length()) {
            val step = steps.getJSONObject(index)
            val event = step.getString("event")
            assertTrue("unknown event $event", event in allEvents)
            seenEvents += event
            val label = "$id, step ${index + 1}"
            val times = if (step.has("times")) step.getInt("times") else 1
            assertTrue(label, times >= 1)
            var lastEffects = emptyList<String>()
            var answer: Boolean? = null
            repeat(times) { iteration ->
                val (rawEffects, mayWrite) = send(event, step, state, tickets, label)
                val recorded = record(rawEffects, state, tickets, label)
                if (iteration > 0) assertEquals("$label repeat ${iteration + 1}", lastEffects, recorded)
                lastEffects = recorded
                answer = mayWrite
            }
            val actual = look(state, lastEffects, answer)
            val expected = Look(
                effects = step.optJSONArray("effects")?.toStrings().orEmpty(),
                tool = step.getString("tool"),
                hint = step.optString("hint").takeIf { step.has("hint") },
                slowHint = step.optString("slowHint").takeIf { step.has("slowHint") },
                can = step.optJSONArray("can")?.toStrings().orEmpty(),
                box = step.optJSONArray("box")?.toDoubles(),
                points = step.optJSONArray("points")?.toPointList().orEmpty(),
                mask = step.optString("mask").takeIf { step.has("mask") },
                answer = if (step.has("answer")) step.getBoolean("answer") else null,
            )
            assertEquals(label, expected, actual)
        }
    }

    private fun send(
        event: String,
        step: JSONObject,
        state: ObjectSelectState,
        tickets: Map<String, ObjectSelectState.Ticket>,
        label: String,
    ): Pair<List<ObjectSelectState.Effect>, Boolean?> {
        fun photo(): ObjectMaskPhoto = requireNotNull(photos[step.getString("photo")]) { "$label: photo" }
        fun ticket(): ObjectSelectState.Ticket {
            val name = step.getString("ticket")
            return requireNotNull(tickets[name]) { "$label: unknown ticket $name" }
        }
        return when (event) {
            "open" -> state.open(photo(), hasRoom = if (step.has("hasRoom")) step.getBoolean("hasRoom") else true) to null
            "draw" -> {
                val drag = step.getJSONArray("drag").toDoubles()
                state.draw(ObjectBox(drag[0], drag[1], drag[2], drag[3])) to null
            }
            "click" -> {
                val at = step.getJSONArray("at").toDoubles()
                val hit = if (step.has("hit") && !step.isNull("hit")) step.getInt("hit") else null
                state.click(at[0], at[1], hit) to null
            }
            "stepBack" -> state.stepBack() to null
            "finish" -> state.finish() to null
            "cancel" -> state.cancel() to null
            "leave" -> state.leave() to null
            "photoChanged" -> state.photoChanged(photo()) to null
            "modelInstalled" -> state.modelInstalled() to null
            "suspend" -> state.suspend() to null
            "resume" -> state.resume() to null
            "opened" -> state.opened(ticket(), openFailure(step.getString("result"), label)) to null
            "selected" -> state.selected(ticket(), selectionOutcome(step.getString("result"), label)) to null
            "settled" -> state.settled(ticket()) to null
            "refined" -> state.refined(ticket(), selectionOutcome(step.getString("result"), label)) to null
            "mayWrite" -> emptyList<ObjectSelectState.Effect>() to state.mayWrite(ticket(), photo())
            "written" -> state.written(ticket()) to null
            "notWritten" -> state.notWritten(ticket()) to null
            else -> error("$label: unknown event $event")
        }
    }

    private fun record(
        effects: List<ObjectSelectState.Effect>,
        state: ObjectSelectState,
        tickets: MutableMap<String, ObjectSelectState.Ticket>,
        label: String,
    ): List<String> {
        fun name(ticket: ObjectSelectState.Ticket): String {
            val photoKey = photos.entries.firstOrNull { it.value == ticket.photo }?.key ?: "?"
            val id = "$photoKey.${ticket.opening}.${ticket.ask}"
            tickets[id] = ticket
            return id
        }
        return effects.map { effect ->
            when (effect) {
                is ObjectSelectState.Effect.Open -> "open ${name(effect.ticket)}"
                is ObjectSelectState.Effect.Select -> {
                    assertEquals("$label: select prompt", state.prompt, effect.prompt)
                    "select ${name(effect.ticket)}"
                }
                is ObjectSelectState.Effect.Settle -> "settle ${name(effect.ticket)}"
                is ObjectSelectState.Effect.Refine -> {
                    assertEquals("$label: refine prompt", state.prompt, effect.prompt)
                    "refine ${name(effect.ticket)}"
                }
                is ObjectSelectState.Effect.Write -> "write ${name(effect.ticket)} ${effect.selection.raster.source.orEmpty()}"
                ObjectSelectState.Effect.CancelRefine -> "cancelRefine"
                ObjectSelectState.Effect.Cancel -> "cancel"
                ObjectSelectState.Effect.Idle -> "idle"
                ObjectSelectState.Effect.Close -> "close"
            }
        }
    }

    private fun look(state: ObjectSelectState, effects: List<String>, answer: Boolean?): Look {
        val hint = hintName(state.hint(slow = false))
        val slow = hintName(state.hint(slow = true))
        val can = buildList {
            if (state.canStepBack) add("stepBack")
            if (state.canFinish) add("finish")
        }
        return Look(
            effects = effects,
            tool = when {
                state.isFinishing -> "finishing"
                state.isOpen -> "open"
                else -> "closed"
            },
            hint = hint,
            slowHint = if (slow == hint) null else slow,
            can = can,
            box = state.prompt.box?.let { listOf(it.x0, it.y0, it.x1, it.y1) },
            points = state.prompt.points.map { listOf(it.x, it.y, if (it.add) 1.0 else 0.0) },
            mask = state.selection?.raster?.source,
            answer = answer,
        )
    }

    private fun openFailure(raw: String, label: String): ObjectMaskFailure? =
        if (raw == "ready") null else requireNotNull(failure(raw)) { "$label: unknown opened result $raw" }

    private fun selectionOutcome(raw: String, label: String): ObjectSelectState.Outcome {
        if (raw == "nothing") return ObjectSelectState.Outcome.Success(null)
        failure(raw)?.let { return ObjectSelectState.Outcome.Failure(it) }
        assertNotEquals("$label: unexpected ready", "ready", raw)
        val raster = RasterMask(2, 1, "eA==", source = raw)
        return ObjectSelectState.Outcome.Success(
            ObjectSelection(raster, byteArrayOf(255.toByte(), 0), hasFineEdge = raw.startsWith("fine")),
        )
    }

    private fun failure(raw: String): ObjectMaskFailure? = when (raw) {
        "modelMissing" -> ObjectMaskFailure.MODEL_MISSING
        "unsupported" -> ObjectMaskFailure.UNSUPPORTED
        "outOfMemory" -> ObjectMaskFailure.OUT_OF_MEMORY
        "maskTooLarge" -> ObjectMaskFailure.MASK_TOO_LARGE
        "cancelled" -> ObjectMaskFailure.CANCELLED
        "failed" -> ObjectMaskFailure.FAILED
        else -> null
    }

    private fun hintName(hint: ObjectSelectState.Hint?): String? = when (hint) {
        null -> null
        ObjectSelectState.Hint.ModelMissing -> "modelMissing"
        ObjectSelectState.Hint.Preparing -> "preparing"
        ObjectSelectState.Hint.Draw -> "draw"
        ObjectSelectState.Hint.Finding -> "finding"
        ObjectSelectState.Hint.Correct -> "correct"
        ObjectSelectState.Hint.StillWrong -> "stillWrong"
        ObjectSelectState.Hint.Refining -> "refining"
        is ObjectSelectState.Hint.NoticeHint -> when (hint.notice) {
            ObjectSelectState.Notice.NOTHING_FOUND -> "nothingFound"
            ObjectSelectState.Notice.EDGES_NOT_REFINED -> "edgesNotRefined"
            ObjectSelectState.Notice.PHOTO_CHANGED -> "photoChanged"
            ObjectSelectState.Notice.TOO_MANY_POINTS -> "tooManyPoints"
            ObjectSelectState.Notice.FAILED -> "failed"
            ObjectSelectState.Notice.UNSUPPORTED -> "unsupported"
            ObjectSelectState.Notice.MASK_TOO_LARGE -> "maskTooLarge"
            ObjectSelectState.Notice.OUT_OF_MEMORY -> "outOfMemory"
            ObjectSelectState.Notice.STACK_FULL -> "stackFull"
        }
    }

    private fun JSONArray.toStrings(): List<String> = List(length(), ::getString)
    private fun JSONArray.toDoubles(): List<Double> = List(length(), ::getDouble)
    private fun JSONArray.toPointList(): List<List<Double>> = List(length()) { getJSONArray(it).toDoubles() }
}
