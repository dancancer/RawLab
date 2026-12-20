package com.rawlab.android.engine

import com.rawlab.android.R
import com.rawlab.android.i18n.AppStrings
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.util.Locale
import javax.xml.parsers.DocumentBuilderFactory

class HDRProcessingExceptionTest {
    private val resourceDirs = mapOf(
        "en" to "values",
        "zh-Hans" to "values-b+zh+Hans",
        "de" to "values-de",
        "fr" to "values-fr",
        "ja" to "values-ja",
        "es" to "values-es",
    )

    private fun resRoot(): File {
        val candidates = listOf(
            File("src/main/res"),
            File("app/src/main/res"),
            File("RawLabAndroid/app/src/main/res"),
        )
        return candidates.first { File(it, "values/editor_strings.xml").isFile }
    }

    private fun unquoteAndroidString(raw: String): String {
        val trimmed = if (raw.startsWith('"') && raw.endsWith('"') && raw.length >= 2) {
            raw.substring(1, raw.length - 1)
        } else {
            raw
        }
        return trimmed.replace(Regex("""\\(.)""")) { match ->
            when (match.groupValues[1]) {
                "n" -> "\n"
                "t" -> "\t"
                "r" -> "\r"
                else -> match.groupValues[1]
            }
        }
    }

    private fun loadLocaleStrings(localeTag: String): Map<Int, String> {
        val dir = File(resRoot(), resourceDirs.getValue(localeTag))
        val byName = mutableMapOf<String, String>()
        for (fileName in listOf("strings.xml", "editor_strings.xml")) {
            val file = File(dir, fileName)
            val doc = DocumentBuilderFactory.newInstance().newDocumentBuilder().parse(file)
            val nodes = doc.getElementsByTagName("string")
            for (i in 0 until nodes.length) {
                val node = nodes.item(i)
                val name = node.attributes.getNamedItem("name")?.nodeValue ?: continue
                byName[name] = unquoteAndroidString(node.textContent.orEmpty())
            }
        }
        val byId = mutableMapOf<Int, String>()
        for (field in R.string::class.java.fields) {
            val value = byName[field.name] ?: continue
            byId[field.getInt(null)] = value
        }
        return byId
    }

    private fun <T> withLocaleStrings(localeTag: String, block: () -> T): T {
        val strings = loadLocaleStrings(localeTag)
        val locale = Locale.forLanguageTag(localeTag)
        return AppStrings.withResolverForTests(
            text = { id -> strings.getValue(id) },
            format = { id, args -> String.format(locale, strings.getValue(id), *args) },
            block = block,
        )
    }

    @Test
    fun shortfallOomIncludesExactNeededAvailableAndActionsAcrossAllLocales() {
        val neededBytes = 6871947674L
        val availableBytes = 4187593114L
        for (localeTag in resourceDirs.keys) {
            withLocaleStrings(localeTag) {
                val error = HDRProcessingException(
                    status = 5,
                    reason = 10,
                    field = 1,
                    hasMemoryShortfall = true,
                    neededBytes = neededBytes,
                    availableBytes = availableBytes,
                    neededLabel = "6.4 GiB",
                    availableLabel = "3.9 GiB",
                )
                val message = error.message.orEmpty()
                assertEquals(5, error.status)
                assertEquals(10, error.reason)
                assertEquals(1, error.field)
                assertEquals(neededBytes, error.neededBytes)
                assertEquals(availableBytes, error.availableBytes)
                assertEquals("6.4 GiB", error.neededLabel)
                assertEquals("3.9 GiB", error.availableLabel)
                assertTrue("$localeTag missing needed label: $message", message.contains("6.4 GiB"))
                assertTrue("$localeTag missing available label: $message", message.contains("3.9 GiB"))
                assertTrue("$localeTag missing SDR option: $message", message.contains("SDR"))
                assertFalse("$localeTag leaked format specifier: $message", message.contains("%1\$s"))
                assertFalse("$localeTag leaked format specifier: $message", message.contains("%2\$s"))

                if (localeTag == "en") {
                    assertTrue(message, message.contains("needs 6.4 GiB"))
                    assertTrue(message, message.contains("3.9 GiB available"))
                    assertTrue(message, message.contains("smaller size"))
                } else if (localeTag == "zh-Hans") {
                    assertTrue(message, message.contains("需要 6.4 GiB"))
                    assertTrue(message, message.contains("当前可用 3.9 GiB"))
                    assertTrue(message, message.contains("缩小导出尺寸"))
                }
            }
        }
    }

    @Test
    fun fallbackOomWithoutShortfallOffersSdrAndSmallerSizeWithoutPlaceholders() {
        for (localeTag in resourceDirs.keys) {
            withLocaleStrings(localeTag) {
                val direct = HDRProcessingException(5, 10, 2)
                val noShortfall = HDRProcessingException(
                    status = 5,
                    reason = 10,
                    field = 2,
                    hasMemoryShortfall = false,
                    neededBytes = 0L,
                    availableBytes = 0L,
                    neededLabel = null,
                    availableLabel = null,
                )
                val blankLabels = HDRProcessingException(
                    status = 5,
                    reason = 10,
                    field = 2,
                    hasMemoryShortfall = true,
                    neededBytes = 6144L * 1024L * 1024L,
                    availableBytes = 3072L * 1024L * 1024L,
                    neededLabel = "",
                    availableLabel = null,
                )

                assertNull(direct.neededBytes)
                assertNull(direct.availableBytes)
                assertNull(direct.neededLabel)
                assertNull(direct.availableLabel)
                assertNull(noShortfall.neededBytes)
                assertNull(noShortfall.availableBytes)
                assertEquals(6144L * 1024L * 1024L, blankLabels.neededBytes)
                assertEquals(3072L * 1024L * 1024L, blankLabels.availableBytes)
                assertNull(blankLabels.neededLabel)
                assertNull(blankLabels.availableLabel)

                val message = direct.message.orEmpty()
                assertEquals(message, noShortfall.message)
                assertEquals(message, blankLabels.message)
                assertTrue("$localeTag missing SDR option: $message", message.contains("SDR"))
                assertFalse("$localeTag leaked format specifier: $message", message.contains("%1\$s"))
                assertFalse("$localeTag leaked format specifier: $message", message.contains("%2\$s"))

                if (localeTag == "en") {
                    assertTrue(message, message.contains("smaller size"))
                    assertFalse(message, message.contains("needs "))
                } else if (localeTag == "zh-Hans") {
                    assertTrue(message, message.contains("缩小导出尺寸"))
                    assertFalse(message, message.contains("需要 "))
                }
            }
        }
    }

    @Test
    fun nonOomReasonsRetainExistingLocalizedMessages() {
        withLocaleStrings("zh-Hans") {
            val cameraError = HDRProcessingException(2, 19, 11)
            assertEquals("无效或不可用的相机显影设置（白平衡或镜头校正）。", cameraError.message)
            assertNull(cameraError.neededBytes)
            assertNull(cameraError.neededLabel)
        }
    }
}
