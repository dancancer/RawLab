"""从共享来源稳定生成四端六语资源；--check 只读检查。"""

import argparse
import json
from pathlib import Path
import sys
import xml.etree.ElementTree as ET

from catalogs import CLIENTS, LANGUAGES, load, output_path, translated
from formats import android_quote, apple_quote

NOTICE = "由 scripts/localization/generate.py 生成，勿手改"
LINUX_CPP_REL = "RawLabLinux/Generated/Strings.g.h"


def _cpp_quote(value):
    out = ['"']
    for ch in value:
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\r":
            out.append("\\r")
        elif ch == "\t":
            out.append("\\t")
        elif ord(ch) < 0x20:
            out.append(f"\\x{ord(ch):02x}")
        else:
            out.append(ch)
    out.append('"')
    return "".join(out)


def linux_cpp_text(shared, macos_platform):
    overrides = macos_platform.get("overrides", {})
    merged = {}
    for key, values in shared.items():
        merged[key] = overrides[key]["values"] if key in overrides else values
    for key, values in macos_platform["unique"].items():
        merged[key] = values
    sorted_items = sorted(merged.items(), key=lambda item: item[0].encode("utf-8"))
    entries = [
        "{" + _cpp_quote(key) + ", {" + ", ".join(_cpp_quote(values[lang]) for lang in LANGUAGES) + "}}"
        for key, values in sorted_items
    ]
    rows = [
        "    " + ", ".join(entries[i : i + 5]) + ","
        for i in range(0, len(entries), 5)
    ]
    lines = [
        f"// {NOTICE}",
        "#pragma once",
        "",
        "#include <array>",
        "#include <cstddef>",
        "#include <string_view>",
        "",
        "namespace rawlab::generated {",
        "",
        "enum class Locale : std::size_t { ZhHans = 0, En = 1, De = 2, Fr = 3, Ja = 4, Es = 5 };",
        "inline constexpr std::size_t kLocaleCount = 6;",
        "",
        "struct StringEntry {",
        "    std::string_view key;",
        "    std::array<std::string_view, kLocaleCount> values;",
        "};",
        "",
        "inline constexpr Locale localeFromCode(std::string_view code) noexcept {",
        '    if (code == "zh-Hans" || code == "zh_Hans" || code == "zh-CN" || code == "zh_CN" || code == "zh") {',
        "        return Locale::ZhHans;",
        "    }",
        '    if (code == "de" || (code.size() >= 3 && code[0] == \'d\' && code[1] == \'e\' && (code[2] == \'-\' || code[2] == \'_\'))) {',
        "        return Locale::De;",
        "    }",
        '    if (code == "fr" || (code.size() >= 3 && code[0] == \'f\' && code[1] == \'r\' && (code[2] == \'-\' || code[2] == \'_\'))) {',
        "        return Locale::Fr;",
        "    }",
        '    if (code == "ja" || (code.size() >= 3 && code[0] == \'j\' && code[1] == \'a\' && (code[2] == \'-\' || code[2] == \'_\'))) {',
        "        return Locale::Ja;",
        "    }",
        '    if (code == "es" || (code.size() >= 3 && code[0] == \'e\' && code[1] == \'s\' && (code[2] == \'-\' || code[2] == \'_\'))) {',
        "        return Locale::Es;",
        "    }",
        "    return Locale::En;",
        "}",
        "",
        f"inline constexpr std::array<StringEntry, {len(sorted_items)}> kStrings = {{{{",
        *rows,
        "}};",
        "",
        "inline constexpr std::string_view translate(std::string_view key, Locale locale = Locale::En) noexcept {",
        "    std::size_t lo = 0;",
        "    std::size_t hi = kStrings.size();",
        "    while (lo < hi) {",
        "        const std::size_t mid = lo + (hi - lo) / 2;",
        "        if (kStrings[mid].key < key) {",
        "            lo = mid + 1;",
        "        } else {",
        "            hi = mid;",
        "        }",
        "    }",
        "    if (lo < kStrings.size() && kStrings[lo].key == key) {",
        "        return kStrings[lo].values[static_cast<std::size_t>(locale)];",
        "    }",
        "    return key;",
        "}",
        "",
        "} // namespace rawlab::generated",
        "",
    ]
    return "\n".join(lines)



def apple_text(values):
    lines = [f"/* {NOTICE} */"]
    lines.extend(f"{apple_quote(key)} = {apple_quote(value)};" for key, value in sorted(values.items()))
    return "\n".join(lines) + "\n"


def android_text(values, entries):
    lines = ['<?xml version="1.0" encoding="utf-8"?>', f"<!-- {NOTICE} -->", "<resources>"]
    for key, value in sorted(values.items()):
        literal_percent = ' formatted="false"' if "%" in value and not entries[key]["formats"] else ""
        lines.append(f'    <string name="{key}"{literal_percent}>{android_quote(value)}</string>')
    return "\n".join(lines + ["</resources>", ""])


def generated(root):
    shared, platforms = load(root)
    result = {}
    for client in CLIENTS:
        for language in LANGUAGES:
            result.update(generate_language(shared, platforms[client], client, language))
    result[LINUX_CPP_REL] = linux_cpp_text(shared, platforms["macos"])
    return result


def generate_language(shared, platform, client, language):
    values = {key: translated(shared, platform, entry, language, client)
              for key, entry in platform["entries"].items()}
    if client == "android":
        return {output_path(client, language, file): android_text({
            key: value for key, value in values.items() if platform["entries"][key]["file"] == file
        }, platform["entries"]) for file in ("strings.xml", "editor_strings.xml")}
    text = apple_text(values)
    if client == "windows":
        # 严格 JSON 不能写注释，否则现有 System.Text.Json 读取器会拒绝。
        text = json.dumps(values, ensure_ascii=False, indent=4, sort_keys=True) + "\n"
    return {output_path(client, language): text}



def catalog_files(root):
    paths = set()
    for prefix in ("RawLabMac", "RawLab/RawLab"):
        paths.update((root / prefix / "Resources").glob("*.lproj/Localizable.strings"))
    paths.update((root / "RawLabWindows/Resources/Localization").glob("*.json"))
    paths.update((root / "RawLabLinux/Generated").glob("Strings*.h"))
    resource_root = root / "RawLabAndroid/app/src/main/res"
    for path in resource_root.glob("values*/*.xml"):
        if any(node.tag in ("string", "plurals", "string-array") for node in ET.parse(path).getroot()):
            paths.add(path)
    return {path.relative_to(root).as_posix() for path in paths}


def check(root, outputs):
    errors = [f"Unowned catalog: {path}" for path in sorted(catalog_files(root) - outputs.keys())]
    for name, text in outputs.items():
        path = root / name
        if not path.is_file() or path.read_bytes() != text.encode("utf-8"):
            errors.append(f"Generated catalog differs: {name}")
    return errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="Compare bytes without writing files")
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2], help=argparse.SUPPRESS)
    args = parser.parse_args()
    try:
        outputs = generated(args.root)
        errors = check(args.root, outputs)
        if args.check:
            return report(errors, len(outputs))
        unowned = [error for error in errors if error.startswith("Unowned")]
        if unowned:
            return report(unowned, len(outputs))
        for name, text in outputs.items():
            path = args.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(text.encode("utf-8"))
    except (ValueError, KeyError, TypeError, OSError, ET.ParseError) as error:
        print(f"Localization source error: {error}", file=sys.stderr)
        return 1
    print(f"Generated {len(outputs)} catalogs from Shared/strings")
    return 0


def report(errors, count):
    if errors:
        print("\n".join(errors), file=sys.stderr)
        return 1
    print(f"Checked {count} catalogs: byte-identical; no unowned resources")
    return 0


if __name__ == "__main__":
    sys.exit(main())
