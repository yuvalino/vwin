"""Draws media/logo.png and media/logo.svg: three pixel-art Windows cursors, each behind the last.

    python media/make_logo.py          (needs Pillow)
"""
from pathlib import Path

from PIL import Image, ImageDraw

SIZE = 512
BACK = (49, 122, 198)                     # same blue as the enscript logo
# The arrow, pixel for pixel (18 x 30): X = black outline, . = white fill.
ARROW = [
    "X",
    "XX",
    "X.X",
    "X..X",
    "X...X",
    "X....X",
    "X.....X",
    "X......X",
    "X.......X",
    "X........X",
    "X.........X",
    "X..........X",
    "X...........X",
    "X............X",
    "X.............X",
    "X..............X",
    "X...............X",
    "X........XXXXXXXXX",
    "X....X...X",
    "X...X X...X",
    "X..X  X...X",
    "X.X    X...X",
    "XX     X...X",
    "X       X...X",
    "        X...X",
    "         X...X",
    "         X...X",
    "          X...X",
    "          X...X",
    "           XXX",
]
# Back to front: (left, top, size of one cursor pixel, strength).  Each copy sits to the right
# of the one in front of it, smaller and fainter, and is partly covered by it.
CURSORS = [(320, 178, 5, 0.45), (247, 148, 7, 0.72), (150, 118, 9, 1.0)]


def blend(colour: tuple[int, int, int], strength: float) -> tuple[int, int, int]:
    return tuple(round(b + (c - b) * strength) for b, c in zip(BACK, colour))


def cells(left: int, top: int, px: int, strength: float):
    """Yield (x, y, size, colour) for every pixel of one cursor."""
    ink = {"X": blend((0, 0, 0), strength), ".": blend((255, 255, 255), strength)}
    for row, line in enumerate(ARROW):
        for col, ch in enumerate(line):
            if ch in ink:
                yield left + col * px, top + row * px, px, ink[ch]


def draw_png(path: Path, supersample: int = 4) -> None:
    k = supersample
    img = Image.new("RGBA", (SIZE * k, SIZE * k), (*BACK, 0))
    d = ImageDraw.Draw(img)
    d.ellipse([0, 0, SIZE * k - 1, SIZE * k - 1], fill=(*BACK, 255))
    img = img.resize((SIZE, SIZE), Image.LANCZOS)       # smooth circle, then crisp pixels on top
    d = ImageDraw.Draw(img)
    for cursor in CURSORS:
        for x, y, px, colour in cells(*cursor):
            d.rectangle([x, y, x + px - 1, y + px - 1], fill=(*colour, 255))
    img.save(path)


def draw_svg(path: Path) -> None:
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {SIZE} {SIZE}" width="{SIZE}" '
           f'height="{SIZE}" shape-rendering="crispEdges">',
           f'  <circle cx="{SIZE // 2}" cy="{SIZE // 2}" r="{SIZE // 2}" fill="#%02x%02x%02x" '
           f'shape-rendering="geometricPrecision"/>' % BACK]
    for cursor in CURSORS:
        out.append("  <g>")
        for x, y, px, colour in cells(*cursor):
            out.append(f'    <rect x="{x}" y="{y}" width="{px}" height="{px}" fill="#%02x%02x%02x"/>' % colour)
        out.append("  </g>")
    out.append("</svg>")
    path.write_text("\n".join(out) + "\n", encoding="utf-8")


if __name__ == "__main__":
    here = Path(__file__).parent
    draw_png(here / "logo.png")
    draw_svg(here / "logo.svg")
    print("wrote", here / "logo.png", "and", here / "logo.svg")
