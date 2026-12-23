"""Synthetic fixtures for the offline material and shader cache join."""
from pathlib import Path
import runpy
import tempfile
import unittest

join = runpy.run_path(str(Path(__file__).resolve().parents[1] /
                          "tools/sm2_cache/match_materials.py"))["join"]


class Match(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.cache = Path(tmp.name)
        for key, kind in (("a", "vs"), ("b", "ps"), ("c", "ps")):
            root = self.cache / (key * 64)
            root.with_suffix(".meta").write_text(f"target={kind}_6_0\n", "utf-8")
            root.with_suffix(".dxil").write_bytes(
                b"DXBC" + bytes([1]) * 16 + bytes(4) +
                (32).to_bytes(4, "little") + bytes(4))
        self.base = dict(mat="41" * 8, par_family="56" * 8, first_texture=None,
                         layers=1, state_20="00" * 12)
        self.obs = dict(self.base, vs="a" * 64, ps="b" * 64)

    def match(self, *rows):
        return join({"materials": {"vehicles": [self.base]}}, rows, self.cache)[0]

    def test_exact(self):
        self.assertEqual(self.match(self.obs, self.obs)["observed"],
                         ("a" * 64, "b" * 64))

    def test_missing_and_ambiguous(self):
        self.assertIsNone(self.match()["observed"])
        for change in (dict(mat="41" * 7 + "00"), dict(layers=2),
                       dict(par_family=None), dict(first_texture="22" * 8),
                       dict(state_20="01" * 12)):
            self.assertIsNone(self.match(dict(self.obs, **change))["observed"])
        self.assertIsNone(self.match(self.obs, dict(self.obs, ps="c" * 64))["observed"])

    def test_invalid(self):
        for change in (dict(vs="b" * 64), dict(ps="../foo"), dict(mat="41")):
            with self.assertRaises(ValueError):
                self.match(dict(self.obs, **change))
        (self.cache / ("b" * 64 + ".dxil")).write_bytes(b"DXBC")
        with self.assertRaises(ValueError):
            self.match(self.obs)


if __name__ == "__main__":
    unittest.main()
