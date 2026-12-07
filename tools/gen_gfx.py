#!/usr/bin/env python3
"""Generates src/styx_gfx.c: ROM graphics for the Styx7800 display prototype.

- 11 background image zones (160B, 156x176 pixels, 78 bytes per line),
  stored as non-holey 16-line scattered data (cc7800 puts them in $4000-$8FFF,
  which Maria reads normally even when holey DMA is active).
- The 'window' block: 160A data placed in a Holey DMA enabled 4K block
  ($A000/$C000/$E000). Each group has its bottom L rows set, so that by
  moving the object's high address byte by -15..0 pages, any window of exactly
  L lines can be shown at any vertical position in a 16-line zone, the rest
  being read from the DMA holes (i.e. transparent).
- Player cursor sprite (160A, standard 16-line holey sprite).

Optionally a PNG can be given as the background picture (it is resized to
156x176 and quantized to 12 colors; set the printed colors in P0-P3). Without argument, a procedural sunset is
generated.
"""
import math, sys, random

W, H = 156, 176
import os
TABLES_OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "styx_tables.c")          # 39 columns of 8 pixels, 11 zones of 16 lines
ZONES = 11
COLS = 39

# ---------------------------------------------------------------------------
# Background picture: 160x176 pixels (each pixel is 2 screen pixels wide),
# value 0 = transparent (black), else (palette << 2) | color, palette 0..3,
# color 1..3, i.e. any of the 12 colors P0C1..P3C3 of 160B mode.
# ---------------------------------------------------------------------------
# NTSC colors loaded in P0..P3 by styx.c (keep in sync with main())
PALETTE = [[0x50, 0x52, 0x62], [0x42, 0x44, 0x46], [0x26, 0x28, 0x2a], [0x1a, 0x1c, 0x1e]]
SKY = [(0, 1), (0, 2), (0, 3), (1, 1), (1, 2), (1, 3), (2, 1), (2, 2), (2, 3), (3, 1)]
SUN = [(3, 1), (3, 2), (3, 3)]

def procedural():
    random.seed(7800)
    img = [[0] * W for _ in range(H)]
    bayer = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]
    sunx, suny, sunr = 100, 104, 23
    horizon = 120
    def mountain(x):
        return int(92 + 18 * math.sin(x / 11.5) + 9 * math.sin(x / 3.65 + 1) + 4 * math.sin(x / 1.55))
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
                    c = code(SUN[2 if d < sunr * 2 - 14 else (1 if d < sunr * 2 - 5 else 0)])
                    if y > suny and ((y - suny) // 3) % 3 == 0:
                        c = code((2, 2))
                if y > mountain(x):
                    c = code((0, 1)) if y > mountain(x) + 6 or t < 0.5 else code((0, 2))
                if y < 40 and random.random() < 0.015:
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
    print('// Palette of the PNG (RGB, P0C1..P3C3): %s' % q.getpalette()[:36], file=sys.stderr)
    return img

def enc160b(p0, p1):
    """2 pixels -> one 160B byte (pixel = (palette << 2) | color)."""
    return ((p0 & 3) << 6) | (p0 & 12) | ((p1 & 3) << 4) | ((p1 >> 2) & 3)

# ---------------------------------------------------------------------------
# Window block layout and window tables
# ---------------------------------------------------------------------------
# A window object is a 160A object reading the window block with its high
# address byte = winblk_high + delta. In a zone, line r (0 = top) reads page
# delta + 15 - r of the block: pages outside 0..15 are DMA holes (transparent
# and almost free). A window over lines [r1, r2] uses:
#   - U (all pages set): delta = r1 if r2 == 15, delta = r2 - 15 if r1 == 0. No waste.
#   - B<L> (pages 0..L-1 set): delta = r2 - 15. Lines above r1 read zeros (DMA cost).
#   - T<L> (pages 16-L..15 set): delta = r1. Lines below r2 read zeros (DMA cost).
HIDE_U, HIDE_B4, HIDE_T4, HIDE_B8 = 0, 32, 64, 96
HL_U, HL_B1, HL_T1 = 128, 161, 194          # 32 bytes + 1 corner byte each
EDGE_U, EDGE_B4, EDGE_T4, EDGE_B8 = 227, 228, 229, 230

def window_groups():
    g = []
    # 160A values: hides use color 1 (0x55, black), lines color 2 (0xaa, white),
    # corners and vertical edges are the leftmost pixel in color 2 (0x80)
    g += [('U', 16, 0x55)] * 32 + [('B', 4, 0x55)] * 32 + [('T', 4, 0x55)] * 32 + [('B', 8, 0x55)] * 32
    for (k, L) in (('U', 16), ('B', 1), ('T', 1)):
        g += [(k, L, 0xaa)] * 32 + [(k, L, 0x80)]
    g += [('U', 16, 0x80), ('B', 4, 0x80), ('T', 4, 0x80), ('B', 8, 0x80)]
    assert len(g) == 231
    return g

def window(r1, r2, base_u, base_b4, base_t4, base_b8):
    """Returns (column, delta) of the window covering lines r1..r2."""
    if r2 == 15:
        return base_u, r1
    if r1 == 0:
        return base_u, r2 - 15
    L = r2 - r1 + 1
    if L == 4 and r1 == 4:
        return base_b4, r2 - 15
    if L == 4 and r1 == 8:
        return base_t4, r1
    if L == 8 and r1 == 4:
        return base_b8, r2 - 15
    raise Exception('unexpected window %d-%d' % (r1, r2))

def runs(m, val):
    r, q = [], 0
    while q < 4:
        if ((m >> q) & 1) == val:
            a = q
            while q < 4 and ((m >> q) & 1) == val:
                q += 1
            r.append((a, q - 1))
        else:
            q += 1
    return r

def write_tables():
    t = {k: [] for k in ('hide_cnt', 'hide_delta', 'hide_col', 'edge_cnt', 'edge_delta', 'edge_col')}
    for m in range(16):
        for (kind, val, bases) in (('hide', 0, (HIDE_U, HIDE_B4, HIDE_T4, HIDE_B8)),
                                   ('edge', 1, (EDGE_U, EDGE_B4, EDGE_T4, EDGE_B8))):
            rr = runs(m, val) if (kind == 'edge' or m != 0) else []
            t[kind + '_cnt'].append(len(rr))
            for i in range(2):
                if i < len(rr):
                    col, delta = window(4 * rr[i][0], 4 * rr[i][1] + 3, *bases)
                else:
                    col, delta = 0, 0
                t[kind + '_col'].append(col)
                t[kind + '_delta'].append(delta & 0xff)
    # Horizontal lines on top of quad q (line 4q): U for line 0, B1 for 4, T1 for 8 and 12
    t['hline_col'] = [HL_U, HL_B1, HL_T1, HL_T1]
    t['hline_delta'] = [(-15) & 0xff, (4 - 15) & 0xff, 8, 12]
    s = '// Generated by tools/gen_gfx.py - do not edit\n'
    s += '// For each 4-bit quad mask m (bit q = lines 4q..4q+3 of a zone), up to 2 windows at [2m], [2m+1]:\n'
    s += '// hide_*: black windows over the empty quads, edge_*: vertical edge windows over the set quads.\n'
    s += '// *_col: low byte offset in winblk, *_delta: value to add to the winblk high byte.\n'
    s += '#define HL_CORNER_OFFSET 32\n'
    for k, v in t.items():
        s += 'const char %s[%d] = {%s};\n' % (k, len(v), ', '.join(map(str, v)))
    open(TABLES_OUT, 'w').write(s)

def carr(decl, name, data, per_line=16):
    s = '%s char %s[%d] = {\n' % (decl, name, len(data))
    lines = ['\t' + ', '.join('0x%02x' % v for v in data[i:i + per_line])
             for i in range(0, len(data), per_line)]
    return s + ',\n'.join(lines) + '\n};\n'

def main():
    img = from_png(sys.argv[1]) if len(sys.argv) > 1 else procedural()
    out = ['// Generated by tools/gen_gfx.py - do not edit\n\n']

    # Background zones (row-major, top line first: 'reversed' puts row 0 in the top page)
    for z in range(ZONES):
        data = []
        for r in range(16):
            row = img[z * 16 + r]
            for b in range(COLS * 2):
                data.append(enc160b(row[b * 2], row[b * 2 + 1]))
        out.append(carr('reversed scattered(16,%d)' % (COLS * 2), 'bg_zone%d' % z, data))

    # Window block (160A). Groups of columns: U = set on all 16 lines,
    # B<L> = set on the bottom L lines (pages 0..L-1), T<L> = set on the top L lines.
    data = []
    groups = window_groups()
    for r in range(16):
        for (kind, L, v) in groups:
            on = kind == 'U' or (kind == 'B' and r >= 16 - L) or (kind == 'T' and r < L)
            data.append(v if on else 0)
    out.append(carr('holeydma reversed scattered(16,%d)' % len(groups), 'winblk', data))
    write_tables()

    # Cursor sprite (160A, color 3): 3x5 cross centered on pixel (1, 7)
    spr = [0] * 16
    for r in range(5, 10):
        spr[r] = 0x30
    spr[7] = 0xfc
    out.append(carr('holeydma reversed scattered(16,1)', 'cursor_gfx', spr))

    # Empty display list for blank zones
    out.append('const char blank_dl[2] = {0, 0};\n')
    sys.stdout.write(''.join(out))

if __name__ == '__main__':
    main()
