#!/usr/bin/env python3
"""Generates src/styx_gfx.c: ROM graphics for Styx7800.

- 12 background image zones (160B, 96x192 pixels, 48 bytes per line),
  stored as non-holey 16-line scattered data (cc7800 puts them in $4000-$7FFF,
  which Maria reads normally even when holey DMA is active).
- The 'window' block (winblk): 160A data placed in a Holey DMA enabled 4K block
  ($A000/$C000/$E000), see the layout below.
- Player cursor sprite (160A, standard 16-line holey sprite).

Usage: gen_gfx.py [picture.png] > src/styx_gfx.c
With a PNG, the picture is resized to 96x192 and quantized to 12 colors
(the colors to load in P0C1..P3C3 are printed on stderr). Without argument,
a procedural sunset is generated.
"""
import math, sys, random

COLS, ROWS = 24, 24             # Playfield grid: cells of 4 pixels x 8 lines
W, H = COLS * 4, ROWS * 8       # 96 x 192 pixels (160A/B pixels)
ZONES = H // 16

# ---------------------------------------------------------------------------
# Background picture: value 0 = transparent (black), else (palette << 2) | color,
# palette 0..3, color 1..3, i.e. any of the 12 colors P0C1..P3C3 of 160B mode.
# ---------------------------------------------------------------------------
# NTSC colors loaded in P0..P3 by styx.c (keep in sync with main())
PALETTE = [[0x50, 0x52, 0x62], [0x42, 0x44, 0x46], [0x26, 0x28, 0x2a], [0x1a, 0x1c, 0x1e]]
SKY = [(0, 1), (0, 2), (0, 3), (1, 1), (1, 2), (1, 3), (2, 1), (2, 2), (2, 3), (3, 1)]
SUN = [(3, 1), (3, 2), (3, 3)]


def procedural():
    random.seed(7800)
    img = [[0] * W for _ in range(H)]
    bayer = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]
    horizon = 128
    sunx, suny, sunr = 60, 112, 18

    def mountain(x):
        return int(98 + 16 * math.sin(x / 9.0) + 8 * math.sin(x / 3.1 + 1) + 3 * math.sin(x / 1.4))

    def code(pc):
        return (pc[0] << 2) | pc[1]

    for y in range(H):
        for x in range(W):
            t = bayer[y & 3][x & 3] / 16.0
            if y < horizon:
                v = min(len(SKY) - 1, int((y / horizon) ** 1.3 * (len(SKY) - 1) + t))
                c = code(SKY[v])
                d = math.hypot((x - sunx) * 2, (y - suny) * 1.1)
                if d < sunr * 2:
                    c = code(SUN[2 if d < sunr * 2 - 12 else (1 if d < sunr * 2 - 5 else 0)])
                    if y > suny and ((y - suny) // 3) % 3 == 0:
                        c = code((2, 2))
                if y > mountain(x):
                    c = code((0, 1)) if y > mountain(x) + 6 or t < 0.5 else code((0, 2))
                if y < 48 and random.random() < 0.015:
                    c = code((3, 3))  # stars
            else:
                yy = 2 * horizon - y
                ripple = int(2 * math.sin(y * 0.9 + x * 0.1))
                d = math.hypot((x + ripple - sunx) * 2, (yy - suny) * 1.1)
                v = (y - horizon) / (H - horizon) * 2 + t
                c = code((0, 2)) if v < 1.0 else code((0, 1))
                if d < sunr * 2 and ((y // 2) % 2 == 0):
                    c = code(SUN[1] if d < sunr * 2 - 10 else (2, 3))
                elif (y + x // 3) % 7 == 0:
                    c = code((1, 1))
            img[y][x] = c
    return img


def from_png(path):
    from PIL import Image
    im = Image.open(path).convert('RGB').resize((W, H))
    q = im.quantize(colors=12, dither=Image.FLOYDSTEINBERG)
    img = [[0] * W for _ in range(H)]
    for y in range(H):
        for x in range(W):
            i = q.getpixel((x, y))
            img[y][x] = ((i // 3) << 2) | (i % 3 + 1)
    print('Palette of the PNG (RGB, P0C1..P3C3): %s' % q.getpalette()[:36], file=sys.stderr)
    return img


def enc160b(p0, p1):
    """2 pixels -> one 160B byte (pixel = (palette << 2) | color)."""
    return ((p0 & 3) << 6) | (p0 & 12) | ((p1 & 3) << 4) | ((p1 >> 2) & 3)


# ---------------------------------------------------------------------------
# Window block layout (keep in sync with the WIN_* defines of styx.c)
# ---------------------------------------------------------------------------
# A window object is a 160A object reading winblk with its high address byte
# = winblk_high + delta. In a zone, line r (0 = top) reads page delta + 15 - r:
# pages outside 0..15 are DMA holes (transparent, almost free).
#   - U groups (set on all 16 pages): delta = -8 shows lines 0-7, delta = 8
#     shows lines 8-15, delta = -15 shows line 0 only, delta = 0 everything.
#     No DMA is spent on the hidden lines.
#   - T1 group (set on the top page only): delta = 8 shows line 8 only;
#     lines 9-15 read zeros (DMA is spent there).
WIN_GROUPS = [
    ('HIDE_U', 'U', 32, 0x55),     # black (color 1) hides
    ('HL_U', 'U', 32, 0xaa),       # white (color 2) horizontal lines...
    ('HL_U_CORNER', 'U', 1, 0x80), # ...followed by the corner pixel
    ('HL_T1', 'T', 32, 0xaa),
    ('HL_T1_CORNER', 'T', 1, 0x80),
    ('EDGE_U', 'U', 1, 0x80),      # vertical edge: leftmost pixel, color 2
]


def carr(decl, name, data, per_line=16):
    s = '%s char %s[%d] = {\n' % (decl, name, len(data))
    lines = ['\t' + ', '.join('0x%02x' % v for v in data[i:i + per_line])
             for i in range(0, len(data), per_line)]
    return s + ',\n'.join(lines) + '\n};\n'


# ---------------------------------------------------------------------------
# Header: score digits and "STYX" logo (160A, 3 colors as a vertical gradient)
# ---------------------------------------------------------------------------
# Digits are built from 7 thick segments with cut corners (7x12 pixels)
DIGIT_SEGS = ['abcdef', 'bc', 'abged', 'abgcd', 'fgbc', 'afgcd', 'afgedc', 'abc', 'abcdefg', 'abcdfg']


def segment_glyph(segs, w, h, t, m):
    """Glyph w x h with bars t thick; the middle bar starts at row m."""
    g = [[0] * w for _ in range(h)]

    def fill(r0, r1, c0, c1):
        for r in range(r0, r1):
            for c in range(c0, c1):
                g[r][c] = 1
    if 'a' in segs:
        fill(0, t, 0, w)
    if 'g' in segs:
        fill(m, m + t, 0, w)
    if 'd' in segs:
        fill(h - t, h, 0, w)
    if 'f' in segs:
        fill(0, m + t, 0, t)
    if 'b' in segs:
        fill(0, m + t, w - t, w)
    if 'e' in segs:
        fill(m, h, 0, t)
    if 'c' in segs:
        fill(m, h, w - t, w)
    if 'a' in segs and 'f' in segs:
        g[0][0] = 0
    if 'd' in segs and 'c' in segs:
        g[h - 1][w - 1] = 0
    return g


def rows_glyph(rows):
    return [[1 if ch == '#' else 0 for ch in r] for r in rows]


DIGIT_ONE = rows_glyph(['.####..', '#####..'] + ['..###..'] * 8 + ['#######'] * 2)
LOGO_T = rows_glyph(['###########'] * 3 + ['....###....'] * 13)
LOGO_Y = rows_glyph(['###.....###'] * 5 + ['.###...###.', '..###.###..', '...#####...', '...#####...'] +
                    ['....###....'] * 7)
LOGO_X = rows_glyph(['###.....###'] * 5 + ['.###...###.', '..###.###..', '...#####...', '...#####...',
                                           '..###.###..', '.###...###.'] + ['###.....###'] * 5)


def gradient_160a(glyph_rows, ncolors_rows):
    """Encodes rows of pixels (1 = set) to 160A bytes, the color depending on the row."""
    out = []
    for r, row in enumerate(glyph_rows):
        col = ncolors_rows[r]
        b = []
        for i in range(0, len(row), 4):
            v = 0
            for k in range(4):
                if i + k < len(row) and row[i + k]:
                    v |= col << (6 - 2 * k)
            b.append(v)
        out.append(b)
    return out


def header_gfx():
    out = []
    # Digits: 8x16 cells (2 bytes), glyph on rows 2..13
    grad = [1] * 2 + [1] * 4 + [2] * 4 + [3] * 4 + [3] * 2
    cells = []
    for d in range(10):
        if d == 1:
            g = DIGIT_ONE  # Centered, rather than a 7-segment right side
        else:
            g = segment_glyph(DIGIT_SEGS[d], 7, 12, 2, 5)
        g = [[0] * 8] * 2 + [r + [0] for r in g] + [[0] * 8] * 2
        cells.append(gradient_160a(g, grad))
    data = []
    for r in range(16):
        for d in range(10):
            data += cells[d][r]
    out.append(carr('reversed scattered(16,20)', 'digits_gfx', data))
    # Logo: 4 letters of 11x16 with 1 pixel spacing = 47 pixels (12 bytes)
    s_glyph = segment_glyph('afgcd', 11, 16, 3, 6)
    letters = [s_glyph, LOGO_T, LOGO_Y, LOGO_X]
    rows = []
    for r in range(16):
        row = []
        for l in letters:
            row += l[r] + [0]
        rows.append(row[:48])
    grad = [1] * 5 + [2] * 6 + [3] * 5
    enc = gradient_160a(rows, grad)
    out.append(carr('reversed scattered(16,12)', 'logo_gfx', [b for r in enc for b in r]))
    return out


def main():
    img = from_png(sys.argv[1]) if len(sys.argv) > 1 else procedural()
    out = ['// Generated by tools/gen_gfx.py - do not edit\n\n']

    # Background zones (row-major, top line first: 'reversed' puts row 0 in the top page)
    for z in range(ZONES):
        data = []
        for r in range(16):
            row = img[z * 16 + r]
            for b in range(W // 2):
                data.append(enc160b(row[b * 2], row[b * 2 + 1]))
        out.append(carr('reversed scattered(16,%d)' % (W // 2), 'bg_zone%d' % z, data))

    # Window block
    cols = []
    offset = 0
    for (name, kind, n, v) in WIN_GROUPS:
        out.append('#define WIN_%s %d\n' % (name, offset))
        cols += [(kind, v)] * n
        offset += n
    data = []
    for r in range(16):
        for (kind, v) in cols:
            data.append(v if kind == 'U' or (kind == 'T' and r == 0) else 0)
    out.append(carr('holeydma reversed scattered(16,%d)' % len(cols), 'winblk', data))

    # Cursor sprite (160A, color 1): 3x5 cross centered on pixel (1, 7)
    spr = [0] * 16
    for r in range(5, 10):
        spr[r] = 0x10
    spr[7] = 0x54
    out.append(carr('holeydma reversed scattered(16,1)', 'cursor_gfx', spr))

    out += header_gfx()

    out.append('const char blank_dl[2] = {0, 0};\n')
    sys.stdout.write(''.join(out))


if __name__ == '__main__':
    main()
