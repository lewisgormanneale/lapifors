"""Unit tests for tools/check_no_game_files.py. Usage: test_game_file_guard.py <path to script>"""

import importlib.util
import sys

sys.dont_write_bytecode = True
import unittest

spec = importlib.util.spec_from_file_location("guard", sys.argv.pop(1))
guard = importlib.util.module_from_spec(spec)
spec.loader.exec_module(guard)


def check(path, data=b"", size=None):
    return guard.check_blob(path, len(data) if size is None else size, data[: guard.SIGNATURE_READ])


class GuardTests(unittest.TestCase):
    def test_source_files_pass(self):
        self.assertEqual(check("src/app/main.cpp", b"int main() {}\n"), [])
        self.assertEqual(check("README.md", b"# Lapifors\n"), [])

    def test_blocks_by_extension(self):
        for name in ["maps/Entry.unr", "system/HGame.u", "Movies/x.bik", "a/disc.bin",
                     "x.cue", "system/hppoa.exe", "system/Default.ini", "libSDL-1.2.so.0"]:
            self.assertTrue(check(name), name)

    def test_blocks_renamed_unreal_package(self):
        self.assertTrue(check("tests/data/innocent.txt", b"\xc1\x83\x2a\x9e" + b"\0" * 60))

    def test_blocks_renamed_zip_and_exe(self):
        self.assertTrue(check("notes.txt", b"PK\x03\x04rest"))
        self.assertTrue(check("tool", b"MZ\x90\x00"))

    def test_blocks_iso_images(self):
        iso = bytearray(0x8010)
        iso[0x8001:0x8006] = b"CD001"
        self.assertTrue(check("image.dat", bytes(iso)))
        raw = bytearray(16 * 2352 + 32)
        raw[16 * 2352 + 17:16 * 2352 + 22] = b"CD001"
        self.assertTrue(check("image.dat", bytes(raw)))

    def test_blocks_images(self):
        self.assertTrue(check("docs/shot.png", b"\x89PNG\r\n"))
        self.assertTrue(check("notes.dat", b"\x89PNG\r\n"))
        self.assertTrue(check("chair.obj", b"v 1 2 3\n"))

    def test_blocks_large_files(self):
        self.assertTrue(check("big.txt", b"hello", size=6 * 1024 * 1024))

    def test_blocks_serial_files(self):
        self.assertTrue(check("Serial-keys.txt", b"x"))


if __name__ == "__main__":
    unittest.main()
