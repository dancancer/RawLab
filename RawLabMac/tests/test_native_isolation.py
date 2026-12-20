import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]
DIRECTORIES = ("lookDirectory:", "editDirectory:", "batchDirectory:")


def calls(source, name):
    start = source.find(name + "(")
    while start >= 0:
        depth, index = 0, start + len(name)
        while True:
            depth += {"(": 1, ")": -1}.get(source[index], 0)
            index += 1
            if depth == 0:
                break
        yield source.count("\n", 0, start) + 1, source[start:index]
        start = source.find(name + "(", index)


class NativeIsolation(unittest.TestCase):
    def test_editor_models_use_private_directories(self):
        sources = [path for path in sorted((ROOT / "tests").rglob("*.swift")) if "class EditorModel" not in path.read_text()]
        leaks = [f"{path.name}:{line}"
                 for path in sources
                 for line, call in calls(path.read_text(), "EditorModel")
                 if not all(argument in call for argument in DIRECTORIES)]
        self.assertEqual(leaks, [])


if __name__ == "__main__":
    unittest.main()
