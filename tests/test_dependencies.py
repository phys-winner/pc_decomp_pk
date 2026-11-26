"""Integration checks; initialize the submodules before running this file."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import dependencies


class DependencyChecks(unittest.TestCase):
    def test_pins_match_gitlinks(self):
        specs = json.loads(dependencies.MANIFEST.read_text(encoding="utf-8"))
        for name, spec in specs.items():
            with self.subTest(dependency=name):
                entry = subprocess.check_output(
                    ["git", "ls-files", "--stage", "--", "reference/" + name],
                    cwd=dependencies.ROOT, text=True).split()
                self.assertEqual(entry[:2], ["160000", spec["revision"]])
                self.assertTrue(dependencies.prepare(name).is_dir())

    def test_corrupt_cache_is_repaired(self):
        target = dependencies.prepare("mojoshader") / "mojoshader.h"
        expected = target.read_bytes()
        try:
            target.write_bytes(b"damaged cache")
            dependencies.prepare("mojoshader")
            self.assertEqual(target.read_bytes(), expected)
        finally:
            target.write_bytes(expected)

    def test_incorrect_revision_is_rejected(self):
        original = dependencies.MANIFEST
        specs = json.loads(original.read_text(encoding="utf-8"))
        specs["pcrecomp"]["revision"] = "0" * 40
        with tempfile.TemporaryDirectory() as folder:
            manifest = Path(folder) / "dependencies.json"
            manifest.write_text(json.dumps(specs), encoding="utf-8")
            dependencies.MANIFEST = manifest
            try:
                with self.assertRaisesRegex(SystemExit, "checkout differs"):
                    dependencies.prepare("pcrecomp")
            finally:
                dependencies.MANIFEST = original


if __name__ == "__main__":
    unittest.main()
