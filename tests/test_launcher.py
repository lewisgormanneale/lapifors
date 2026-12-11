"""Checks the launcher: it draws each screen, imports a fake disc as dropping it
on the window would, starts the program the way Play starts the game, and the
app icons are written.

Usage: test_launcher.py <lapifors binary> <icon folder>
Uses a fake disc only; no game data.
"""

import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import fake_disc  # noqa: E402

LAPIFORS = sys.argv.pop(1)
ICONS = Path(sys.argv.pop(1))


def png_size(path):
    data = Path(path).read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", "not a PNG"
    return struct.unpack(">II", data[16:24])


class LauncherTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp = Path(self._tmp.name)
        self.env = dict(os.environ, LAPIFORS_DATA_DIR=str(self.tmp / "data"))

    def tearDown(self):
        self._tmp.cleanup()

    def launcher(self, *args):
        r = subprocess.run([LAPIFORS, "launcher", *map(str, args)], capture_output=True, text=True,
                           env=self.env, timeout=300)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return r

    def shot(self, name, *args):
        out = self.tmp / f"{name}.png"
        self.launcher("--screenshot", out, "--size", "1100x700", *args)
        self.assertEqual(png_size(out), (1100, 700))
        # Painted art and text, not an empty frame.
        self.assertGreater(out.stat().st_size, 60_000, name)
        return out

    def test_first_run_then_import_and_every_tab(self):
        self.shot("first-run")
        iso = self.tmp / "disc.iso"
        iso.write_bytes(fake_disc.build_iso(fake_disc.us_disc_files()))
        self.shot("imported", "--import", iso)
        game = self.tmp / "data" / "hp3"
        self.assertTrue((game / "lapifors-import.json").is_file())
        self.assertTrue((game / "system" / "Core.u").is_file())
        for tab in ["settings", "files", "logs"]:
            self.shot(tab, "--tab", tab)
        for game_tab in ["I", "II"]:
            self.shot("game-" + game_tab, "--game", game_tab)

    def test_play_runs_the_program_and_keeps_its_log(self):
        r = self.launcher("--check-run")
        self.assertIn("check-run: ok", r.stdout)
        logs = list((self.tmp / "data" / "logs").glob("game-*.log"))
        self.assertEqual(len(logs), 1)
        self.assertTrue(logs[0].read_text().startswith("lapifors "))

    def test_saved_games_are_listed(self):
        saves = self.tmp / "data" / "hp3" / "Save"
        saves.mkdir(parents=True)
        for name in ["Save0.lapsave", "Save3.lapsave", "Save1.usa", "notes.txt"]:
            (saves / name).write_bytes(b"LAPSAVE\0")
        listed = self.launcher("--list-saves").stdout.splitlines()
        names = sorted(line.split("\t")[0] for line in listed)
        self.assertEqual(names, ["Autosave", "Slot 1", "Slot 3"])

    def test_updater(self):
        r = self.launcher("--check-updater")
        self.assertIn("check-updater: ok", r.stdout)

    def test_icons(self):
        png = (ICONS / "lapifors.png").read_bytes()
        self.assertEqual(png[:4], b"\x89PNG")
        self.assertEqual(png_size(ICONS / "lapifors.png"), (512, 512))
        icns = (ICONS / "lapifors.icns").read_bytes()
        self.assertEqual(icns[:4], b"icns")
        self.assertEqual(struct.unpack(">I", icns[4:8])[0], len(icns))
        ico = (ICONS / "lapifors.ico").read_bytes()
        self.assertEqual(ico[:4], b"\x00\x00\x01\x00")
        self.assertEqual(struct.unpack("<H", ico[4:6])[0], 7)


if __name__ == "__main__":
    unittest.main()
