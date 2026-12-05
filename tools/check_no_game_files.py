#!/usr/bin/env python3
"""Refuse game files and extracted assets.

Lapifors must never contain any data from the game. This check looks at
file names, sizes and contents, so a renamed file is still caught.

Usage:
  check_no_game_files.py --staged   check files staged for commit (pre-commit hook)
  check_no_game_files.py --all      check every file tracked by git (CI)
  check_no_game_files.py FILE...    check the given files on disk

Exits 1 and lists every offending file if anything is found.
"""

from __future__ import annotations

import subprocess
import sys
from pathlib import PurePosixPath

MAX_BYTES = 5 * 1024 * 1024

BLOCKED_EXTENSIONS = {
    # Unreal packages
    ".u", ".unr", ".utx", ".uax", ".ukx", ".usx", ".umx", ".uvx", ".uxx",
    # Game text and config
    ".int", ".dut", ".swe", ".ini",
    # Media
    ".bik", ".ogg", ".wav", ".bmp", ".tga", ".dds", ".png", ".jpg", ".jpeg",
    # Exported meshes
    ".obj", ".mtl",
    # Disc images, archives, installers, binaries
    ".bin", ".cue", ".iso", ".img", ".mdf", ".mds", ".nrg",
    ".zip", ".cab", ".msi", ".exe", ".dll", ".so",
    ".016", ".256", ".tmp",
}

# (offset, signature, description)
SIGNATURES = [
    (0, b"\xc1\x83\x2a\x9e", "Unreal package"),
    (0, b"PK\x03\x04", "ZIP archive"),
    (0, b"BIK", "Bink video"),
    (0, b"OggS", "Ogg audio"),
    (0, b"MZ", "Windows executable"),
    (0, b"MSCF", "Cabinet archive"),
    (0, b"\x89PNG", "PNG image (exported textures stay outside the repo)"),
    (0x8001, b"CD001", "ISO 9660 image"),
    (16 * 2352 + 16 + 1, b"CD001", "raw CD image"),
]

SIGNATURE_READ = max(off + len(sig) for off, sig, _ in SIGNATURES)


def check_blob(path: str, size: int, head: bytes) -> list[str]:
    """Return reasons why this file must not be committed (empty if fine)."""
    reasons = []
    name = PurePosixPath(path.replace("\\", "/")).name.lower()
    suffix = PurePosixPath(name).suffix
    if suffix in BLOCKED_EXTENSIONS or ".so." in name:
        reasons.append(f"blocked file type '{suffix or name}'")
    if "serial" in name:
        reasons.append("looks like a serial key file")
    if size > MAX_BYTES:
        reasons.append(f"larger than {MAX_BYTES // (1024 * 1024)} MB")
    for off, sig, what in SIGNATURES:
        if head[off:off + len(sig)] == sig:
            reasons.append(f"content looks like a {what}")
    return reasons


def _git(*args: str) -> bytes:
    return subprocess.run(["git", *args], check=True, capture_output=True).stdout


def _staged() -> list[tuple[str, int, bytes]]:
    names = _git("diff", "--cached", "--name-only", "-z", "--diff-filter=ACMR")
    out = []
    for raw in filter(None, names.split(b"\0")):
        path = raw.decode("utf-8", "surrogateescape")
        data = _git("cat-file", "blob", f":{path}")
        out.append((path, len(data), data[:SIGNATURE_READ]))
    return out


def _from_disk(paths: list[str]) -> list[tuple[str, int, bytes]]:
    out = []
    for path in paths:
        try:
            with open(path, "rb") as f:
                head = f.read(SIGNATURE_READ)
                f.seek(0, 2)
                out.append((path, f.tell(), head))
        except (IsADirectoryError, FileNotFoundError):
            continue
    return out


def main(argv: list[str]) -> int:
    if argv == ["--staged"]:
        files = _staged()
    elif argv == ["--all"]:
        names = _git("ls-files", "-z").split(b"\0")
        files = _from_disk([n.decode("utf-8", "surrogateescape") for n in names if n])
    elif argv and not argv[0].startswith("-"):
        files = _from_disk(argv)
    else:
        print(__doc__, file=sys.stderr)
        return 2

    bad = [(p, r) for p, size, head in files if (r := check_blob(p, size, head))]
    for path, reasons in bad:
        print(f"BLOCKED {path}: {'; '.join(reasons)}", file=sys.stderr)
    if bad:
        print(
            "\nLapifors must never contain game files or extracted assets.\n"
            "Unstage these files (git restore --staged <file>) and keep game data "
            "outside the repository.",
            file=sys.stderr,
        )
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
