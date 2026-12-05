#!/usr/bin/env python3
"""Compiles src/render/shaders/*.vert|*.frag (GLSL) into SPIR-V (Vulkan) and MSL (Metal)
and writes them as C++ arrays to src/render/shaders/generated/. Run it after changing a
shader and commit the result. Needs glslangValidator and spirv-cross on PATH."""

import pathlib
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
SRC = ROOT / "src" / "render" / "shaders"
OUT = SRC / "generated"


def compile_one(path: pathlib.Path, tmp: pathlib.Path):
    spv = tmp / (path.name + ".spv")
    subprocess.run(["glslangValidator", "-V", "-o", str(spv), str(path)], check=True, stdout=subprocess.DEVNULL)
    msl = subprocess.run(["spirv-cross", str(spv), "--msl", "--msl-version", "20000"],
                         check=True, capture_output=True, text=True).stdout
    return spv.read_bytes(), msl


def main():
    OUT.mkdir(exist_ok=True)
    shaders = sorted(p for p in SRC.iterdir() if p.suffix in (".vert", ".frag"))
    with tempfile.TemporaryDirectory() as t:
        for path in shaders:
            spv, msl = compile_one(path, pathlib.Path(t))
            ident = path.stem + "_" + path.suffix[1:]
            lines = [f"// Generated from {path.name} by tools/build_shaders.py. Do not edit.", "#pragma once", "",
                     "#include <cstddef>", "#include <cstdint>", "", "namespace lapifors::render::shaders {", "",
                     f"inline constexpr std::uint8_t {ident}_spirv[] = {{"]
            for i in range(0, len(spv), 16):
                lines.append("    " + ", ".join(f"0x{b:02x}" for b in spv[i:i + 16]) + ",")
            lines.append("};")
            lines.append(f'inline constexpr const char* {ident}_msl = R"msl({msl})msl";')
            lines += ["", "}  // namespace lapifors::render::shaders", ""]
            (OUT / f"{ident}.h").write_text("\n".join(lines))
            print(f"{path.name}: {len(spv)} bytes SPIR-V, {len(msl)} bytes MSL")


if __name__ == "__main__":
    sys.exit(main())
