"""Check the port and both launcher copies without building an APK."""

import ast
from collections import Counter
import json
from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[1]
LANGUAGES = {"en", "ru", "de", "fr", "it", "es", "pl", "cs"}
PORT_ORDER = ("en", "ru", "de", "fr", "it", "es", "cs", "pl")
STRING = r'"(?:[^"\\\n]|\\.)*"'
EXPRESSION = rf"{STRING}(?:\s*\+\s*{STRING})*"
ARGUMENTS = rf"{EXPRESSION}(?:\s*,\s*{EXPRESSION})*"
SPECIFIER = re.compile(
    r"%(?:\d+\$)?[-#+0,(<]*\d*(?:\.\d+)?(?:[tT][A-Za-z]|[bBhHsScCdoxXeEfgGaAn%])"
)


def source(path):
    return path.read_text(encoding="utf-8")


def strings(arguments):
    return [
        "".join(json.loads(literal) for literal in re.findall(STRING, expression))
        for expression in re.findall(EXPRESSION, arguments)
    ]


def format_signature(text):
    ordered = []
    indexed = Counter()
    for specifier in SPECIFIER.findall(text):
        if "$" in specifier:
            indexed[specifier] += 1
        else:
            ordered.append(specifier)
    return ordered, indexed, text.count("\n"), text.count("%")


class PortTranslationsTest(unittest.TestCase):
    def check_row(self, row, key):
        self.assertEqual(set(row), LANGUAGES, key)
        for code, text in row.items():
            self.assertTrue(isinstance(text, str) and text.strip(), (key, code))
            self.assertEqual(format_signature(text), format_signature(row["en"]), (key, code))

    def check_positional(self, values, order, key):
        self.assertEqual(len(values), len(order), key)
        row = dict(zip(order, values))
        self.check_row(row, key)
        return row

    def check_calls(self, code, call, order, name):
        pattern = rf"{call}\s*({ARGUMENTS})\s*\)"
        matches = list(re.finditer(pattern, code))
        self.assertTrue(matches, name)
        starts = re.findall(rf"{call}\s*(?={STRING})", code)
        self.assertEqual(len(matches), len(starts), f"{name}: unparsed literal call")
        rows = {}
        for match in matches:
            values = strings(match[1])
            key = f"{name}:{code.count(chr(10), 0, match.start()) + 1} {values[0]}"
            row = self.check_positional(values, order, key)
            self.assertEqual(rows.setdefault(values[0], row), row, key)
        return rows

    def test_lua(self):
        path = ROOT / "android/port/Port.lua"
        code = source(path)
        rows = self.check_calls(code, r"\bL\(", PORT_ORDER, path.name)
        encodings = {
            "en": "ascii", "ru": "cp1251", "de": "iso-8859-1", "fr": "iso-8859-1",
            "it": "iso-8859-1", "es": "iso-8859-1", "cs": "cp1250", "pl": "cp1250",
        }
        for key, row in rows.items():
            for language, text in row.items():
                with self.subTest(key=key, language=language):
                    text.replace("’", "'").encode(encodings[language])

    def test_game_java(self):
        java = ROOT / "android/app/src/org/painkiller/port"
        activity = source(java / "GameActivity.java")
        order = ("en", *strings(re.search(r"UI_LANGUAGES = \{([^}]+)\}", activity)[1]))
        self.assertEqual(order, PORT_ORDER)
        # hintOnce has a preference key before the translation arguments.
        call = rf"(?:\bsay\(|\bhintOnce\(\s*{STRING}\s*,)"
        for name in ("GameActivity.java", "GameControls.java", "TouchLayoutEditor.java"):
            self.check_calls(source(java / name), call, order, name)

    def launcher_rows(self, path):
        code = source(path / "Texts.java")
        order = strings(re.search(r"LANGUAGES = \{([^}]+)\}", code)[1])
        self.assertEqual(set(order), LANGUAGES)
        self.assertEqual(order[0], "en")
        table = code.split("String[][] TEXTS = {", 1)[1].split("    };", 1)[0]
        declarations = code.split("static final int PLAY", 1)[1].split("static final int LAST", 1)[0]
        keys = {int(index): name for name, index in re.findall(r"(\w+)\s*=\s*(\d+)", "PLAY" + declarations)}
        rows = re.findall(rf"\{{\s*({ARGUMENTS})\s*\}}", table)
        self.assertEqual(set(keys), set(range(len(rows))), path)
        self.assertEqual(len(rows), len(re.findall(r'(?m)^\s*\{"', table)), path)
        return {
            keys[index]: self.check_positional(strings(row), order, f"{path}: {keys[index]}")
            for index, row in enumerate(rows)
        }, order

    def launcher_other_rows(self, path, order):
        hud = source(path / "HudField.java")
        titles = self.check_calls(hud, r"(?m)^\s*[A-Z_]+\(", order, "HudField")
        advice = self.check_calls(source(path / "HyperOs.java"), r"\bpick\(column,", order, "HyperOs")

        progress = source(path / "WorkProgress.java")
        choices = re.findall(
            rf'((?:"[a-z]{{2}}"\.equals\(code\)(?:\s*\|\|\s*)?)+)\s*'
            rf'\?\s*new String\[\]\s*\{{\s*({ARGUMENTS})\s*\}}',
            progress,
        )
        words = {
            code: strings(args)
            for labels, args in choices
            for code in re.findall(r'"([a-z]{2})"', labels)
            if code in LANGUAGES
        }
        words["en"] = strings(re.search(
            rf':\s*new String\[\]\s*\{{\s*({ARGUMENTS})\s*\}};', progress
        )[1])
        self.assertEqual(set(words), LANGUAGES, "WorkProgress languages")
        for code, values in words.items():
            self.assertEqual(len(values), len(words["en"]), (path, code))
        for index, key in enumerate(words["en"]):
            self.check_row({code: values[index] for code, values in words.items()}, key)
        return titles, advice, words

    def test_launchers(self):
        package = "android/src/port/launcher"
        vendored = ROOT / "android/launcher" / package
        shared = ROOT.parent / "launcher" / package
        vendored_rows, vendored_order = self.launcher_rows(vendored)
        shared_rows, shared_order = self.launcher_rows(shared)
        for key, row in vendored_rows.items():
            self.assertEqual(shared_rows.get(key), row, key)
        self.assertEqual(self.launcher_other_rows(vendored, vendored_order),
                         self.launcher_other_rows(shared, shared_order))
        for launcher, order in ((vendored, vendored_order), (shared, shared_order)):
            tool = launcher.parents[3] / "tools/launcher.py"
            tree = ast.parse(source(tool))
            settings = {
                statement.targets[0].id: ast.literal_eval(statement.value)
                for statement in tree.body
                if isinstance(statement, ast.Assign)
                and isinstance(statement.targets[0], ast.Name)
                and statement.targets[0].id in {"LANGUAGES", "FPS_COUNTER"}
            }
            self.assertEqual(tuple(order), settings["LANGUAGES"], tool)
            self.check_row(settings["FPS_COUNTER"]["title"], f"{tool}: FPS_COUNTER.title")

    def test_launcher_port_json(self):
        config = json.loads(source(ROOT / "android/port.json"))
        self.assertEqual(set(config["app"]["languages"]), LANGUAGES)
        game_language, = (option for option in config["options"] if option["key"] == "game_language")
        self.assertEqual(game_language["type"], "choice")
        self.assertEqual(game_language["default"], "system")
        self.assertEqual(
            [choice["value"] for choice in game_language["choices"]],
            ["system", "en", "ru", "de", "fr", "it", "es", "pl", "cs"],
        )
        for key in ("title", "hint"):
            self.check_row(game_language[key], f"game_language.{key}")
        for choice in game_language["choices"]:
            self.check_row(choice["title"], choice["value"])

        def visit(value, key):
            if isinstance(value, list):
                return sum(visit(item, f"{key}/{i}") for i, item in enumerate(value))
            if isinstance(value, dict):
                if value.keys() & LANGUAGES:
                    self.check_row(value, key)
                    return 1
                return sum(visit(item, f"{key}/{name}") for name, item in value.items())
            return 0

        self.assertGreater(visit(config, ""), 0)


if __name__ == "__main__":
    unittest.main()
