"""Retro 16-color four-square mark for ImageWalker 2.0, 2.2, 2.3 and 3.0."""

from __future__ import annotations

import sys
from pathlib import Path

sys.dont_write_bytecode = True
from iconlib import Canvas, Colour, generate

ROOT = Path(__file__).resolve().parents[1]

# Classic Windows 16-color VGA palette entries used by the original icon.
BLACK: Colour = (0, 0, 0)
WHITE: Colour = (255, 255, 255)
GREEN: Colour = (0, 255, 0)
DARK_GREEN: Colour = (0, 128, 0)
CYAN: Colour = (0, 255, 255)
TEAL: Colour = (0, 128, 128)
RED: Colour = (255, 0, 0)
MAROON: Colour = (128, 0, 0)
YELLOW: Colour = (255, 255, 0)
OLIVE: Colour = (128, 128, 0)

PALETTE: frozenset[Colour] = frozenset((
    BLACK, WHITE, GREEN, DARK_GREEN, CYAN, TEAL, RED, MAROON, YELLOW, OLIVE,
))

BAYER4 = (
    (0, 8, 2, 10),
    (12, 4, 14, 6),
    (3, 11, 1, 9),
    (15, 7, 13, 5),
)


def _layout(size: int) -> tuple[int, int, int, tuple[tuple[int, int, Colour, Colour], ...]]:
    """Return (grid_dim, square_size, border_px, squares) for a target extent.

    Order is Top (Green), Right (Cyan), Bottom (Red), Left (Yellow), each with
    exact 4-fold rotational symmetry and a hollow transparent centre.
    """
    if size <= 16:
        return 16, 7, 1, (
            (5, 0, GREEN, DARK_GREEN), (9, 5, CYAN, TEAL),
            (4, 9, RED, MAROON), (0, 4, YELLOW, OLIVE),
        )
    if size <= 20:
        return 20, 9, 1, (
            (6, 0, GREEN, DARK_GREEN), (11, 6, CYAN, TEAL),
            (5, 11, RED, MAROON), (0, 5, YELLOW, OLIVE),
        )
    if size <= 24:
        return 24, 11, 1, (
            (7, 0, GREEN, DARK_GREEN), (13, 7, CYAN, TEAL),
            (6, 13, RED, MAROON), (0, 6, YELLOW, OLIVE),
        )
    if size <= 32:
        return 32, 14, 1, (
            (9, 0, GREEN, DARK_GREEN), (18, 9, CYAN, TEAL),
            (9, 18, RED, MAROON), (0, 9, YELLOW, OLIVE),
        )
    if size == 40:
        return 40, 18, 1, (
            (11, 0, GREEN, DARK_GREEN), (22, 11, CYAN, TEAL),
            (11, 22, RED, MAROON), (0, 11, YELLOW, OLIVE),
        )
    if size == 48:
        return 48, 21, 1, (
            (14, 0, GREEN, DARK_GREEN), (27, 14, CYAN, TEAL),
            (13, 27, RED, MAROON), (0, 13, YELLOW, OLIVE),
        )
    return 64, 28, 1, (
        (18, 0, GREEN, DARK_GREEN), (36, 18, CYAN, TEAL),
        (18, 36, RED, MAROON), (0, 18, YELLOW, OLIVE),
    )


def build_grid(size: int) -> tuple[int, list[list[Colour | None]]]:
    """Rasterise the retro 16-color pinwheel onto an exact pixel grid."""
    grid_dim, sq, border, squares = _layout(size)
    grid: list[list[Colour | None]] = [[None] * grid_dim for _ in range(grid_dim)]

    def shade(ix: int, iy: int, inner: int, bright: Colour, dark: Colour) -> Colour:
        max_d = 2 * (inner - 1)
        t = (ix + iy) / max_d if max_d else 0.5
        if inner <= 6:
            even = (ix + iy) % 2 == 0
            if t <= 0.32:
                return WHITE if even else bright
            if t <= 0.58:
                return bright
            return dark if even else bright
        if inner >= 16 and (ix == 0 or iy == 0) and t < 0.52:
            return WHITE
        threshold = (BAYER4[iy & 3][ix & 3] + 0.5) / 16.0
        if t < 0.43:
            return WHITE if threshold < 0.80 * (1.0 - t / 0.43) else bright
        if t < 0.55:
            return bright
        return dark if threshold < min(1.0, 0.12 + 0.88 * (t - 0.55) / 0.45) else bright

    def put_square(sx: int, sy: int, bright: Colour, dark: Colour, skip_red: bool = False) -> None:
        inner = sq - 2 * border
        rx, ry = bottom[0], bottom[1]
        for dy in range(sq):
            for dx in range(sq):
                gx, gy = sx + dx, sy + dy
                if skip_red and rx <= gx < rx + sq and ry <= gy < ry + sq:
                    continue
                if dx < border or dy < border or dx >= sq - border or dy >= sq - border:
                    grid[gy][gx] = BLACK
                else:
                    grid[gy][gx] = shade(dx - border, dy - border, inner, bright, dark)

    # Classic ImageWalker 1.0-2.2 overlap cycle: Yellow > Green > Cyan > Red > Yellow.
    top, right, bottom, left = squares
    put_square(*bottom)
    put_square(*right)
    put_square(*top)
    put_square(*left, skip_red=True)
    return grid_dim, grid


def draw(canvas: Canvas) -> None:
    """Four black-outlined 16-color dithered squares with cyclic pinwheel occlusion."""
    grid_dim, grid = build_grid(canvas.size)
    step = canvas.view / grid_dim
    for y, row in enumerate(grid):
        x = 0
        while x < grid_dim:
            colour = row[x]
            if colour is None:
                x += 1
                continue
            x2 = x + 1
            while x2 < grid_dim and row[x2] == colour:
                x2 += 1
            canvas.rect(x * step, y * step, (x2 - x) * step, step, colour)
            x = x2


OUTPUTS = {
    ROOT / "src20/res/imagewalker.ico": 256,
    ROOT / "src22/Res/ImageWalker.ico": 256,
    ROOT / "src23/Res/ImageWalker.ico": 256,
    ROOT / "src30/Res/app-icon.bmp": 128,
    ROOT / "src30/Res/app-icon.png": 128,
    ROOT / "src30/Res/app-icon.icns": 512,
}


if __name__ == "__main__":
    # The ICOs are the Windows icons for 2.0, 2.2, 2.3 and 3.0; ICNS is 3.0's macOS bundle icon
    # and the 32-bit BMP is 3.0's title bar logo and X11 icon.
    raise SystemExit(generate(draw, ROOT / "src30/Res/ImageWalker.ico", OUTPUTS))
