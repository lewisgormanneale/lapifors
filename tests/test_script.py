"""Tests for `lapifors script` using a fake script package. Usage: test_script.py <lapifors binary>"""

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
    return subprocess.run([LAPIFORS, "script", *map(str, args)], capture_output=True, text=True)


class ScriptTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def write(self, name, data):
        path = self.tmp / name
        path.write_bytes(data)
        return path

    def test_reads_everything_exactly(self):
        pkg = self.write("Fake.u", fake_package.build_script_package())
        r = run(pkg)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertRegex(r.stdout, r"Class\s+1 read\n")
        self.assertRegex(r.stdout, r"Function\s+1 read\n")
        self.assertRegex(r.stdout, r"IntProperty\s+1 read\n")
        self.assertRegex(r.stdout, r"StrProperty\s+1 read\n")
        self.assertIn("bytecode:  5 statements, 37 bytes", r.stdout)

    def test_wrong_script_size_is_reported(self):
        pkg = self.write("Bad.u", fake_package.build_script_package(script_size_error=-1))
        r = run(pkg)
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("Function: bytecode ran 1 bytes past its size", r.stdout)

    def test_scan(self):
        (self.tmp / "sys").mkdir()
        self.write("sys/A.u", fake_package.build_script_package())
        r = run("--scan", self.tmp / "sys")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("packages:  1", r.stdout)


if __name__ == "__main__":
    unittest.main()
