"""Tests for skeletal meshes and animations (`lapifors mesh`, `lapifors anim`). Usage: test_skeletal.py <lapifors>"""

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
    return subprocess.run([LAPIFORS, *map(str, args)], capture_output=True, text=True)


def obj_vertices(path):
    return [tuple(float(x) for x in l.split()[1:]) for l in path.read_text().splitlines() if l.startswith("v ")]


class SkeletalTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp = Path(self._tmp.name)
        self.pkg = self.tmp / "Stick.ukx"
        self.pkg.write_bytes(fake_package.build_skeletal_package())

    def tearDown(self):
        self._tmp.cleanup()

    def test_list(self):
        r = run("mesh", self.pkg)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertRegex(r.stdout, r"Stick\s+3 verts\s+1 tris\s+2 bones \(skeletal, animation StickAnim\)")
        self.assertIn("skin 0: Engine.StickSkin", r.stdout)
        self.assertNotIn("problem", r.stdout)

    def test_anim_list(self):
        r = run("anim", self.pkg)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("StickAnim: 2 bones, 1 sequences", r.stdout)
        self.assertRegex(r.stdout, r"Bend\s+10 frames at 30.0 fps")

    def test_reference_pose(self):
        out = self.tmp / "obj"
        r = run("mesh", self.pkg, "--obj", out)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(obj_vertices(out / "Stick.obj"), [(0, 0, 0), (50, 0, 0), (100, 0, 0)])

    def test_posed(self):
        # Halfway through, the tip bone has turned 45 degrees; at the end, 90 degrees.
        for pose, tip in (("Bend@5", (85.3553, 0, -35.3553)), ("Bend@10", (50, 0, -50))):
            out = self.tmp / pose
            r = run("mesh", self.pkg, "--obj", out, "--pose", pose)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            v = obj_vertices(out / "Stick.obj")
            self.assertEqual(v[:2], [(0, 0, 0), (50, 0, 0)])
            for got, want in zip(v[2], tip):
                self.assertAlmostEqual(got, want, places=2)

    def test_unknown_sequence(self):
        r = run("mesh", self.pkg, "--obj", self.tmp / "o", "--pose", "Dance")
        self.assertEqual(r.returncode, 1)
        self.assertIn("no sequence named Dance", r.stdout)

    def test_scan(self):
        r = run("mesh", "--scan", self.tmp)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("skeletal:  1 read and consistent, 0 failed (2 bones)", r.stdout)
        self.assertIn("animation: 1 read and consistent, 0 failed (1 sequences)", r.stdout)

    def test_truncated_mesh_is_an_error(self):
        data = fake_package.build_skeletal_package()
        pos = data.find(b"\x03\x00\x00\x00\x00")  # inside the mesh
        self.pkg.write_bytes(data[:pos] + b"\x7f" + data[pos + 1:])
        r = run("mesh", "--scan", self.tmp)
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("FAIL", r.stdout)


if __name__ == "__main__":
    unittest.main()
