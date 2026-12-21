"""The C++ engine runs a model file only as the tier it records (cpp/engine/lm.cpp LanguageModel::get; findings #491,
2026-12-04): through sz_trace --batch's manifest (the tier asked, the tier of the model really read) - the shipped data
gives plus and max their own; plus's file as lm_max.bin, and a version 2 lm_plus.bin, give light's model instead.
Needs the C++ build (make trace); skipped without it."""
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(ROOT, "macos", "build", "sz_trace")
sys.path.insert(0, ROOT)
from engine import lm_next  # noqa: E402


@unittest.skipUnless(os.path.isfile(EXE), "no C++ build (make trace)")
class CppModelTierTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def manifest(self, data_dir, tier):
        cfg = os.path.join(self.tmp.name, "config.json")
        with open(cfg, "w", encoding="utf-8") as f:
            json.dump({"lm_model": tier, "long_sentence": True}, f)
        r = subprocess.run([EXE, "--batch", data_dir, cfg], input="", capture_output=True, text=True, encoding="utf-8",
                           timeout=120)
        return json.loads(r.stdout.splitlines()[0])["manifest"]

    def data_copy(self, name):
        d = os.path.join(self.tmp.name, name)
        shutil.copytree(os.path.join(ROOT, "data"), d)
        return d

    def test_the_shipped_files_run_as_their_own_tiers(self):
        for tier in ("plus", "max"):
            self.assertEqual(self.manifest(os.path.join(ROOT, "data"), tier)["model_tier"], tier)

    def test_another_tiers_file_gives_lights_model(self):
        d = self.data_copy("swapped")
        shutil.copyfile(os.path.join(ROOT, "data", "lm_plus.bin"), os.path.join(d, "lm_max.bin"))
        self.assertEqual(self.manifest(d, "max")["model_tier"], "light")

    def test_a_version_2_file_gives_lights_model(self):
        d = self.data_copy("old")
        with open(os.path.join(ROOT, "data", "lm_plus.bin"), "rb") as f:
            v3 = f.read()
        head = 4 + 4 * len(lm_next.HEADER)
        fields = list(struct.unpack_from("<%dI" % len(lm_next.HEADER), v3, 4))
        fields[0] = 2
        with open(os.path.join(d, "lm_plus.bin"), "wb") as f:
            f.write(lm_next.MAGIC + struct.pack("<%dI" % len(fields), *fields) + v3[head + 4:])
        self.assertEqual(self.manifest(d, "plus")["model_tier"], "light")


if __name__ == "__main__":
    unittest.main()
