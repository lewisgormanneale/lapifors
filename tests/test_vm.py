"""Tests for `lapifors vm` using a fake script package. Usage: test_vm.py <lapifors binary>"""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import fake_package  # noqa: E402

LAPIFORS = sys.argv.pop(1)


class VmTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.system = Path(self._tmp.name) / "System"
        self.system.mkdir()
        (self.system / "Fake.u").write_bytes(fake_package.build_script_package())

    def tearDown(self):
        self._tmp.cleanup()

    def run_vm(self, *args):
        return subprocess.run([LAPIFORS, "vm", str(self.system), *args], capture_output=True, text=True)

    def test_link_all(self):
        r = self.run_vm("--link-all")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("linked:    1 classes, 0 structs, 0 states, 1 functions", r.stdout)

    def test_call_runs_bytecode(self):
        # Hello sets Count, tries a remove and a delegate call (both report problems
        # the script would hit), then returns "hi".
        r = self.run_vm("--call", "Fake.Greeter.Hello")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("result:    hi", r.stdout)
        self.assertIn("bad array remove", r.stdout)

    def test_decompile(self):
        r = self.run_vm("--decompile", "Fake.Greeter")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("class Greeter", r.stdout)
        self.assertIn("Hello()", r.stdout)
        self.assertIn('return "hi"', r.stdout)
        whole = self.run_vm("--decompile", "Fake")
        self.assertEqual(whole.returncode, 0, whole.stdout + whole.stderr)
        self.assertEqual(whole.stdout.strip(), r.stdout.strip())
        missing = self.run_vm("--decompile", "Fake.Greeter.Missing")
        self.assertEqual(missing.returncode, 1)

    def test_unknown_function(self):
        r = self.run_vm("--call", "Fake.Greeter.Missing")
        self.assertEqual(r.returncode, 1)
        self.assertIn("has no function Missing", r.stderr)


if __name__ == "__main__":
    unittest.main()
