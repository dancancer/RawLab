"""Apple 的 Analog 授权码只存钥匙串：桥接层不允许任何 UserDefaults 写入。

钥匙串保存失败时不能降级写明文；早期版本留在 UserDefaults 的明文只允许删除（removeObject）。
"""

from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
BRIDGE = ROOT / "Shared/RawLabNative/AnalogBridge.swift"

# 会把数据写进 UserDefaults 的调用；SwiftUI 的 @AppStorage 背后也是 UserDefaults 写入。
WRITE_CALLS = re.compile(
    r"\.(?:set|setValue|setValuesForKeys|setPersistentDomain|setVolatileDomain|register)\s*\("
    r"|@AppStorage\b"
)
COMMENTS = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)


def bridge_code():
    return COMMENTS.sub("", BRIDGE.read_text(encoding="utf-8"))


class AnalogTokenStorageTests(unittest.TestCase):
    def test_bridge_keeps_the_token_in_the_keychain(self):
        code = bridge_code()
        # 防止文件改名或改写后这条检查空转。
        self.assertIn("SecItemAdd(", code)
        self.assertIn("UserDefaults.standard.removeObject(forKey:", code)

    def test_bridge_never_writes_user_defaults(self):
        code = bridge_code()
        writes = [line.strip() for line in code.splitlines() if WRITE_CALLS.search(line)]
        self.assertEqual(writes, [], "AnalogBridge.swift must not write UserDefaults")

    def test_every_user_defaults_use_only_removes_legacy_plaintext(self):
        # 拿到 UserDefaults 实例再写（别名、suite 实例）同样禁止：每次出现都必须就是删除调用。
        uses = [line.strip() for line in bridge_code().splitlines() if "UserDefaults" in line]
        self.assertTrue(uses)
        others = [line for line in uses if not re.search(r"UserDefaults\.standard\.removeObject\(forKey:", line)]
        self.assertEqual(others, [], "UserDefaults may only be used to remove the legacy plaintext token")


if __name__ == "__main__":
    unittest.main()
