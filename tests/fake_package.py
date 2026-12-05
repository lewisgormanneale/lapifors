"""Writes small fake Unreal packages for tests (made-up content, never game data)."""

import struct


def compact_index(v: int) -> bytes:
    neg = v < 0
    v = abs(v)
    first = (0x80 if neg else 0) | (v & 0x3F)
    v >>= 6
    if v:
        first |= 0x40
    out = bytearray([first])
    while v:
        b = v & 0x7F
        v >>= 7
        if v:
            b |= 0x80
        out.append(b)
    return bytes(out)


def fstring(s: str) -> bytes:
    data = s.encode("latin-1") + b"\0"
    return compact_index(len(data)) + data


def build_package(version=129, licensee=0, corrupt_export=False) -> bytes:
    names = ["None", "Core", "Engine", "Class", "Package", "Texture", "Actor", "MyGame",
             "MyActor", "Floors", "Stone01", "Stone02", "Brick"]
    n = {name: i for i, name in enumerate(names)}
    # imports: Core.Package Engine; Core.Class Texture (outer Engine); Core.Class Actor (outer Engine)
    imports = [
        (n["Core"], n["Package"], 0, n["Engine"]),
        (n["Core"], n["Class"], -1, n["Texture"]),
        (n["Core"], n["Class"], -1, n["Actor"]),
    ]
    blobs = [b"class data" * 3, b"\x01" * 40, b"\x02" * 50, b"\x03" * 10]
    # exports: MyActor (a class, super Engine.Actor), group Floors, two textures inside it
    exports_def = [
        (0, -3, 0, n["MyActor"]),
        (0, 0, 0, n["Floors"]),
        (-2, 0, 2, n["Stone01"]),
        (-2, 0, 2, n["Stone02"]),
    ]

    header_size = 4 + 2 + 2 + 4 + 4 * 6 + 16 + 4 + 8
    body = bytearray()
    name_offset = header_size
    for name in names:
        body += fstring(name) + struct.pack("<I", 0x00070010)
    import_offset = header_size + len(body)
    for cp, cn, outer, on in imports:
        body += compact_index(cp) + compact_index(cn) + struct.pack("<i", outer) + compact_index(on)
    data_offset = header_size + len(body)
    offsets = []
    for blob in blobs:
        offsets.append(header_size + len(body))
        body += blob
    export_offset = header_size + len(body)
    for i, (cls, sup, outer, name) in enumerate(exports_def):
        size = len(blobs[i])
        off = offsets[i] + (10**6 if corrupt_export and i == 3 else 0)
        body += compact_index(cls) + compact_index(sup) + struct.pack("<i", outer) + compact_index(name)
        body += struct.pack("<I", 0x00070004) + compact_index(size) + compact_index(off)
    del data_offset
    header = struct.pack("<IHHIIIIIII", 0x9E2A83C1, version, licensee, 1, len(names), name_offset,
                         len(exports_def), export_offset, len(imports), import_offset)
    header += bytes(range(16)) + struct.pack("<III", 1, len(exports_def), len(names))
    assert len(header) == header_size
    return header + bytes(body)
