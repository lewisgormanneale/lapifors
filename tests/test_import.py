"""End-to-end tests for `lapifors import`, using fake discs (no game data).

Usage: test_import.py <path to lapifors binary>
"""

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import fake_disc  # noqa: E402

LAPIFORS = sys.argv.pop(1)


def run(*args):
    return subprocess.run([LAPIFORS, "import", *map(str, args)], capture_output=True, text=True)


class ImportTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp = Path(self._tmp.name)
        self.dest = self.tmp / "data" / "hp3"

    def tearDown(self):
        self._tmp.cleanup()

    def manifest(self):
        return json.loads((self.dest / "lapifors-import.json").read_text())

    def check_common(self):
        self.assertEqual((self.dest / "system" / "Core.u").read_bytes()[:18], b"fake core package ")
        self.assertEqual((self.dest / "system" / "HGame.u").read_bytes(), bytes(range(256)) * 300)
        self.assertTrue((self.dest / "system" / "Cutscenes" / "0010Intro.int").is_file())
        self.assertTrue((self.dest / "movies" / "EAG_640.bik").is_file())
        self.assertEqual((self.dest / "maps" / "HP3_Big.unr").stat().st_size, 256 * 4096 + 600_000)
        # The disc's own copy of kwGame.u replaces the one in compressed.zip.
        self.assertEqual((self.dest / "system" / "kwGame.u").read_bytes(), b"disc copy of kwGame")
        # Executables, DLLs, shared objects and DRM files are never imported.
        for name in ["hppoa.exe", "Engine.dll", "libSDL-1.2.so.0", "00000000.016"]:
            self.assertFalse((self.dest / "system" / name).exists(), name)
        self.assertFalse((self.dest.parent / "hp3.importing").exists())

    def make_us_cue(self, joliet=True):
        iso = fake_disc.build_iso(fake_disc.us_disc_files(), joliet=joliet)
        cue = self.tmp / "disc.cue"
        fake_disc.write_raw_bin(iso, self.tmp / "disc image.bin", cue)
        return cue

    def test_us_raw_bin_cue(self):
        r = run(self.make_us_cue(), "--dest", self.dest)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("edition:   US", r.stdout)
        self.check_common()
        self.assertEqual((self.dest / "sounds" / "alldialog.uax").read_bytes(), b"us dialog")
        m = self.manifest()
        self.assertEqual(m["edition"], "US")
        paths = {f["path"] for f in m["files"]}
        self.assertIn("system/Core.u", paths)
        self.assertNotIn("system/hppoa.exe", paths)

    def test_raw_bin_without_cue(self):
        self.make_us_cue()
        r = run(self.tmp / "disc image.bin", "--dest", self.dest)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.check_common()

    def test_plain_iso_without_joliet(self):
        iso = self.tmp / "disc.iso"
        iso.write_bytes(fake_disc.build_iso(fake_disc.us_disc_files(), joliet=False))
        r = run(iso, "--dest", self.dest)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.check_common()

    def test_eu_disc_languages(self):
        iso = self.tmp / "eu.iso"
        iso.write_bytes(fake_disc.build_iso(fake_disc.eu_disc_files()))
        r = run(iso, "--list")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("edition:   EU", r.stdout)
        self.assertIn("languages: en, nl, sv", r.stdout)
        self.assertFalse(self.dest.exists())

        r = run(iso, "--dest", self.dest)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.check_common()
        # The UK English pack overrides the base archive's dialogue.
        self.assertEqual((self.dest / "sounds" / "alldialog.uax").read_bytes(), b"uk dialog")
        self.assertEqual(len(list((self.dest / "sounds").iterdir())), 1)

        r = run(iso, "--dest", self.dest, "--language", "nl", "--force")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue((self.dest / "system" / "HpMenu.Dut").is_file())
        self.assertIn("warning:", r.stdout)

    def test_us_disc_has_only_english(self):
        r = run(self.make_us_cue(), "--dest", self.dest, "--language", "nl")
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("not on this disc", r.stderr)
        self.assertFalse(self.dest.exists())

    def test_disc_folder_and_installed_copy(self):
        disc_dir = self.tmp / "disc"
        for name, data in fake_disc.us_disc_files().items():
            (disc_dir / name).parent.mkdir(parents=True, exist_ok=True)
            (disc_dir / name).write_bytes(data)
        r = run(disc_dir, "--dest", self.dest)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("source:    disc folder", r.stdout)
        self.check_common()

        install = self.tmp / "install" / "Game Files"
        for name, data in fake_disc.game_files("installed").items():
            p = install / name.replace("\\", "/")
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)
        (install / "system" / "kwGame.u").write_bytes(b"disc copy of kwGame")
        dest2 = self.tmp / "data2"
        r = run(install.parent, "--dest", dest2)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("source:    installed copy", r.stdout)
        self.assertTrue((dest2 / "system" / "HGame.u").is_file())
        self.assertFalse((dest2 / "system" / "hppoa.exe").exists())

    def test_existing_import_needs_force(self):
        cue = self.make_us_cue()
        self.assertEqual(run(cue, "--dest", self.dest).returncode, 0)
        r = run(cue, "--dest", self.dest)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("--force", r.stderr)
        self.assertEqual(run(cue, "--dest", self.dest, "--force").returncode, 0)

    def test_reimport_keeps_saves_and_settings(self):
        cue = self.make_us_cue()
        self.assertEqual(run(cue, "--dest", self.dest).returncode, 0)
        (self.dest / "Save").mkdir()
        (self.dest / "Save" / "Save1.usa").write_bytes(b"my save")
        (self.dest / "LapiforsUser.ini").write_text("[x]\ny=1\n")
        self.assertEqual(run(cue, "--dest", self.dest, "--force").returncode, 0)
        self.assertEqual((self.dest / "Save" / "Save1.usa").read_bytes(), b"my save")
        self.assertTrue((self.dest / "LapiforsUser.ini").is_file())
        self.check_common()

    def test_imports_beside_kept_saves(self):
        # What the launcher leaves after removing the game data.
        (self.dest / "Save").mkdir(parents=True)
        (self.dest / "Save" / "Save1.usa").write_bytes(b"my save")
        self.assertEqual(run(self.make_us_cue(), "--dest", self.dest).returncode, 0)
        self.assertEqual((self.dest / "Save" / "Save1.usa").read_bytes(), b"my save")
        self.check_common()

    def test_never_replaces_unrelated_folder(self):
        self.dest.mkdir(parents=True)
        (self.dest / "precious.txt").write_text("keep me")
        r = run(self.make_us_cue(), "--dest", self.dest, "--force")
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual((self.dest / "precious.txt").read_text(), "keep me")

    def test_refuses_dest_inside_repo(self):
        repo = Path(__file__).resolve().parent.parent
        if not (repo / ".git").exists():
            self.skipTest("not running from a git checkout")
        r = run(self.make_us_cue(), "--dest", repo / "GameData")
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("outside", r.stderr)
        self.assertFalse((repo / "GameData").exists())

    def test_rejects_unsafe_paths(self):
        files = fake_disc.us_disc_files()
        game = fake_disc.game_files()
        game["system\\..\\..\\escape.txt"] = b"nope"
        game["..\\escape2.txt"] = b"nope"
        files["compressed.zip"] = fake_disc.make_zip(game)
        iso = self.tmp / "evil.iso"
        iso.write_bytes(fake_disc.build_iso(files))
        r = run(iso, "--dest", self.dest)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("skipped unexpected path", r.stdout)
        self.assertFalse((self.tmp / "escape.txt").exists())
        self.assertFalse((self.tmp / "data" / "escape2.txt").exists())

    def test_corrupt_archive_leaves_nothing(self):
        files = fake_disc.us_disc_files()
        z = bytearray(files["compressed.zip"])
        z[60:80] = bytes(20)  # damage the first entry's data
        files["compressed.zip"] = bytes(z)
        iso = self.tmp / "bad.iso"
        iso.write_bytes(fake_disc.build_iso(files))
        r = run(iso, "--dest", self.dest)
        self.assertNotEqual(r.returncode, 0)
        self.assertFalse(self.dest.exists())
        self.assertFalse((self.dest.parent / "hp3.importing").exists())

    def test_not_a_disc(self):
        junk = self.tmp / "junk.bin"
        junk.write_bytes(os.urandom(100_000))
        r = run(junk, "--dest", self.dest)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("not a recognised disc image", r.stderr)


if __name__ == "__main__":
    unittest.main()
