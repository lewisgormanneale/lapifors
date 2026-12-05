"""Tests for `lapifors pkg` using fake packages. Usage: test_pkg.py <path to lapifors binary>"""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import fake_package  # noqa: E402

LAPIFORS = sys.argv.pop(1)


def run(*args):
    return subprocess.run([LAPIFORS, "pkg", *map(str, args)], capture_output=True, text=True)


class PkgTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp = Path(self._tmp.name)
        self.pkg = self.tmp / "MyGame.utx"
        self.pkg.write_bytes(fake_package.build_package())

    def tearDown(self):
        self._tmp.cleanup()

    def test_compact_index_roundtrip_sizes(self):
        self.assertEqual(fake_package.compact_index(0), b"\x00")
        self.assertEqual(fake_package.compact_index(-1), b"\x81")
        self.assertEqual(len(fake_package.compact_index(64)), 2)
        self.assertEqual(len(fake_package.compact_index(1 << 20)), 4)

    def test_summary(self):
        r = run(self.pkg)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("version:   129 (licensee 0)", r.stdout)
        self.assertIn("names:     13", r.stdout)
        self.assertIn("imports:   3", r.stdout)
        self.assertIn("exports:   4", r.stdout)
        self.assertRegex(r.stdout, r"2\s+Texture")
        self.assertIn("guid:      000102030405060708090a0b0c0d0e0f", r.stdout)

    def test_tables(self):
        r = run(self.pkg, "--names", "--imports", "--exports")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("Core.Class  Engine.Texture", r.stdout)
        self.assertRegex(r.stdout, r"Texture\s+Floors\.Stone02\s+size 10")
        self.assertRegex(r.stdout, r"Class\s+MyActor")

    def test_scan(self):
        sub = self.tmp / "textures"
        sub.mkdir()
        (sub / "Other.utx").write_bytes(fake_package.build_package(version=128))
        (sub / "notes.txt").write_text("ignored")
        r = run("--scan", self.tmp)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("packages:  2 read, 0 failed", r.stdout)
        self.assertIn("version:   128 (licensee 0) x 1", r.stdout)

    def test_detects_corruption(self):
        bad = self.tmp / "Bad.u"
        bad.write_bytes(fake_package.build_package(corrupt_export=True))
        r = run(bad)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("outside the file", r.stderr)
        r = run("--scan", self.tmp)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("FAIL  Bad.u", r.stdout)

    def test_not_a_package(self):
        junk = self.tmp / "junk.u"
        junk.write_bytes(b"hello world, definitely not a package")
        r = run(junk)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("bad signature", r.stderr)
        truncated = self.tmp / "Trunc.u"
        truncated.write_bytes(fake_package.build_package()[:80])
        r = run(truncated)
        self.assertNotEqual(r.returncode, 0)


if __name__ == "__main__":
    unittest.main()
