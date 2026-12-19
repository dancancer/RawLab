"""Cross-language contract guards for rawlab_mcp protocol parity, thin-adapter layering, and store lock filenames."""

from __future__ import annotations

import ast
import json
from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[2]
C_HEADER = ROOT / "lutools/include/sony2fuji/ffi/sony2fuji_c.h"
CLI_AGENT_CPP = ROOT / "lutools/src/cli/agent_commands.cpp"
MCP_PKG_DIR = ROOT / "tools/mcp/src/rawlab_mcp"
MCP_ADAPTER = MCP_PKG_DIR / "adapter.py"
MCP_SERVER = MCP_PKG_DIR / "server.py"
ADJUSTMENT_SPEC = ROOT / "Shared/specs/adjustment-fields-v1.json"
SCHEMA_DIR = ROOT / "lutools/docs"

FORBIDDEN_MCP_IMPORTS = frozenset({
    "PIL",
    "Pillow",
    "PyOpenColorIO",
    "colour",
    "cv2",
    "imageio",
    "numpy",
    "rawpy",
    "scipy",
    "skimage",
})
EXTRA_PROTOCOL_ERROR_CODES = frozenset({"invalid_recipe"})
STORE_FILENAMES = ("edits.json", "presets.json")
WRITE_MODES = frozenset({"w", "a", "x", "r+", "w+", "a+", "x+", "wb", "ab", "xb", "r+b", "w+b", "a+b", "x+b"})


def parse_c_status_enum(header_text: str) -> dict[str, int]:
    """Extract `{ENUM_NAME: int_value}` from `typedef enum sony2fuji_status`."""
    match = re.search(
        r"typedef\s+enum\s+sony2fuji_status\s*\{([^}]*)\}\s*sony2fuji_status\s*;",
        header_text,
        re.S,
    )
    if not match:
        raise ValueError("Could not locate `typedef enum sony2fuji_status` in header")
    entries: dict[str, int] = {}
    next_value = 0
    for raw_line in match.group(1).splitlines():
        line = re.sub(r"//.*", "", raw_line).strip().rstrip(",")
        if not line:
            continue
        item = re.match(r"^(SONY2FUJI_STATUS_[A-Z0-9_]+)(?:\s*=\s*(-?\d+))?$", line)
        if not item:
            raise ValueError(f"Unexpected enumerator syntax: {line!r}")
        name = item.group(1)
        val = int(item.group(2)) if item.group(2) is not None else next_value
        entries[name] = val
        next_value = val + 1
    return entries


def status_enum_to_code(enum_name: str) -> str:
    prefix = "SONY2FUJI_STATUS_"
    if not enum_name.startswith(prefix):
        raise ValueError(f"Invalid status enumerator name: {enum_name!r}")
    return enum_name[len(prefix):].lower()


def parse_cli_status_code_map(cpp_text: str) -> dict[str, str]:
    """Extract `case SONY2FUJI_STATUS_*: return "...";` pairs from `statusCode(...)`."""
    match = re.search(r"statusCode\s*\(\s*sony2fuji_status\s+\w+\s*\)\s*\{([\s\S]*?)^\}", cpp_text, re.M)
    if not match:
        raise ValueError("Could not locate `statusCode(sony2fuji_status ...)` in agent_commands.cpp")
    return dict(
        re.findall(r'case\s+(SONY2FUJI_STATUS_[A-Z0-9_]+)\s*:\s*return\s+"([^"]+)"\s*;', match.group(1))
    )


def parse_adapter_constants(py_text: str) -> dict[str, object]:
    """Extract top-level protocol constants from `adapter.py` via AST (no runtime imports required)."""
    tree = ast.parse(py_text)
    found: dict[str, object] = {}
    for node in tree.body:
        if isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name):
            name = node.targets[0].id
            if name in {"RECIPE_VERSIONS", "MIN_NATIVE_STATUS", "MAX_NATIVE_STATUS"}:
                found[name] = ast.literal_eval(node.value)
            elif name == "VALID_ERROR_CODES":
                if (
                    isinstance(node.value, ast.Call)
                    and isinstance(node.value.func, ast.Name)
                    and node.value.func.id == "frozenset"
                    and len(node.value.args) == 1
                ):
                    found[name] = frozenset(ast.literal_eval(node.value.args[0]))
                else:
                    found[name] = frozenset(ast.literal_eval(node.value))
    return found


def find_forbidden_mcp_imports(rel_path: str, py_text: str) -> list[str]:
    """Reject image-decoding or color/curve math libraries inside the thin MCP adapter."""
    tree = ast.parse(py_text, filename=rel_path)
    violations: list[str] = []
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                root_pkg = alias.name.split(".", 1)[0]
                if root_pkg in FORBIDDEN_MCP_IMPORTS:
                    violations.append(f"{rel_path}:{node.lineno}: forbidden import `{alias.name}`")
        elif isinstance(node, ast.ImportFrom) and node.level == 0 and node.module:
            root_pkg = node.module.split(".", 1)[0]
            if root_pkg in FORBIDDEN_MCP_IMPORTS:
                violations.append(f"{rel_path}:{node.lineno}: forbidden import from `{node.module}`")
    return violations


_SCOPE_NODES = (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)


def _iter_direct_scope_nodes(scope: ast.AST) -> list[ast.AST]:
    """Return AST nodes inside `scope` without descending into nested function/class bodies."""
    nodes: list[ast.AST] = []
    stack = list(ast.iter_child_nodes(scope))
    while stack:
        node = stack.pop()
        if isinstance(node, _SCOPE_NODES):
            # Visit decorators/defaults in the enclosing scope, but keep the nested body isolated.
            stack.extend(getattr(node, "decorator_list", ()))
            if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)):
                stack.extend(node.args.defaults)
                stack.extend(d for d in node.args.kw_defaults if d is not None)
            elif isinstance(node, ast.ClassDef):
                stack.extend(node.bases)
                stack.extend(kw.value for kw in node.keywords)
            continue
        nodes.append(node)
        stack.extend(ast.iter_child_nodes(node))
    return nodes


def _scope_bound_names(scope: ast.AST, direct_nodes: list[ast.AST]) -> set[str]:
    """Return parameter and target names locally bound in `scope`."""
    bound: set[str] = set()
    if isinstance(scope, (ast.FunctionDef, ast.AsyncFunctionDef)):
        args = scope.args
        for arg in (*args.posonlyargs, *args.args, *args.kwonlyargs):
            bound.add(arg.arg)
        if args.vararg:
            bound.add(args.vararg.arg)
        if args.kwarg:
            bound.add(args.kwarg.arg)
    for node in direct_nodes:
        if isinstance(node, ast.Assign):
            for tgt in node.targets:
                if isinstance(tgt, ast.Name):
                    bound.add(tgt.id)
        elif isinstance(node, ast.AnnAssign) and node.value is not None and isinstance(node.target, ast.Name):
            bound.add(node.target.id)
    return bound


def _collect_store_path_vars(
    scope: ast.AST,
    inherited: frozenset[str] = frozenset(),
    direct_nodes: list[ast.AST] | None = None,
) -> set[str]:
    """Track variables bound to expressions mentioning `edits.json`/`presets.json` within `scope`."""
    nodes = _iter_direct_scope_nodes(scope) if direct_nodes is None else direct_nodes
    # Drop inherited names shadowed by a local parameter or local assignment in this scope.
    tainted: set[str] = set(inherited) - _scope_bound_names(scope, nodes)
    changed = True
    while changed:
        changed = False
        for node in nodes:
            targets: list[ast.expr] = []
            value: ast.expr | None = None
            if isinstance(node, ast.Assign):
                targets = node.targets
                value = node.value
            elif isinstance(node, ast.AnnAssign) and node.value is not None:
                targets = [node.target]
                value = node.value
            if value is None:
                continue
            val_src = ast.unparse(value)
            val_names = {n.id for n in ast.walk(value) if isinstance(n, ast.Name)}
            if any(name in val_src for name in STORE_FILENAMES) or (val_names & tainted):
                for tgt in targets:
                    if isinstance(tgt, ast.Name) and tgt.id not in tainted:
                        tainted.add(tgt.id)
                        changed = True
    return tainted


def _check_scope_store_writes(
    rel_path: str,
    scope: ast.AST,
    inherited: frozenset[str],
    violations: list[str],
) -> None:
    direct_nodes = _iter_direct_scope_nodes(scope)
    tainted_vars = _collect_store_path_vars(scope, inherited=inherited, direct_nodes=direct_nodes)
    for node in direct_nodes:
        if not isinstance(node, ast.Call):
            continue
        src = ast.unparse(node)
        call_names = {n.id for n in ast.walk(node) if isinstance(n, ast.Name)}
        references_store = any(name in src for name in STORE_FILENAMES) or bool(call_names & tainted_vars)
        if not references_store:
            continue
        func = node.func
        if isinstance(func, ast.Name) and func.id == "open":
            mode = "r"
            if len(node.args) >= 2 and isinstance(node.args[1], ast.Constant) and isinstance(node.args[1].value, str):
                mode = node.args[1].value
            for kw in node.keywords:
                if kw.arg == "mode" and isinstance(kw.value, ast.Constant) and isinstance(kw.value.value, str):
                    mode = kw.value.value
            if any(ch in mode for ch in ("w", "a", "x", "+")) or mode in WRITE_MODES:
                violations.append(f"{rel_path}:{node.lineno}: direct open() write to desktop store")
        elif isinstance(func, ast.Attribute) and func.attr in {"write_text", "write_bytes", "replace", "rename", "unlink"}:
            violations.append(f"{rel_path}:{node.lineno}: direct .{func.attr}() mutation of desktop store")
        elif isinstance(func, ast.Attribute) and func.attr == "open":
            mode = "r"
            if node.args and isinstance(node.args[0], ast.Constant) and isinstance(node.args[0].value, str):
                mode = node.args[0].value
            for kw in node.keywords:
                if kw.arg == "mode" and isinstance(kw.value, ast.Constant) and isinstance(kw.value.value, str):
                    mode = kw.value.value
            if any(ch in mode for ch in ("w", "a", "x", "+")):
                violations.append(f"{rel_path}:{node.lineno}: direct Path.open() write to desktop store")
    # Recurse into child function/class scopes (class scopes do not lexically expose class attributes to methods).
    child_inherited = inherited if isinstance(scope, ast.ClassDef) else frozenset(tainted_vars)
    stack = list(ast.iter_child_nodes(scope))
    while stack:
        child = stack.pop()
        if isinstance(child, _SCOPE_NODES):
            _check_scope_store_writes(rel_path, child, child_inherited, violations)
        else:
            stack.extend(ast.iter_child_nodes(child))


def find_direct_store_writes(rel_path: str, py_text: str) -> list[str]:
    """Reject direct Python writes to `edits.json` or `presets.json` (must delegate to sony2fuji CLI)."""
    tree = ast.parse(py_text, filename=rel_path)
    violations: list[str] = []
    _check_scope_store_writes(rel_path, tree, frozenset(), violations)
    # Also forbid fcntl/msvcrt locking in rawlab_mcp since locking lives in lutools/src/core/edit_store_sqlite.cpp.
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                if alias.name in {"fcntl", "msvcrt"}:
                    violations.append(
                        f"{rel_path}:{node.lineno}: OS file lock `{alias.name}` belongs in lutools edit_store_sqlite.cpp"
                    )
        elif isinstance(node, ast.ImportFrom) and node.level == 0 and node.module in {"fcntl", "msvcrt"}:
            violations.append(
                f"{rel_path}:{node.lineno}: OS file lock `{node.module}` belongs in lutools edit_store_sqlite.cpp"
            )
    return violations


def discover_schema_versions(schema_dir: Path) -> set[int]:
    versions: set[int] = set()
    for path in schema_dir.glob("edit-json-v*.schema.json"):
        match = re.match(r"^edit-json-v(\d+)\.schema\.json$", path.name)
        if match:
            versions.add(int(match.group(1)))
    return versions


def find_store_lock_parity_violations(root: Path) -> list[str]:
    """Verify POSIX and Windows lock filenames (and Android native store delegation) stay aligned."""
    checks = (
        ("lutools/src/domain/store/edit_store_sqlite.cpp", ('".edits.lock"', '".presets.lock"', '"edits.json.lock"', '"presets.json.lock"')),
        ("tools/mcp/src/rawlab_mcp/gui_sync.py", ('".edits.lock"', '".presets.lock"', '"edits.json.lock"', '"presets.json.lock"')),
        ("Shared/RawLabKit/EditPersistenceCodec.swift", ('".edits.lock"',)),
        ("Shared/RawLabKit/AdjustmentPresetStore.swift", ('".presets.lock"',)),
        ("RawLabAndroid/app/src/main/java/com/rawlab/android/settings/EditPersistence.kt", ("runNativeStore(",)),
        ("RawLabAndroid/app/src/main/java/com/rawlab/android/presets/AdjustmentPresetStore.kt", ("StoreNativeLayout.withStore(",)),
        ("RawLabWindows/Core/EditPersistence.cs", (re.compile(r'path\s*\+\s*"\.lock"'),)),
        ("RawLabWindows/Core/AdjustmentPresetStore.cs", (re.compile(r'path\s*\+\s*"\.lock"'),)),
    )
    violations: list[str] = []
    for rel, required_tokens in checks:
        path = root / rel
        if not path.is_file():
            violations.append(f"{rel}: missing store lock source file")
            continue
        text = path.read_text(encoding="utf-8")
        for token in required_tokens:
            if isinstance(token, re.Pattern):
                if not token.search(text):
                    violations.append(f"{rel}: missing canonical lock pattern /{token.pattern}/")
            elif token not in text:
                violations.append(f"{rel}: missing canonical lock filename token {token}")
    return violations


class McpProtocolContractTests(unittest.TestCase):
    def test_status_enum_matches_cli_and_mcp_adapter(self) -> None:
        enum_map = parse_c_status_enum(C_HEADER.read_text(encoding="utf-8"))
        self.assertEqual(enum_map["SONY2FUJI_STATUS_OK"], 0)
        self.assertGreaterEqual(max(enum_map.values()), 8)

        cli_map = parse_cli_status_code_map(CLI_AGENT_CPP.read_text(encoding="utf-8"))
        expected_cli_map = {name: status_enum_to_code(name) for name in enum_map}
        self.assertEqual(cli_map, expected_cli_map, "CLI statusCode() drifted from sony2fuji_status enum")

        constants = parse_adapter_constants(MCP_ADAPTER.read_text(encoding="utf-8"))
        expected_error_codes = {
            status_enum_to_code(name) for name, value in enum_map.items() if value != 0
        } | EXTRA_PROTOCOL_ERROR_CODES
        self.assertEqual(constants.get("VALID_ERROR_CODES"), expected_error_codes)
        self.assertEqual(constants.get("MIN_NATIVE_STATUS"), 1)
        self.assertEqual(constants.get("MAX_NATIVE_STATUS"), max(enum_map.values()))

    def test_adapter_recipe_versions_match_json_schemas(self) -> None:
        schema_versions = discover_schema_versions(SCHEMA_DIR)
        self.assertGreaterEqual(len(schema_versions), 20)
        constants = parse_adapter_constants(MCP_ADAPTER.read_text(encoding="utf-8"))
        self.assertEqual(constants.get("RECIPE_VERSIONS"), schema_versions)

    def test_mcp_package_stays_thin_cli_adapter(self) -> None:
        py_files = sorted(MCP_PKG_DIR.rglob("*.py"))
        self.assertGreaterEqual(len(py_files), 6)
        violations: list[str] = []
        for path in py_files:
            rel = path.relative_to(ROOT).as_posix()
            text = path.read_text(encoding="utf-8")
            violations.extend(find_forbidden_mcp_imports(rel, text))
            violations.extend(find_direct_store_writes(rel, text))
        self.assertEqual(violations, [], "\n".join(violations))

    def test_server_v014_transfer_fields_exist_in_spec(self) -> None:
        tree = ast.parse(MCP_SERVER.read_text(encoding="utf-8"))
        declared = None
        for node in tree.body:
            if (
                isinstance(node, ast.Assign)
                and len(node.targets) == 1
                and isinstance(node.targets[0], ast.Name)
                and node.targets[0].id == "_V014_TRANSFER_FIELDS"
            ):
                declared = ast.literal_eval(node.value)
                break
        self.assertIsNotNone(declared, "_V014_TRANSFER_FIELDS missing from server.py")
        self.assertEqual(len(declared), len(set(declared)), "Duplicate entry in _V014_TRANSFER_FIELDS")
        spec = json.loads(ADJUSTMENT_SPEC.read_text(encoding="utf-8"))
        transferable = {
            entry["field_id"]
            for entry in spec["fields"]
            if entry.get("protocol", {}).get("transferable")
        }
        missing = sorted(set(declared) - transferable)
        self.assertEqual(missing, [], f"_V014_TRANSFER_FIELDS missing from adjustment-fields-v1.json: {missing}")

    def test_request_serialization_json_dumps_forbids_nan(self) -> None:
        """Every request/response `json.dumps` call in `gui_sync.py`, `adapter.py`, and `server.py` must pass `allow_nan=False`."""
        checked = 0
        for rel_name in ("gui_sync.py", "adapter.py", "server.py"):
            path = MCP_PKG_DIR / rel_name
            tree = ast.parse(path.read_text(encoding="utf-8"), filename=rel_name)
            for node in ast.walk(tree):
                if (
                    isinstance(node, ast.Call)
                    and isinstance(node.func, ast.Attribute)
                    and node.func.attr == "dumps"
                ):
                    checked += 1
                    allow_nan = [kw for kw in node.keywords if kw.arg == "allow_nan"]
                    self.assertTrue(
                        allow_nan and isinstance(allow_nan[0].value, ast.Constant) and allow_nan[0].value.value is False,
                        f"{rel_name}:{node.lineno}: json.dumps must specify allow_nan=False",
                    )
        self.assertGreaterEqual(checked, 5, "Expected json.dumps calls in gui_sync.py, adapter.py, and server.py")

    def test_cross_platform_store_lock_filenames_match(self) -> None:
        violations = find_store_lock_parity_violations(ROOT)
        self.assertEqual(violations, [], "\n".join(violations))

    def test_negative_detectors_fail_on_injected_drift(self) -> None:
        self.assertTrue(find_forbidden_mcp_imports("bad.py", "import numpy as np\n"))
        self.assertTrue(find_forbidden_mcp_imports("bad.py", "from PIL import Image\n"))
        self.assertTrue(find_direct_store_writes("bad.py", 'open("Edits/edits.json", "w").write("{}")\n'))
        self.assertTrue(find_direct_store_writes("bad.py", '(d / "presets.json").write_text("{}")\n'))
        self.assertTrue(find_direct_store_writes("bad.py", 'target = d / "edits.json"\ntarget.write_text("{}")\n'))
        self.assertTrue(find_direct_store_writes("bad.py", 'p = d / "presets.json"\nalias = p\nopen(alias, "w")\n'))
        self.assertTrue(find_direct_store_writes("bad.py", 'STORE = d / "edits.json"\ndef f():\n    STORE.write_text("{}")\n'))
        self.assertTrue(
            find_direct_store_writes(
                "bad.py",
                'def outer(d):\n    p = d / "edits.json"\n    def inner():\n        p.write_text("{}")\n',
            )
        )
        # Same bare variable name in a sibling function or shadowed parameter must not trigger false positives.
        self.assertEqual(
            find_direct_store_writes(
                "ok.py",
                'def f(d):\n    path = d / "edits.json"\n    return path\ndef g(path):\n    path.write_text("{}")\n',
            ),
            [],
        )
        self.assertEqual(
            find_direct_store_writes(
                "ok.py",
                'path = d / "edits.json"\ndef g(d):\n    path = d / "other.json"\n    path.write_text("{}")\n',
            ),
            [],
        )
        self.assertTrue(find_direct_store_writes("bad.py", "import fcntl\n"))

        adapter_max = parse_adapter_constants(MCP_ADAPTER.read_text(encoding="utf-8"))["MAX_NATIVE_STATUS"]
        drifted_status = adapter_max + 1
        drifted_header = f"""
        typedef enum sony2fuji_status {{
            SONY2FUJI_STATUS_OK = 0,
            SONY2FUJI_STATUS_LICENSE_REQUIRED = {adapter_max},
            SONY2FUJI_STATUS_NEW_ERROR = {drifted_status}
        }} sony2fuji_status;
        """
        parsed = parse_c_status_enum(drifted_header)
        self.assertEqual(max(parsed.values()), drifted_status)
        self.assertNotEqual(max(parsed.values()), adapter_max)


if __name__ == "__main__":
    unittest.main()
