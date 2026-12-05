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


class PackageWriter:
    """Builds a version 129 package from names, imports and exports with raw object data."""

    def __init__(self):
        self.names = ["None"]
        self.imports = []
        self.exports = []

    def name(self, s):
        if s not in self.names:
            self.names.append(s)
        return self.names.index(s)

    def add_import(self, class_package, class_name, outer, object_name):
        self.imports.append((self.name(class_package), self.name(class_name), outer, self.name(object_name)))
        return -len(self.imports)

    def add_export(self, class_ref, object_name, data, outer=0):
        self.exports.append((class_ref, 0, outer, self.name(object_name), data))
        return len(self.exports)

    def prop(self, name, type_, value: bytes, struct=None):
        size_codes = {1: 0, 2: 1, 4: 2, 12: 3, 16: 4}
        info = type_ | (size_codes[len(value)] << 4)
        out = compact_index(self.name(name)) + bytes([info])
        if struct:
            out += compact_index(self.name(struct))
        return out + value

    def none(self):
        return compact_index(self.name("None"))

    def build(self) -> bytes:
        header_size = 4 + 2 + 2 + 4 + 4 * 6 + 16 + 4 + 8
        body = bytearray()
        name_offset = header_size
        for n in self.names:
            body += fstring(n) + struct.pack("<I", 0)
        import_offset = header_size + len(body)
        for cp, cn, outer, on in self.imports:
            body += compact_index(cp) + compact_index(cn) + struct.pack("<i", outer) + compact_index(on)
        offsets = []
        for e in self.exports:
            offsets.append(header_size + len(body))
            body += e[4]
        export_offset = header_size + len(body)
        for (cls, sup, outer, name, data), off in zip(self.exports, offsets):
            body += compact_index(cls) + compact_index(sup) + struct.pack("<i", outer) + compact_index(name)
            body += struct.pack("<I", 0x00070004) + compact_index(len(data)) + compact_index(off)
        header = struct.pack("<IHHIIIIIII", 0x9E2A83C1, 129, 0, 1, len(self.names), name_offset,
                             len(self.exports), export_offset, len(self.imports), import_offset)
        header += bytes(16) + struct.pack("<III", 1, len(self.exports), len(self.names))
        return header + bytes(body)


def mip(width, height, data: bytes) -> bytes:
    return struct.pack("<I", 0) + compact_index(len(data)) + data + struct.pack("<iiBB", width, height, 2, 2)


def build_texture_package():
    """A palette, a 4x4 P8 texture using it, and a 4x4 DXT1 texture (solid red).

    Returns (package bytes, expected RGBA pixels of the P8 texture).
    """
    w = PackageWriter()
    engine = w.add_import("Core", "Package", 0, "Engine")
    texture_cls = w.add_import("Core", "Class", engine, "Texture")
    palette_cls = w.add_import("Core", "Class", engine, "Palette")

    colours = [(i * 16, 255 - i * 16, (i * 37) % 256, 255) for i in range(16)] + [(0, 0, 0, 255)] * 240
    pal = w.add_export(palette_cls, "Pal", w.none() + compact_index(256) + b"".join(bytes(c) for c in colours))

    indices = bytes([i % 16 for i in range(16)])
    pixels = [colours[i] for i in indices]
    avg = [sum(p[c] for p in pixels) // 16 for c in range(3)]
    props = (w.prop("Palette", 5, compact_index(pal)) +
             w.prop("USize", 2, struct.pack("<i", 4)) + w.prop("VSize", 2, struct.pack("<i", 4)) +
             w.prop("MipZero", 10, bytes([avg[2], avg[1], avg[0], 255]), struct="Color") + w.none())
    w.add_export(texture_cls, "Checker", props + compact_index(1) + mip(4, 4, indices))

    red_block = struct.pack("<HHI", 0xF800, 0x001F, 0)
    props = (w.prop("Format", 1, bytes([3])) + w.prop("USize", 2, struct.pack("<i", 4)) +
             w.prop("VSize", 2, struct.pack("<i", 4)) +
             w.prop("MipZero", 10, bytes([0, 0, 255, 255]), struct="Color") + w.none())
    w.add_export(texture_cls, "SolidRed", props + compact_index(1) + mip(4, 4, red_block))
    return w.build(), b"".join(bytes(p) for p in pixels)


def build_mesh_package():
    """A static mesh: a unit quad (two triangles) in one section, with one material."""
    w = PackageWriter()
    engine = w.add_import("Core", "Package", 0, "Engine")
    mesh_cls = w.add_import("Core", "Class", engine, "StaticMesh")
    texture_cls = w.add_import("Core", "Class", engine, "Texture")
    material = w.add_import("Engine", "Texture", engine, "QuadSkin")
    del texture_cls

    element = (compact_index(w.name("Material")) + bytes([0x05]) + compact_index(material) +
               compact_index(w.name("EnableCollision")) + bytes([0x83]) + w.none())
    array_value = compact_index(1) + element
    materials = compact_index(w.name("Materials")) + bytes([0x09 | (5 << 4)]) + bytes([len(array_value)]) + array_value
    props = materials + w.none()

    f = lambda *v: struct.pack("<%df" % len(v), *v)
    verts = [(0, 0, 0), (100, 0, 0), (100, 0, 100), (0, 0, 100)]
    data = bytearray(props)
    data += f(0, 0, 0, 100, 0, 100) + b"\x01" + f(50, 0, 50, 71)        # UPrimitive bounds
    data += compact_index(1) + struct.pack("<iHHHHH", 0, 0, 0, 3, 2, 2)  # one section, 2 triangles
    data += f(0, 0, 0, 100, 0, 100) + b"\x01"
    data += compact_index(4) + b"".join(f(*v, 0, -1, 0) for v in verts) + struct.pack("<i", 1)
    for _ in range(2):  # colour and alpha streams
        data += compact_index(4) + bytes([255, 255, 255, 255]) * 4 + struct.pack("<i", 1)
    data += compact_index(1) + compact_index(4) + f(0, 0, 1, 0, 1, 1, 0, 1) + struct.pack("<ii", 0, 1)
    data += compact_index(6) + struct.pack("<6H", 0, 1, 2, 0, 2, 3) + struct.pack("<i", 1)
    data += compact_index(0) + struct.pack("<i", 1)  # wireframe indices
    data += compact_index(0)                          # collision model
    w.add_export(mesh_cls, "Quad", bytes(data))
    return w.build()


def wav_file(rate=22050, samples=(0, 1000, -1000, 32767, -32768)) -> bytes:
    """A 16-bit mono PCM RIFF WAVE file."""
    data = struct.pack("<%dh" % len(samples), *samples)
    fmt = struct.pack("<HHIIHH", 1, 1, rate, rate * 2, 2, 16)
    body = b"WAVE" + b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"data" + struct.pack("<I", len(data)) + data
    return b"RIFF" + struct.pack("<I", len(body)) + body


def build_sound_package(bink_data=b"BIKi" + bytes(60)):
    """Two sounds: a short WAVE ("Beep", in group "Fx") and a Bink one ("Line")."""
    w = PackageWriter()
    engine = w.add_import("Core", "Package", 0, "Engine")
    sound_cls = w.add_import("Core", "Class", engine, "Sound")
    core = w.add_import("Core", "Package", 0, "Core")
    package_cls = w.add_import("Core", "Class", core, "Package")
    group = w.add_export(package_cls, "Fx", w.none())

    def sound(file_type, payload, extra):
        return (w.none() + compact_index(w.name(file_type)) + struct.pack("<I", 0) +
                compact_index(len(payload)) + payload + extra)

    w.add_export(sound_cls, "Beep", sound("wav", wav_file(), bytes(8)), outer=group)
    w.add_export(sound_cls, "Line", sound("bik", bink_data, b"lipsync"))
    return w.build()
