"""Tests for `lapifors mesh` using a fake static mesh. Usage: test_mesh.py <lapifors binary>"""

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
    return subprocess.run([LAPIFORS, "mesh", *map(str, args)], capture_output=True, text=True)


class MeshTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp = Path(self._tmp.name)
        self.pkg = self.tmp / "Fake_SM.usx"
        self.pkg.write_bytes(fake_package.build_mesh_package())

    def tearDown(self):
        self._tmp.cleanup()

    def test_list(self):
        r = run(self.pkg)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertRegex(r.stdout, r"Quad\s+4 verts\s+2 tris 1 sections")
        self.assertIn("material 0: Engine.QuadSkin", r.stdout)

    def test_obj(self):
        out = self.tmp / "obj"
        r = run(self.pkg, "--obj", out)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        lines = (out / "Quad.obj").read_text().splitlines()
        self.assertEqual(sum(l.startswith("v ") for l in lines), 4)
        self.assertEqual(sum(l.startswith("vt ") for l in lines), 4)
        faces = [l for l in lines if l.startswith("f ")]
        self.assertEqual(faces, ["f 1/1/1 2/2/2 3/3/3", "f 1/1/1 3/3/3 4/4/4"])
        self.assertIn("usemtl Engine.QuadSkin", lines)

    def test_scan(self):
        r = run("--scan", self.tmp)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("meshes:    1 read, 0 failed", r.stdout)
        self.assertIn("1 of 1 meshes have every vertex inside", r.stdout)

    def test_bad_index_is_rejected(self):
        data = bytearray(fake_package.build_mesh_package())
        marker = bytes([0, 0, 1, 0, 2, 0, 0, 0, 2, 0, 3, 0])
        pos = data.find(marker)
        self.assertGreater(pos, 0)
        data[pos + 10] = 9  # index 9 with only 4 vertices
        self.pkg.write_bytes(bytes(data))
        r = run(self.pkg)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("index out of range", r.stdout)

    def test_refuses_output_inside_repo(self):
        repo = Path(__file__).resolve().parent.parent
        if not (repo / ".git").exists():
            self.skipTest("not running from a git checkout")
        r = run(self.pkg, "--obj", repo / "obj-out")
        self.assertNotEqual(r.returncode, 0)
        self.assertFalse((repo / "obj-out").exists())


if __name__ == "__main__":
    unittest.main()
