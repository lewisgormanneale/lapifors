"""Tests for `lapifors sound` using fake sounds. Usage: test_sound.py <lapifors binary>"""

import struct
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
    return subprocess.run([LAPIFORS, "sound", *map(str, args)], capture_output=True, text=True)


class SoundTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp = Path(self._tmp.name)
        self.pkg = self.tmp / "fake.uax"
        self.pkg.write_bytes(fake_package.build_sound_package())

    def tearDown(self):
        self._tmp.cleanup()

    def test_list(self):
        r = run(self.pkg)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertRegex(r.stdout, r"Fx\.Beep\s+wav\s+54 bytes")
        self.assertRegex(r.stdout, r"Line\s+bik\s+64 bytes")

    def test_wav_export(self):
        out = self.tmp / "wav"
        r = run(self.pkg, "--wav", out, "--name", "Beep")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertRegex(r.stdout, r"Fx\.Beep\s+wav\s+22050 Hz mono")
        data = (out / "Fx.Beep.wav").read_bytes()
        self.assertEqual(data, fake_package.wav_file())

    def test_bad_bink_is_an_error_not_a_crash(self):
        r = run(self.pkg, "--wav", self.tmp / "wav", "--name", "Line")
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertRegex(r.stdout, r"Line\s+error: ")

    def test_scan_reports_failures(self):
        r = run("--scan", self.tmp)
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("sounds:    1 decoded, 1 failed (1 files)", r.stdout)
        self.assertIn("decoder:", r.stdout)

    def test_unsupported_wave_format(self):
        wav = bytearray(fake_package.wav_file())
        struct.pack_into("<H", wav, 20, 2)  # MS ADPCM
        self.pkg.write_bytes(fake_package.build_sound_package().replace(fake_package.wav_file(), bytes(wav)))
        r = run(self.pkg, "--wav", self.tmp / "wav", "--name", "Beep")
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("unsupported WAVE format 2", r.stdout)

    def test_refuses_to_write_into_the_repo(self):
        repo = Path(__file__).resolve().parent.parent
        r = run(self.pkg, "--wav", repo / "build" / "should-not-exist")
        self.assertEqual(r.returncode, 1)
        self.assertIn("refusing", r.stderr)


if __name__ == "__main__":
    unittest.main()
