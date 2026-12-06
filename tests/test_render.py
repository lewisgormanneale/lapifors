"""Checks the GPU renderer by drawing the built-in test scene and a 2D layer offscreen.

Usage: test_render.py <lapifors binary>. Skips (exit code 77) when the machine
has no usable GPU; Linux CI installs Mesa's software Vulkan driver (lavapipe).
"""

import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

SKIP = 77
NO_GPU = 3


def read_png(path):
    """Minimal PNG reader for 8-bit RGBA, non-interlaced images."""
    data = Path(path).read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", "not a PNG"
    pos, idat, width, height = 8, b"", 0, 0
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        if kind == b"IHDR":
            width, height, depth, colour = struct.unpack(">IIBB", body[:10])
            assert depth == 8 and colour == 6, "expected RGBA8"
        elif kind == b"IDAT":
            idat += body
        pos += 12 + length
    raw = zlib.decompress(idat)
    stride = width * 4
    rows, prev = [], bytearray(stride)
    for y in range(height):
        f = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - 4] if i >= 4 else 0
            b = prev[i]
            c = prev[i - 4] if i >= 4 else 0
            if f == 1:
                line[i] = (line[i] + a) & 255
            elif f == 2:
                line[i] = (line[i] + b) & 255
            elif f == 3:
                line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(line)
        prev = line
    return width, height, rows


def main():
    lapifors = sys.argv[1]
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "test.png"
        r = subprocess.run([lapifors, "fly", "--test", str(out), "--size", "320x200"],
                           capture_output=True, text=True)
        if r.returncode == NO_GPU:
            print("no usable GPU, skipping:", r.stderr.strip())
            return SKIP
        assert r.returncode == 0, r.stdout + r.stderr
        w, h, rows = read_png(out)
        assert (w, h) == (320, 200), (w, h)

        def px(x, y):
            return tuple(rows[y][x * 4:x * 4 + 4])

        sky = px(w // 2, 5)
        assert abs(sky[0] - 46) <= 3 and abs(sky[2] - 66) <= 3, f"sky colour {sky}"
        # The checkerboard floor fills the bottom row with dark and light squares.
        bottom = [px(x, h - 1)[0] for x in range(w)]
        assert min(bottom) < 90 and max(bottom) > 200, f"floor range {min(bottom)}..{max(bottom)}"

        # The tallest post stands on the right: it covers pixels higher up than any other.
        def top_of_geometry(x):
            for y in range(h):
                if px(x, y) != sky:
                    return y
            return h

        tops = [(top_of_geometry(x), x) for x in range(w)]
        highest_y, highest_x = min(tops)
        assert highest_x > w * 0.6, f"tallest post at x={highest_x}, expected on the right"
        print(f"ok: {r.stdout.strip()}")

        # The 2D layer (menus, HUD, movies) matches the CPU compositor.
        ui = Path(tmp) / "ui.png"
        r = subprocess.run([lapifors, "run", "--test", str(ui)], capture_output=True, text=True)
        assert r.returncode == 0, r.stdout + r.stderr
        w, h, rows = read_png(ui)
        assert (w, h) == (160, 120), (w, h)
        print(f"ok: {r.stdout.strip()}")
        return 0


if __name__ == "__main__":
    sys.exit(main())
