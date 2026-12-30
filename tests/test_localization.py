import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts/localization"))
import formats
SHARED_SWIFT_SOURCES = [path for path in (ROOT / "Shared").rglob("*.swift")
                        if "tests" not in path.relative_to(ROOT / "Shared").parts]
SHARED_CLIENT_SCOPED_SWIFT = {
    "RawLabMac": set(),
    "RawLab/RawLab": {
        "BatchSettingsSummary.swift",
        "FileDigestCache.swift",
        "FilmPresentation.swift",
        "PhotoSourceFile.swift",
        "RecentPhotoStore.swift",
        "RetentionPolicy.swift",
    },
}


def shared_swift_sources_for(client):
    excluded = set().union(*(files for owner, files in SHARED_CLIENT_SCOPED_SWIFT.items() if owner != client))
    return [path for path in SHARED_SWIFT_SOURCES
            if "RawLabKit" not in path.parts or path.name not in excluded]
LANGUAGES = ("en", "zh-Hans", "de", "fr", "ja", "es")
PRINTF = re.compile(r"%(?:\d+\$)?[-+0 #]*(?:\d+)?(?:\.\d+)?(?:[hlLzjt]+)?[@diufegsc]", re.I)
APPLE_PRINTF = re.compile(r"%(?:(\d+)\$)?([-+0 #]*(?:\d+)?(?:\.\d+)?(?:[hlLzjt]+)?[@diufegsc])", re.I)
APPLE_CLIENTS = {"RawLabMac": "RawLabMac/Sources", "RawLab/RawLab": "RawLab/RawLab"}
CJK = re.compile(r"[一-鿿]")
TOKEN = re.compile(r'"(?:[^"\\\n]|\\.)*"|//.*')


def windows_sources():
    directory = ROOT / "RawLabWindows"
    return sorted(path for path in directory.rglob("*.cs")
                  if not {"tests", "bin", "obj"}.intersection(path.relative_to(directory).parts))


def windows_xaml_sources():
    directory = ROOT / "RawLabWindows"
    return sorted(path for path in directory.rglob("*.xaml")
                  if not {"tests", "bin", "obj"}.intersection(path.relative_to(directory).parts))


def use_plutil(parser=None):
    chosen = parser or os.environ.get("RAWLAB_APPLE_STRINGS_PARSER")
    if chosen in (None, ""):
        return sys.platform == "darwin" and shutil.which("plutil") is not None
    if chosen == "plutil":
        return True
    if chosen == "python":
        return False
    raise ValueError(f"Unknown Apple .strings parser: {chosen}")


def apple_catalog(path, parser=None):
    if use_plutil(parser):
        return json.loads(subprocess.check_output(
            ["plutil", "-convert", "json", "-o", "-", str(path)], stderr=subprocess.PIPE))
    return formats.read_apple(Path(path).read_text(encoding="utf-8"))


def apple_placeholders(text):
    tokens = list(APPLE_PRINTF.finditer(text.replace("%%", "")))
    if len({bool(match[1]) for match in tokens}) > 1:
        return [("mixed", match[0]) for match in tokens]
    return sorted(
        (int(match[1]) if match[1] else index, "%" + match[2])
        for index, match in enumerate(tokens, 1)
    )


def windows_catalog(language):
    return json.loads((ROOT / "RawLabWindows/Resources/Localization" / (language + ".json")).read_text())


def decode(literal):
    try:
        return json.loads(literal)
    except ValueError:
        return literal[1:-1]


def code_literals(path):
    for number, line in enumerate(path.read_text().splitlines(), 1):
        for token in TOKEN.findall(line):
            if token.startswith("//"):
                break
            yield number, line, decode(token)


def untranslated(files, catalog, call, internal=lambda path, line, text: False):
    """既不是翻译键、也不在翻译调用里的中文字面量；本地化模块自身的母语名称除外"""
    return sorted(f"{path.relative_to(ROOT)}:{number}: {text}"
                  for path in files if path.stem != "Localization"
                  for number, line, text in code_literals(path)
                  if CJK.search(text) and text not in catalog and call not in line and not internal(path, line, text))


def windows_internal_group(path, line, text):
    return text == "输入" and (
        path.name == "Adjustments.cs" and ("new(Parameter." in line or 'if (group ==' in line)
        or path.name == "MainWindow.Commands.cs" and "ResetGroups=" in line)


def xaml_literals(path):
    """XAML 属性值或元素正文里的中文：界面文字只能经由 DynamicResource；Tag 是给代码用的标识，不显示"""
    for number, line in enumerate(path.read_text().splitlines(), 1):
        for name, value, body in re.findall(r'([\w.:]+)="([^"{][^"]*)"|>([^<>]+)<', line):
            text = body or (value if name != "Tag" else "")
            if CJK.search(text):
                yield f"{path.name}:{number}: {text.strip()}"


def android_catalogs():
    directories = {"en": "values", "zh-Hans": "values-b+zh+Hans", "de": "values-de",
                   "fr": "values-fr", "ja": "values-ja", "es": "values-es"}
    return {language: {element.attrib["name"]: "".join(element.itertext())
                       for path in (ROOT / "RawLabAndroid/app/src/main/res" / directory).glob("*.xml")
                       for element in ET.parse(path).getroot() if element.tag == "string"}
            for language, directory in directories.items()}


class GeneratorSourceTests(unittest.TestCase):
    def test_hdr_camera_development_diagnostic_uses_shared_wording(self):
        key = "无效或不可用的相机显影设置（白平衡或镜头校正）。"
        shared = json.loads((ROOT / "Shared/strings/common/catalog.json").read_text())
        self.assertTrue(key in shared, "HDR camera development wording must be shared")
        self.assertEqual(set(shared[key]), set(LANGUAGES))
        for client in ("macos", "ios", "windows", "android"):
            platform = json.loads((ROOT / f"Shared/strings/platforms/{client}.json").read_text())
            native_key = "hdr_camera_development_unavailable" if client == "android" else key
            with self.subTest(client=client):
                self.assertEqual(platform["entries"][native_key]["source"], key)
                self.assertNotIn(key, platform["unique"])
                self.assertNotIn(key, platform["overrides"])

    def test_hdr_camera_development_diagnostic_maps_to_camera_wording(self):
        key = "无效或不可用的相机显影设置（白平衡或镜头校正）。"
        mappings = (
            ("Shared/RawLabAppleUI/HDRSource.swift", r'case SONY2FUJI_HDR_REASON_CAMERA_DEVELOPMENT:\s*return L10n\.text\("([^"]+)"\)', key),
            ("RawLabWindows/Core/HDRSourceInfo.cs", r'19\s*=>\s*Loc\.Text\("([^"]+)"\)', key),
            ("RawLabAndroid/app/src/main/java/com/rawlab/android/engine/HDRProcessingException.kt",
             r'19\s*->\s*AppStrings\.text\(R\.string\.([a-z_]+)\)', "hdr_camera_development_unavailable"),
        )
        for path, pattern, expected in mappings:
            with self.subTest(path=path):
                match = re.search(pattern, (ROOT / path).read_text())
                self.assertIsNotNone(match)
                self.assertEqual(match[1], expected)

    def test_generated_catalogs_have_no_unowned_entries(self):
        result = subprocess.run(
            [sys.executable, str(ROOT / "scripts/localization/generate.py"), "--check"],
            capture_output=True, text=True, cwd=ROOT,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_check_rejects_drift_missing_files_and_unowned_resources_without_writing(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-localization-") as name:
            root = Path(name)
            shutil.copytree(ROOT / "Shared/strings", root / "Shared/strings")
            self.assertEqual(self.run_generator(root).returncode, 0)
            self.assertEqual(self.run_generator(root, "--check").returncode, 0)
            path = root / "RawLabWindows/Resources/Localization/en.json"
            original = path.read_bytes()
            path.write_bytes(original + b"\n")
            self.assertNotEqual(self.run_generator(root, "--check").returncode, 0)
            self.assertEqual(path.read_bytes(), original + b"\n")
            path.unlink()
            self.assertNotEqual(self.run_generator(root, "--check").returncode, 0)
            path.write_bytes(original)
            rogue = root / "RawLabAndroid/app/src/main/res/values/extra.xml"
            rogue.write_text('<resources><string name="rogue">Unowned</string></resources>')
            self.assertIn("Unowned catalog", self.run_generator(root, "--check").stderr)

    def test_one_source_change_updates_all_four_clients(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-localization-") as name:
            root = Path(name)
            shutil.copytree(ROOT / "Shared/strings", root / "Shared/strings")
            path = root / "Shared/strings/common/catalog.json"
            source = json.loads(path.read_text())
            source["语言"]["en"] = "Changed language label"
            source["从文件导入"]["en"] = "Changed file source"
            source["照片"]["en"] = "Changed photo source"
            path.write_text(json.dumps(source, ensure_ascii=False))
            self.assertEqual(self.run_generator(root).returncode, 0)
            for native in ("RawLabMac/Resources/en.lproj/Localizable.strings",
                           "RawLab/RawLab/Resources/en.lproj/Localizable.strings",
                           "RawLabWindows/Resources/Localization/en.json",
                           "RawLabAndroid/app/src/main/res/values/strings.xml"):
                self.assertIn("Changed language label", (root / native).read_text(), native)
            ios = root / "RawLab/RawLab/Resources/en.lproj/Localizable.strings"
            self.assertIn('"从文件导入" = "Changed file source";', ios.read_text())
            android = root / "RawLabAndroid/app/src/main/res/values/strings.xml"
            self.assertIn('name="open_file">"Import from files"</string>', android.read_text())
            windows = root / "RawLabWindows/Resources/Localization/en.json"
            self.assertEqual(json.loads(windows.read_text())["照片"], "Photos")

    def run_generator(self, root, *arguments):
        return subprocess.run([sys.executable, str(ROOT / "scripts/localization/generate.py"),
                               "--root", str(root), *arguments], capture_output=True, text=True)


class GeneratorFormatTests(unittest.TestCase):
    def test_native_placeholders_keep_types_precision_and_literal_percent(self):
        for style, native, neutral, slots in (
            ("apple", "%@ · %@%%", "{0} · {1}%", ["%@", "%@"]),
            ("android", "%1$+.1f · %2$d%%", "{0} · {1}%", ["%1$+.1f", "%2$d"]),
            ("windows", "{0:0.#} / {1:P1}", "{0} / {1}", ["{0:0.#}", "{1:P1}"]),
        ):
            self.assertEqual(formats.normalize(native, style), (neutral, slots))
            self.assertEqual(formats.render(neutral, slots, style), native)

    def test_reordered_placeholders_keep_argument_positions(self):
        self.assertEqual(formats.render("{1} / {0}%", ["%@", "%@"], "apple"), "%2$@ / %1$@%%")
        self.assertEqual(formats.render("{1} / {0}", ["%1$d", "%2$s"], "android"), "%2$s / %1$d")

    def test_dotnet_literal_braces_do_not_become_arguments(self):
        native = "{{0}} {0,8:0.#}"
        neutral, slots = formats.normalize(native, "windows")
        self.assertEqual((neutral, slots), ("{{0}} {0}", ["{0,8:0.#}"]))
        self.assertEqual(formats.render(neutral, slots, "windows"), native)

    def test_conflicting_formats_for_one_argument_are_not_silently_lost(self):
        for native, style in (("%1$d %1$s", "android"), ("{0:0.#} {0:P1}", "windows")):
            with self.assertRaises(ValueError):
                formats.normalize(native, style)

    def test_apple_escaping_round_trips(self):
        value = '引号 " 和反斜杠 \\、换行\n下一行\t结束'
        text = formats.apple_quote(value) + " = " + formats.apple_quote(value) + ";\n"
        self.assertEqual(formats.read_apple(text), {value: value})
        with self.assertRaises(ValueError):
            formats.read_apple(text + text)
        with self.assertRaises(ValueError):
            formats.read_apple(text + "invalid")

    def test_apple_catalog_fallback_matches_plutil_and_rejects_invalid_strings(self):
        has_plutil = sys.platform == "darwin" and shutil.which("plutil") is not None
        env = {k: v for k, v in os.environ.items() if k != "RAWLAB_APPLE_STRINGS_PARSER"}
        for client in APPLE_CLIENTS:
            for language in LANGUAGES:
                relative = f"{client}/Resources/{language}.lproj/Localizable.strings"
                path = ROOT / relative
                parsed = apple_catalog(path, parser="python")
                self.assertGreater(len(parsed), 100, relative)
                with mock.patch.dict(os.environ, env, clear=True), \
                     mock.patch.object(subprocess, "check_output", side_effect=AssertionError("unexpected plutil call")):
                    with mock.patch.object(sys, "platform", "linux"):
                        self.assertEqual(apple_catalog(path), parsed, relative)
                    with mock.patch.object(shutil, "which", return_value=None):
                        self.assertEqual(apple_catalog(path), parsed, relative)
                if has_plutil:
                    self.assertEqual(apple_catalog(path, parser="plutil"), parsed, relative)
        with tempfile.TemporaryDirectory(prefix="rawlab-localization-") as name:
            invalid = Path(name) / "Localizable.strings"
            invalid.write_text('"broken" = "missing semicolon"\n', encoding="utf-8")
            with self.assertRaises(ValueError):
                apple_catalog(invalid, parser="python")
            with self.assertRaises(ValueError):
                apple_catalog(invalid, parser="unknown")
            if has_plutil:
                with self.assertRaises(subprocess.CalledProcessError):
                    apple_catalog(invalid, parser="plutil")

    def test_android_escaping_handles_resource_prefix_and_whitespace(self):
        for value, expected in (
            ('@a & <b> \' " \\ \n', r'"\@a &amp; &lt;b&gt; \' \" \\ \n"'),
            ("?help", r'"\?help"'),
        ):
            escaped = formats.android_quote(value)
            self.assertEqual(escaped, expected)
            element = ET.fromstring("<string>" + escaped + "</string>")
            self.assertEqual(formats.android_unquote(element.text), value)

    def test_android_literal_percent_is_not_a_format_argument(self):
        import generate
        outputs = generate.generated(ROOT)
        path = "RawLabAndroid/app/src/main/res/values/editor_strings.xml"
        entries = {entry.attrib["name"]: entry for entry in ET.fromstring(outputs[path])}
        for key in ("lut_preview_conditions_display", "lut_preview_conditions_raw"):
            self.assertEqual(entries[key].get("formatted"), "false")
            self.assertIn("100%", formats.android_unquote(entries[key].text))
        formatted = [entry for entry in entries.values() if "%1$" in (entry.text or "")]
        self.assertTrue(formatted)
        self.assertTrue(all(entry.get("formatted") != "false" for entry in formatted))

    def test_missing_or_extra_arguments_are_rejected(self):
        for text in ("{1}", "no placeholder", "{0} {2}"):
            with self.assertRaises(ValueError):
                formats.render(text, ["%1$d"], "android")


class LocalizationTests(unittest.TestCase):

    def test_complete_privacy_units_preserve_the_macos_paragraph_in_every_language(self):
        catalog = json.loads((ROOT / "Shared/strings/common/catalog.json").read_text())
        first = "开启后，由阿里云处理功能使用次数，数据存储在中国大陆；SDK 可能采集设备标识、设备与系统信息、网络/IP、地区及会话信息。"
        second = "不采集照片、预览、文件名、路径、EXIF 或 AI 内容。关闭后停止新采集，已发出的请求无法撤回。"
        for language in LANGUAGES:
            separator = "" if language in ("zh-Hans", "ja") else " "
            self.assertEqual(catalog[first][language] + separator + catalog[second][language], catalog[first + second][language], language)

    def test_master_recipe_and_hsl_coverage(self):
        recipes = json.loads((ROOT / "Shared/master-recipes.json").read_text())
        keys = {recipe[field] for recipe in recipes for field in ("subtitle", "summary")}
        keys.update(("色相", "饱和度", "明度", "红", "橙", "黄", "绿", "青", "蓝", "紫", "洋红", "重置 HSL"))
        for language in LANGUAGES:
            for client in APPLE_CLIENTS:
                catalog = apple_catalog(ROOT / client / "Resources" / (language + ".lproj") / "Localizable.strings")
                self.assertTrue(keys <= catalog.keys(), (client, language, keys - catalog.keys()))
            catalog = windows_catalog(language)
            self.assertTrue(keys <= catalog.keys(), (language, keys - catalog.keys()))

    def test_recipe_names_are_localized(self):
        recipes = json.loads((ROOT / "Shared/master-recipes.json").read_text())
        names = {recipe["name"] for recipe in recipes if CJK.search(recipe["name"])}
        self.assertTrue(names)
        for language in LANGUAGES:
            catalogs = {client: apple_catalog(ROOT / client / "Resources" / (language + ".lproj") / "Localizable.strings")
                        for client in APPLE_CLIENTS}
            catalogs["RawLabWindows"] = windows_catalog(language)
            for client, catalog in catalogs.items():
                self.assertTrue(names <= catalog.keys(), (client, language, names - catalog.keys()))
                if language in ("en", "de", "fr", "es"):
                    self.assertEqual([catalog[n] for n in names if CJK.search(catalog[n])], [], (client, language))
        raw = re.compile(r"(?<!L10n\.text\()(?<!Loc\.Text\()\b\w*[Rr]ecipe\??\.(?:name|Name)\b")
        mapped = re.compile(r"[Rr]ecipe\w*\??\.map\b.*\$0\.name\b")
        sources = [*(ROOT / "RawLabMac/Sources").rglob("*.swift"), *(ROOT / "RawLab/RawLab/UI").rglob("*.swift"),
                   *windows_sources()]
        hits = [f"{p.relative_to(ROOT)}:{n}" for p in sources for n, line in enumerate(p.read_text().splitlines(), 1)
                if raw.search(line) or mapped.search(line)]
        self.assertEqual(hits, [])

    def test_linux_master_recipe_localization(self):
        recipes = json.loads((ROOT / "Shared/master-recipes.json").read_text(encoding="utf-8"))
        strings_header = (ROOT / "RawLabLinux/Generated/Strings.g.h").read_text(encoding="utf-8")
        entries = {}
        for match in re.finditer(
            r'\{\s*"((?:[^"\\]|\\.)*)"\s*,\s*\{\s*'
            r'"((?:[^"\\]|\\.)*)"\s*,\s*"((?:[^"\\]|\\.)*)"\s*,\s*"((?:[^"\\]|\\.)*)"\s*,\s*'
            r'"((?:[^"\\]|\\.)*)"\s*,\s*"((?:[^"\\]|\\.)*)"\s*,\s*"((?:[^"\\]|\\.)*)"\s*\}\s*\}',
            strings_header,
        ):
            key = json.loads('"' + match.group(1) + '"')
            entries[key] = {
                lang: json.loads('"' + match.group(idx) + '"')
                for idx, lang in enumerate(("zh-Hans", "en", "de", "fr", "ja", "es"), start=2)
            }

        expected_keys = {recipe[field] for recipe in recipes for field in ("subtitle", "summary")}
        expected_keys.update(recipe["name"] for recipe in recipes if CJK.search(recipe["name"]))
        self.assertTrue(expected_keys)
        self.assertEqual(sorted(expected_keys - entries.keys()), [])
        for lang in ("en", "de", "fr", "es"):
            leaked = [key for key in sorted(expected_keys) if CJK.search(entries[key][lang])]
            self.assertEqual(leaked, [], (lang, leaked))

        catalog_cpp = (ROOT / "RawLabLinux/Bridge/CatalogModels.cpp").read_text(encoding="utf-8")
        variant_match = re.search(
            r"QVariantList\s+CatalogRepository::masterRecipesVariant\s*\(\s*\)\s*const\s*\{([\s\S]*?)\n\}",
            catalog_cpp,
        )
        self.assertIsNotNone(variant_match)
        variant_body = variant_match.group(1)
        for field in ("name", "subtitle", "summary"):
            self.assertRegex(
                variant_body,
                rf'm\.insert\(QStringLiteral\("{field}"\),\s*localizedText\(r\.{field}\)\);',
            )

        dev_cpp = (ROOT / "RawLabLinux/Bridge/DevelopController.cpp").read_text(encoding="utf-8")
        title_match = re.search(
            r"QString\s+DevelopController::activeLookTitle\s*\(\s*\)\s*const\s*\{([\s\S]*?)\n\}",
            dev_cpp,
        )
        self.assertIsNotNone(title_match)
        self.assertRegex(title_match.group(1), r"return\s+(?:trKey|localizedText)\(r->name\);")

        raw_linux_recipe = re.compile(
            r"(?<!localizedText\()(?<!trKey\()\b(?:recipe|mr|r)(?:->|\.)(?:name|subtitle|summary)\b"
        )
        linux_root = ROOT / "RawLabLinux"
        linux_hits = []
        for path in sorted(p for p in linux_root.rglob("*") if p.suffix in (".cpp", ".h")):
            rel = path.relative_to(linux_root)
            if set(rel.parts) & {"Generated", "tests", "build"}:
                continue
            for lineno, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
                code = line.split("//", 1)[0]
                if raw_linux_recipe.search(code):
                    linux_hits.append(f"{path.relative_to(ROOT)}:{lineno}: {code.strip()}")
        self.assertEqual(linux_hits, [])

    def assert_parity(self, catalogs, signature):
        english = catalogs["en"]
        self.assertGreater(len(english), 100)
        for language, catalog in catalogs.items():
            self.assertEqual(set(english), set(catalog), language)
            for key, value in catalog.items():
                self.assertTrue(value.strip(), (language, key))
                expected = signature(key)
                if expected:
                    self.assertEqual(expected, signature(value), (language, key))

    def test_apple_catalogs_and_source_coverage(self):
        for client, sources in APPLE_CLIENTS.items():
            with self.subTest(client=client):
                catalogs = {lang: apple_catalog(ROOT / client / "Resources" / (lang + ".lproj") / "Localizable.strings")
                            for lang in LANGUAGES}
                self.assert_parity(catalogs, apple_placeholders)
                missing = sorted({(source.name, json.loads('"' + raw + '"'))
                                  for source in list((ROOT / sources).rglob("*.swift")) + shared_swift_sources_for(client)
                                  for raw in re.findall(r'L10n\.(?:text|format)\("((?:[^"\\]|\\.)*)"', source.read_text())
                                  if json.loads('"' + raw + '"') not in catalogs["en"]})
                self.assertEqual(missing, [], client)
                for key in ("细节优先", "去噪优先", "自定义", "跟随系统"):
                    self.assertIn(key, catalogs["en"])

    def test_source_literals_are_translated(self):
        for client, sources in APPLE_CLIENTS.items():
            catalog = apple_catalog(ROOT / client / "Resources/en.lproj/Localizable.strings")
            files = list((ROOT / sources).rglob("*.swift")) + shared_swift_sources_for(client)
            self.assertEqual(untranslated(files, catalog, "L10n."), [], client)
        windows = ROOT / "RawLabWindows"
        self.assertEqual(untranslated(windows_sources(), windows_catalog("en"), "Loc.", windows_internal_group), [], "RawLabWindows")
        self.assertEqual([hit for path in windows_xaml_sources() for hit in xaml_literals(path)], [], "XAML")

    def test_android_catalogs(self):
        catalogs = android_catalogs()
        self.assert_parity(catalogs, lambda s: sorted(PRINTF.findall(s.replace("%%", ""))))
        missing = sorted({(source.name, key) for source in (ROOT / "RawLabAndroid/app/src/main/java").rglob("*.kt")
                          for key in re.findall(r"R\.string\.(\w+)", source.read_text()) if key not in catalogs["en"]})
        self.assertEqual(missing, [])
        for recipe in json.loads((ROOT / "Shared/master-recipes.json").read_text()):
            self.assertIn("recipe_subtitle_" + recipe["id"], catalogs["en"])

    def test_android_recipe_names_are_localized(self):
        catalogs = android_catalogs()
        recipes = json.loads((ROOT / "Shared/master-recipes.json").read_text())
        keys = {"recipe_name_" + recipe["id"] for recipe in recipes if CJK.search(recipe["name"])}
        self.assertTrue(keys)
        for language, catalog in catalogs.items():
            self.assertTrue(keys <= catalog.keys(), (language, keys - catalog.keys()))
            if language in ("en", "de", "fr", "es"):
                self.assertEqual([key for key in keys if CJK.search(catalog[key])], [], language)
        raw = re.compile(r"\b(?:recipe|masterRecipe)\??\.name\b|recipes\.\w+\s*\{[^}]*\}\??\.name\b")
        sources = [path for path in (ROOT / "RawLabAndroid/app/src/main/java").rglob("*.kt") if path.name != "AppStrings.kt"]
        hits = [f"{p.relative_to(ROOT)}:{n}" for p in sources for n, line in enumerate(p.read_text().splitlines(), 1)
                if raw.search(line)]
        self.assertEqual(hits, [])

    def test_windows_catalogs(self):
        catalogs = {language: windows_catalog(language) for language in LANGUAGES}
        self.assert_parity(catalogs, lambda s: sorted(re.findall(r"\{\d+(?:[^{}]*)\}", s)))
        windows = ROOT / "RawLabWindows"
        keys = {json.loads('"' + raw + '"') for source in windows_sources()
                for raw in re.findall(r'Loc\.(?:Text|Format)\("((?:[^"\\]|\\.)*)"', source.read_text())}
        for source in windows_xaml_sources():
            ET.parse(source)
            keys.update(re.findall(r"\{DynamicResource '([^']+)'\}", source.read_text()))
        self.assertEqual(sorted(keys - catalogs["en"].keys()), [])

    def test_ios_catalog_terms(self):
        catalog = {
            language: apple_catalog(ROOT / f"RawLab/RawLab/Resources/{language}.lproj/Localizable.strings")
            for language in ("en", "de", "fr", "es", "ja")
        }
        for language in ("en", "de", "es", "ja"):
            self.assertNotEqual(
                catalog[language]["色调"],
                catalog[language]["色相"],
                f"{language}: tint {catalog[language]['色调']!r} matches hue {catalog[language]['色相']!r}",
            )
        for key, value in catalog["de"].items():
            if key.startswith("正在"):
                lowered = value.lower()
                self.assertTrue(" wird " in f" {lowered} " or "werden" in lowered, f"de: progress {key} -> {value!r}")
        for language in ("en", "ja"):
            expected = catalog[language]["重置%@"].replace("%@", catalog[language]["降噪"])
            self.assertEqual(catalog[language]["重置降噪"], expected, language)

    def test_force_gpu_unsupported_uses_shared_wording(self):
        key = "当前照片、外观或处理方式不支持强制 GPU，可切换为自动（Auto）回退。"
        common = json.loads((ROOT / "Shared/strings/common/catalog.json").read_text())
        self.assertIn(key, common)
        expected = common[key]
        self.assertEqual(set(expected), set(LANGUAGES))

        macos = {language: apple_catalog(ROOT / f"RawLabMac/Resources/{language}.lproj/Localizable.strings")
                 for language in LANGUAGES}
        ios = {language: apple_catalog(ROOT / f"RawLab/RawLab/Resources/{language}.lproj/Localizable.strings")
               for language in LANGUAGES}
        windows = {language: windows_catalog(language) for language in LANGUAGES}
        android = android_catalogs()

        for language in LANGUAGES:
            self.assertEqual(macos[language][key], expected[language], f"macOS {language}")
            self.assertEqual(ios[language][key], expected[language], f"iOS {language}")
            self.assertEqual(windows[language][key], expected[language], f"Windows {language}")
            self.assertEqual(android[language]["force_gpu_unsupported"].strip('"'), expected[language], f"Android {language}")
            if language != "zh-Hans":
                self.assertNotEqual(expected[language], expected["zh-Hans"], language)

    def test_force_gpu_unsupported_maps_to_shared_wording(self):
        key = "当前照片、外观或处理方式不支持强制 GPU，可切换为自动（Auto）回退。"
        mac_err = (ROOT / "RawLabMac/Sources/Rendering/RenderError.swift").read_text()
        ios_err = (ROOT / "RawLab/RawLab/Core/RawProcessing/Errors/ProcessorError.swift").read_text()
        win_native = (ROOT / "RawLabWindows/Core/Native.cs").read_text()
        android_exc = (ROOT / "RawLabAndroid/app/src/main/java/com/rawlab/android/engine/NativeProcessor.kt").read_text()

        self.assertIn("SONY2FUJI_UNSUPPORTED_FORCE_GPU", mac_err)
        self.assertIn(key, mac_err)
        self.assertIn("SONY2FUJI_UNSUPPORTED_FORCE_GPU", ios_err)
        self.assertIn(key, ios_err)
        self.assertIn("UnsupportedReason.ForceGpu", win_native)
        self.assertIn(key, win_native)
        self.assertIn("R.string.force_gpu_unsupported", android_exc)


if __name__ == "__main__":
    unittest.main()
