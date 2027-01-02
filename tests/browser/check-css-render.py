"""Check QEMU screendumps of css-colours-and-layers.html.

Open the fixture in inFlux at normal zoom with a viewport wider than 700 CSS px.
Capture it with QEMU's "screendump wide.ppm". Narrow the viewport to 700 CSS px
or less (zooming in also works) and capture "narrow.ppm" from the same page.
Run: python3 tests/browser/check-css-render.py wide.ppm narrow.ppm
"""

import sys
from pathlib import Path

MARKER = bytes((229, 0, 229))
GREEN = (32, 128, 64)
RED = (224, 48, 48)


class Screenshot:
    def __init__(self, path):
        magic, size, depth, self.pixels = Path(path).read_bytes().split(b"\n", 3)
        if magic != b"P6" or depth != b"255":
            raise ValueError(f"{path}: expected an 8-bit binary PPM screendump")
        self.width, self.height = map(int, size.split())
        offset = self.pixels.find(MARKER)
        while offset >= 0 and offset % 3 != 0:
            offset = self.pixels.find(MARKER, offset + 1)
        if offset < 0:
            raise ValueError(f"{path}: fixture marker is missing")
        self.y, self.x = divmod(offset // 3, self.width)
        self.cell_width = self.cell_height = 1
        while self.pixel(self.x + self.cell_width, self.y) == MARKER:
            self.cell_width += 1
        while self.pixel(self.x, self.y + self.cell_height) == MARKER:
            self.cell_height += 1

    def pixel(self, x, y):
        if not (0 <= x < self.width and 0 <= y < self.height):
            raise ValueError("fixture is clipped")
        offset = 3 * (y * self.width + x)
        return self.pixels[offset:offset + 3]

    def check(self, name, cell, expected, fraction=0.5, tolerance=0):
        x = self.x + int((cell % 4 + fraction) * self.cell_width)
        y = self.y + int((cell // 4 + 0.5) * self.cell_height)
        actual = tuple(self.pixel(x, y))
        if any(abs(a - b) > tolerance for a, b in zip(actual, expected)):
            raise AssertionError(f"{name}: expected {expected} ± {tolerance}, got {actual}")


wide = Screenshot(sys.argv[1])
wide.check("OKLab red", 1, (255, 0, 0))
wide.check("OKLCH green with degrees", 2, (0, 255, 0))
wide.check("Half-transparent OKLab blue", 3, (127, 127, 255), tolerance=1)
wide.check("OKLCH red with percentage chroma and turns", 4, (255, 0, 0), tolerance=1)
wide.check("Invalid color leaves fallback intact", 5, GREEN)
wide.check("Out-of-gamut OKLCH maps to sRGB", 6, (255, 92, 0), tolerance=3)
wide.check("OKLab from a custom property", 7, (255, 0, 0))
wide.check("Gradient with OKLab and OKLCH stops", 8, (166, 120, 141), tolerance=3)
wide.check("Transparent OKLab gradient near start", 9, (255, 229, 229), 0.1, 3)
wide.check("Transparent OKLab gradient near end", 9, (255, 25, 25), 0.9, 3)
wide.check("Explicit sRGB gradient interpolation", 10, (127, 0, 128), tolerance=3)
wide.check("Quarter-transparent OKLCH red", 25, (255, 191, 191), tolerance=1)

for cell, name in enumerate((
    "Layer order before specificity", "Reversed important layer order",
    "Unlayered normal style", "Inline important style", "Named import layer",
    "Parent layer after sublayer", "Important sublayer before parent",
    "Anonymous layers", "Inactive media import", "Layered custom property",
    "Within-layer specificity", "Within-layer source order", "Same anonymous layer",
    "Inactive media layer ordering",
), start=11):
    wide.check(name, cell, GREEN)

narrow = Screenshot(sys.argv[2])
narrow.check("Layer order after media condition changes", 24, RED)
print("CSS color, gradient, and cascade layer pixel checks passed.")
