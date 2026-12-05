"""Tests for `lapifors tex` using a fake texture package. Usage: test_tex.py <lapifors binary>"""

import os
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import fake_package  # noqa: E402

LAPIFORS = sys.argv.pop(1)


def run(*args):
    return subprocess.run([LAPIFORS, "tex", *map(str, args)], capture_output=True, text=True)


def read_png_rgba(path: Path):
    data = path.read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    pos, idat, width, height = 8, b"", 0, 0
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        chunk = data[pos + 8:pos + 8 + length]
        if kind == b"IHDR":
            width, height = struct.unpack(">II", chunk[:8])
            assert chunk[8:10] == b"\x08\x06"  # 8-bit RGBA
        elif kind == b"IDAT":
            idat += chunk
        pos += 12 + length
    raw = zlib.decompress(idat)
    stride = width * 4
    rows = []
    for y in range(height):
        row = raw[y * (stride + 1):(y + 1) * (stride + 1)]
        assert row[0] == 0  # no filter
        rows.append(row[1:])
    return width, height, b"".join(rows)


class TexTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp = Path(self._tmp.name)
        (self.tmp / "textures").mkdir()
        self.pkg = self.tmp / "textures" / "Fake.utx"
        data, self.expected = fake_package.build_texture_package()
        self.pkg.write_bytes(data)

    def tearDown(self):
        self._tmp.cleanup()

    def test_list(self):
        r = run(self.pkg)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertRegex(r.stdout, r"Checker\s+P8\s+4x4\s+mips 1")
        self.assertRegex(r.stdout, r"SolidRed\s+DXT1\s+4x4\s+mips 1")

    def test_export_png(self):
        out = self.tmp / "png"
        r = run(self.pkg, "--out", out)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        w, h, rgba = read_png_rgba(out / "Checker.png")
        self.assertEqual((w, h), (4, 4))
        self.assertEqual(rgba, self.expected)
        w, h, rgba = read_png_rgba(out / "SolidRed.png")
        self.assertEqual(rgba, bytes([255, 0, 0, 255]) * 16)

    def test_export_one(self):
        out = self.tmp / "png"
        r = run(self.pkg, "--out", out, "--name", "SolidRed")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual([p.name for p in out.iterdir()], ["SolidRed.png"])
        self.assertNotEqual(run(self.pkg, "--name", "Missing").returncode, 0)

    def test_scan_checks_colours(self):
        r = run("--scan", self.tmp)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("textures:  2 decoded, 0 failed", r.stdout)
        self.assertIn("colours:   2 of 2 match", r.stdout)

    def test_viewer_screenshot(self):
        help_text = subprocess.run([LAPIFORS, "--help"], capture_output=True, text=True).stdout
        if "view" not in help_text:
            self.skipTest("built without the viewer")
        shot = self.tmp / "shot.png"
        env = dict(os.environ, SDL_VIDEODRIVER="offscreen", SDL_RENDER_DRIVER="software")
        r = subprocess.run([LAPIFORS, "view", self.pkg, "--name", "SolidRed", "--screenshot", shot],
                           capture_output=True, text=True, env=env)
        self.assertEqual(r.returncode, 0, r.stderr)
        w, h, rgba = read_png_rgba(shot)
        cx, cy = w // 2, h // 2 + 12
        self.assertEqual(rgba[(cy * w + cx) * 4:(cy * w + cx) * 4 + 4], bytes([255, 0, 0, 255]))

    def test_refuses_output_inside_repo(self):
        repo = Path(__file__).resolve().parent.parent
        if not (repo / ".git").exists():
            self.skipTest("not running from a git checkout")
        r = run(self.pkg, "--out", repo / "png-out")
        self.assertNotEqual(r.returncode, 0)
        self.assertFalse((repo / "png-out").exists())


if __name__ == "__main__":
    unittest.main()
