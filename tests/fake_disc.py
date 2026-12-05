"""Builds small fake Prisoner of Azkaban discs for tests.

The files contain made-up bytes, never game data. They only mimic the disc's
layout: an ISO 9660 image (optionally with Joliet names) holding ZIP archives,
written as a plain .iso or as a raw MODE1/2352 .bin with a .cue sheet.
"""

from __future__ import annotations

import io
import struct
import zipfile
from pathlib import Path

SECTOR = 2048


def both16(v):
    return struct.pack("<H", v) + struct.pack(">H", v)


def both32(v):
    return struct.pack("<I", v) + struct.pack(">I", v)


def make_zip(files: dict[str, bytes]) -> bytes:
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as z:
        for name, data in files.items():
            z.writestr(name, data)
    return buf.getvalue()


def game_files(tag: str = "") -> dict[str, bytes]:
    """A tiny stand-in for compressed.zip's contents (Windows separators, mixed case)."""
    return {
        "system\\Core.u": b"fake core package " + tag.encode(),
        "system\\Engine.u": b"fake engine package" * 1000,
        "system\\HGame.u": bytes(range(256)) * 300,
        "system\\kwGame.u": b"zip copy of kwGame",
        "system\\hppoa.exe": b"MZ not really",
        "system\\Engine.dll": b"MZ not really",
        "system\\libSDL-1.2.so.0": b"elf-ish",
        "system\\00000000.016": b"drm marker",
        "system\\Cutscenes\\0010Intro.int": b"[cutscene]",
        "maps\\Entry.unr": b"fake map",
        # Bigger than the importer's 256 KB buffers, and only partly compressible.
        "maps\\HP3_Big.unr": (bytes(range(256)) * 4096) + bytes(i * 7919 % 251 for i in range(600_000)),
        "sounds\\alldialog.uax": b"us dialog",
        "Movies\\EAG_640.bik": b"fake movie",
    }


class _Node:
    def __init__(self, name, data=None):
        self.name, self.data, self.children, self.lba, self.size = name, data, {}, 0, 0

    @property
    def is_dir(self):
        return self.data is None


def build_iso(files: dict[str, bytes], joliet: bool = True, volume_id: str = "HPPoA") -> bytes:
    root = _Node("")
    for path, data in files.items():
        node = root
        parts = path.split("/")
        for d in parts[:-1]:
            node = node.children.setdefault(d, _Node(d))
        node.children[parts[-1]] = _Node(parts[-1], data)

    def enc(name, is_dir):
        if joliet:
            return name.encode("utf-16-be")
        n = name.upper()
        return (n if is_dir else n + ";1").encode("ascii")

    def record(node, name_bytes):
        length = 33 + len(name_bytes)
        length += length % 2
        r = bytearray(length)
        r[0] = length
        r[2:10] = both32(node.lba)
        r[10:18] = both32(node.size)
        r[25] = 2 if node.is_dir else 0
        r[28:32] = both16(1)
        r[32] = len(name_bytes)
        r[33:33 + len(name_bytes)] = name_bytes
        return bytes(r)

    dirs, filesl = [], []

    def walk(n):
        (dirs if n.is_dir else filesl).append(n)
        for c in n.children.values():
            walk(c)

    walk(root)

    def dir_size(n):
        total = len(record(n, b"\0")) * 2
        for c in n.children.values():
            total += len(record(c, enc(c.name, c.is_dir)))
        return ((total + SECTOR - 1) // SECTOR) * SECTOR

    next_lba = 19  # 16 PVD, 17 SVD/terminator, 18 terminator
    for d in dirs:
        d.size = dir_size(d)
        d.lba = next_lba
        next_lba += d.size // SECTOR
    for f in filesl:
        f.size = len(f.data)
        f.lba = next_lba
        next_lba += max(1, (f.size + SECTOR - 1) // SECTOR)

    image = bytearray(next_lba * SECTOR)

    def vd(type_, escape=b""):
        v = bytearray(SECTOR)
        v[0] = type_
        v[1:6] = b"CD001"
        v[6] = 1
        v[40:72] = volume_id.ljust(32).encode("ascii")
        v[88:88 + len(escape)] = escape
        v[156:156 + 34] = record(root, b"\0")[:34]
        return v

    image[16 * SECTOR:17 * SECTOR] = vd(1)
    if joliet:
        image[17 * SECTOR:18 * SECTOR] = vd(2, b"%/E")
        term = 18
    else:
        term = 17
    image[term * SECTOR] = 255
    image[term * SECTOR + 1:term * SECTOR + 6] = b"CD001"

    def parent_of(target, n=root, parent=root):
        if n is target:
            return parent
        for c in n.children.values():
            if c.is_dir:
                p = parent_of(target, c, n)
                if p:
                    return p
        return None

    for d in dirs:
        out = bytearray()
        out += record(d, b"\0")
        out += record(parent_of(d), b"\1")
        for c in d.children.values():
            rec = record(c, enc(c.name, c.is_dir))
            if len(out) % SECTOR + len(rec) > SECTOR:
                out += bytes(SECTOR - len(out) % SECTOR)
            out += rec
        image[d.lba * SECTOR:d.lba * SECTOR + len(out)] = out
    for f in filesl:
        image[f.lba * SECTOR:f.lba * SECTOR + f.size] = f.data
    return bytes(image)


def write_raw_bin(iso: bytes, bin_path: Path, cue_path: Path) -> None:
    """Wraps 2048-byte sectors as raw MODE1/2352 sectors with a cue sheet."""
    with open(bin_path, "wb") as out:
        for i in range(0, len(iso), SECTOR):
            out.write(b"\x00" + b"\xff" * 10 + b"\x00" + bytes(4))  # sync + header
            out.write(iso[i:i + SECTOR])
            out.write(bytes(288))  # EDC/ECC
    cue_path.write_text(f'FILE "{bin_path.name}" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n')


def us_disc_files() -> dict[str, bytes]:
    return {
        "compressed.zip": make_zip(game_files("us")),
        "System/kwGame.u": b"disc copy of kwGame",
        "setup.exe": b"MZ installer",
    }


def eu_disc_files() -> dict[str, bytes]:
    return {
        "compressed.zip": make_zip(game_files("eu")),
        "en-uk_compressed.zip": make_zip({"Sounds\\alldialog.uax": b"uk dialog"}),
        "nl_compressed.zip": make_zip({"Sounds\\alldialog.dut_uax": b"nl dialog",
                                       "System\\HpMenu.Dut": b"[menu]"}),
        "sv_compressed.zip": make_zip({"Sounds\\alldialog.swe_uax": b"sv dialog"}),
        "System/kwGame.u": b"disc copy of kwGame",
    }
