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


def build_skeletal_package():
    """A two-bone skeletal mesh ("Stick") with one triangle, and an animation ("StickAnim")
    whose one sequence ("Bend") turns the second bone 90 degrees about Z over 10 frames."""
    w = PackageWriter()
    engine = w.add_import("Core", "Package", 0, "Engine")
    mesh_cls = w.add_import("Core", "Class", engine, "SkeletalMesh")
    anim_cls = w.add_import("Core", "Class", engine, "MeshAnimation")
    skin = w.add_import("Engine", "Texture", engine, "StickSkin")
    f = lambda *v: struct.pack("<%df" % len(v), *v)
    i32 = lambda *v: struct.pack("<%di" % len(v), *v)
    ci = compact_index
    anim_ref = len(w.exports) + 2  # exported after the mesh

    d = bytearray(w.none())
    d += f(0, 0, 0, 100, 10, 0) + b"\x01" + f(50, 5, 0, 51)      # UPrimitive bounds
    d += i32(4, 0) + ci(0)                                         # version, vertex count, verts
    d += ci(1) + ci(skin)                                          # textures
    d += f(1, 1, 1) + f(0, 0, 0) + i32(0, 0, 0)                    # scale, origin, rotation
    d += ci(0) + ci(0) + ci(0) + ci(0)                             # face levels, faces, collapse, wedges
    d += ci(1) + struct.pack("<Ii", 0, 0)                          # materials
    d += f(1, 0, 1) + i32(10) + f(0, 0)                            # LOD settings
    d += i32(0) + ci(0) + bytes(36) + bytes(4) + i32(0, 0, 0)      # impostor
    d += f(0)                                                       # skin tesselation
    d += ci(0)                                                      # old points
    d += ci(2)                                                      # bones
    for name, pos, parent in (("Root", (0, 0, 0), 0), ("Tip", (50, 0, 0), 0)):
        d += ci(w.name(name)) + struct.pack("<I", 0) + f(0, 0, 0, 1) + f(*pos) + f(1) + f(1, 1, 1) + i32(1 - parent, parent)
    d += ci(anim_ref) + i32(2)                                      # animation, depth
    d += ci(0) + ci(0) + ci(0) + ci(0) + ci(0)                      # weights, influences, attach x3
    d += ci(0)                                                      # LOD models
    d += ci(0)                                                      # unused object
    d += struct.pack("<I", 0) + ci(3) + f(0, 0, 0, 50, 0, 0, 100, 0, 0)                  # points
    d += struct.pack("<I", 0) + ci(3) + b"".join(struct.pack("<H", i) + f(i / 2, 0) for i in range(3))
    d += struct.pack("<I", 0) + ci(1) + struct.pack("<HHHBBI", 0, 1, 2, 0, 0, 0)          # triangle
    d += struct.pack("<I", 0) + ci(3) + f(1) + struct.pack("<HH", 0, 0) + f(1) + struct.pack("<HH", 1, 1) + \
        f(1) + struct.pack("<HH", 2, 1)                                                    # influences
    d += struct.pack("<I", 0) + ci(0) + struct.pack("<I", 0) + ci(0)                       # collapse, unknown
    d += struct.pack("<I", 0) + ci(0) + ci(0) + ci(0) + ci(0)                              # auth key, Karma, spheres, boxes, models
    w.add_export(mesh_cls, "Stick", bytes(d))

    s = 2 ** -0.5  # stored rotations of non-root bones are conjugated: -45 degrees each half
    a = bytearray(w.none()) + i32(4)
    a += ci(2) + ci(w.name("Root")) + struct.pack("<Ii", 0, 0) + ci(w.name("Tip")) + struct.pack("<Ii", 0, 0)
    a += ci(1) + f(0, 0, 0, 10) + i32(0) + struct.pack("<I", 4) + ci(2) + i32(0, 1)
    a += ci(2)
    a += struct.pack("<I", 0) + ci(1) + f(0, 0, 0, 1) + ci(1) + f(0, 0, 0) + ci(0)               # Root: still
    a += struct.pack("<I", 0) + ci(2) + f(0, 0, 0, 1, 0, 0, -s, s) + ci(1) + f(50, 0, 0) + ci(2) + f(0, 10)
    a += struct.pack("<I", 0) + ci(0) + ci(0) + ci(0) + ci(0)                                   # root track, extra
    a += ci(1) + f(0) + ci(w.name("Bend")) + ci(0) + i32(0, 10) + ci(0) + f(30)
    w.add_export(anim_cls, "StickAnim", bytes(a))
    return w.build()


def build_level_package(bad_vert_pool=False):
    """A map: a Level ("myLevel") whose BSP model is one 100x100 floor quad in one section."""
    w = PackageWriter()
    engine = w.add_import("Core", "Package", 0, "Engine")
    level_cls = w.add_import("Core", "Class", engine, "Level")
    model_cls = w.add_import("Core", "Class", engine, "Model")
    floor = w.add_import("Engine", "Texture", engine, "FloorTex")
    f = lambda *v: struct.pack("<%df" % len(v), *v)
    i32 = lambda *v: struct.pack("<%di" % len(v), *v)
    ci = compact_index
    quad = [(0, 0, 0), (100, 0, 0), (100, 100, 0), (0, 100, 0)]

    m = bytearray(w.none())
    m += f(0, 0, 0, 100, 100, 0) + b"\x01" + f(50, 50, 0, 71)
    m += ci(3) + f(0, 0, 1, 1, 0, 0, 0, 1, 0)                    # vectors: normal, U, V
    m += ci(4) + b"".join(f(*p) for p in quad)                    # points
    m += ci(1)                                                     # one node
    m += f(0, 0, 1, 0) + struct.pack("<Q", 1) + b"\x00"
    m += ci(9 if bad_vert_pool else 0) + ci(0) + ci(-1) + ci(-1) + ci(-1) + ci(-1) + ci(-1)
    m += f(50, 50, 0, 71) + bytes(16) + bytes([0, 0, 4]) + i32(-1, -1) + i32(0, 0, -1)
    m += ci(1) + ci(floor) + struct.pack("<I", 0) + ci(0) + ci(0) + ci(1) + ci(2) + ci(-1) + ci(0)
    m += f(0, 0, 1, 0) + f(32)                                     # surface plane, light-map scale
    m += ci(4) + b"".join(ci(i) + ci(0) for i in range(4))         # verts
    m += i32(0, 0)                                                 # shared sides, zones
    m += ci(0)                                                     # polys
    m += ci(0) + ci(0) + ci(0) + ci(0)                             # bounds, hulls, leaves, lights
    m += i32(0, 0)                                                 # root outside, linked
    m += ci(1) + ci(4)
    for x, y, z in quad:
        m += f(x, y, z) + f(x / 100, y / 100) + f(0, 0) + f(0, 0, 1)
    m += i32(1) + ci(floor) + i32(1) + struct.pack("<I", 0) + i32(-1)
    m += bytes(8)  # light maps etc. follow in real maps; not read
    model = w.add_export(model_cls, "Model0", bytes(m))

    lv = bytearray(w.none()) + i32(2, 2) + ci(0) + ci(0)
    for s in ("unreal", "", "Fake.unr", ""):
        lv += fstring(s) if s else ci(0)
    lv += ci(0) + i32(7777, 1) + ci(model)
    w.add_export(level_cls, "myLevel", bytes(lv))
    return w.build()


def build_script_package(script_size_error=0):
    """A class "Greeter" with an int property, one function with assorted bytecode
    (Let, DynArrayRemove, DelegateFunction, Return string, Return nothing) and
    default properties. `script_size_error` makes the recorded size wrong."""
    w = PackageWriter()
    core = w.add_import("Core", "Package", 0, "Core")
    class_cls = 0  # a class export's class is "Class"
    int_prop_cls = w.add_import("Core", "Class", core, "IntProperty")
    func_cls = w.add_import("Core", "Class", core, "Function")
    str_prop_cls = w.add_import("Core", "Class", core, "StrProperty")
    obj_cls = w.add_import("Core", "Class", core, "Object")
    i32 = lambda v: struct.pack("<i", v)
    # Exports are numbered from 1 in the order added: 1 Greeter, 2 Count, 3 Hello.
    greeter, count, hello, ret = 1, 2, 3, 4
    code = (b"\x0f" + b"\x01" + compact_index(count) + b"\x1d" + i32(5) +             # Count = 5
            b"\x41" + b"\x01" + compact_index(count) + b"\x25" + b"\x26" +          # Remove(Count, 0, 1)
            b"\x43" + compact_index(count) + compact_index(w.name("OnHello")) + b"\x17\x16" +  # OnHello(self)
            b"\x04\x1fhi\x00" +                                                    # return "hi"
            b"\x04\x0b")                                                           # return
    mem_size = 11 + 8 + 11 + 5 + 2
    state_part = bytes(8) + b"\xff" * 8 + b"\xff\xff" + i32(0)
    class_data = (compact_index(obj_cls) + compact_index(0) + compact_index(0) + compact_index(hello) +
                  compact_index(w.name("Greeter")) + compact_index(0) + i32(-1) + i32(-1) + i32(0) +
                  state_part + struct.pack("<I", 0) + bytes(16) +
                  compact_index(0) + compact_index(0) + compact_index(0) + compact_index(w.name("System")) +
                  compact_index(0) +
                  w.prop("Count", 2, i32(3)) + w.none())
    prop_data = w.none() + compact_index(0) + compact_index(0) + i32(1) + struct.pack("<I", 0) + compact_index(0)
    ret_data = w.none() + compact_index(0) + compact_index(0) + i32(1) + struct.pack("<I", 0x480) + compact_index(0)
    func_data = (w.none() + compact_index(0) + compact_index(count) + compact_index(0) + compact_index(ret) +
                 compact_index(w.name("Hello")) + compact_index(0) + i32(10) + i32(100) +
                 i32(mem_size + script_size_error) + code + struct.pack("<HBI", 0, 0, 0))
    w.add_export(class_cls, "Greeter", class_data)
    w.add_export(int_prop_cls, "Count", prop_data, outer=greeter)
    w.add_export(func_cls, "Hello", func_data, outer=greeter)
    w.add_export(str_prop_cls, "ReturnValue", ret_data, outer=hello)
    return w.build()
