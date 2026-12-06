"""Tests for `lapifors level` using a fake map. Usage: test_level.py <lapifors binary>"""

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
    return subprocess.run([LAPIFORS, "level", *map(str, args)], capture_output=True, text=True)


class LevelTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp = Path(self._tmp.name)
        self.map = self.tmp / "Fake.unr"
        self.map.write_bytes(fake_package.build_level_package())

    def tearDown(self):
        self._tmp.cleanup()

    def test_summary(self):
        r = run(self.map)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("saved as Fake.unr", r.stdout)
        self.assertIn("Model0: 1 nodes, 1 surfaces, 4 points, 1 sections", r.stdout)
        self.assertIn("visible:   2 triangles", r.stdout)

    def test_scene(self):
        r = run(self.map, "--scene")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("BSP:       2 triangles", r.stdout)
        self.assertIn("meshes:    0 static mesh actors", r.stdout)

    def test_trace(self):
        # The fake floor is the plane z = 0 with open space above it.
        r = run(self.map, "--trace", "50", "50", "100", "50", "50", "-100", "--trace", "50", "50", "100", "60", "50", "10")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("trace:     hit at (50.0, 50.0, 0.0), time 0.500, normal (0.00, 0.00, 1.00)", r.stdout)
        self.assertIn("trace:     clear", r.stdout)

    def test_obj(self):
        out = self.tmp / "fake.obj"
        r = run(self.map, "--obj", out)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        lines = out.read_text().splitlines()
        self.assertEqual([l for l in lines if l.startswith("f ")], ["f 1/1 2/2 3/3", "f 1/1 3/3 4/4"])
        self.assertIn("usemtl Engine.FloorTex", lines)

    def test_scan(self):
        r = run("--scan", self.tmp)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("maps:      1 read and consistent, 0 failed", r.stdout)

    def test_bad_vertex_pool_is_reported(self):
        self.map.write_bytes(fake_package.build_level_package(bad_vert_pool=True))
        r = run(self.map)
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("runs past the vertex pool", r.stdout)

    def test_not_a_map(self):
        self.map.write_bytes(fake_package.build_sound_package())
        r = run(self.map)
        self.assertEqual(r.returncode, 1)
        self.assertIn("no Level object", r.stderr)


if __name__ == "__main__":
    unittest.main()
