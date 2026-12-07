#!/usr/bin/env python3
"""sim7800.py - a small Atari 7800 simulator for checking Styx7800 without an emulator.

It is NOT a cycle exact emulator. It runs a 6502 core with a simple timing model
(114 CPU cycles per line, minus the Maria DMA time of the line), raises DLIs at
the last line of the flagged zones, and renders each line from the display
lists the way Maria does: 160A/160B/320A/320C direct objects, 4 and 5-byte headers,
holey DMA 8/16, transparency. Enough to check display lists, Styx tiles,
DMA budget per line and CPU load per frame.

Usage: sim7800.py cart.a78 out_prefix script
  script: comma separated "frames[:keys]" steps. keys: r l d u f (joystick 1),
          R L D U F (joystick 2), s = screenshot at the end of the step.
"""
import sys, zlib, struct

# ---------------------------------------------------------------------------
# Memory
# ---------------------------------------------------------------------------
mem = bytearray(0x10000)
maria = bytearray(0x40)
input_swcha = 0xff
input_fire = [0x80, 0x80]
mstat = 0


def ram_addr(a):
    """Maps RAM mirrors to their $18xx-$27xx location, returns None if not RAM."""
    if 0x40 <= a < 0x100:
        return a + 0x2000
    if 0x140 <= a < 0x200:
        return a + 0x2000
    if 0x1800 <= a < 0x2800:
        return a
    return None


def rd(a):
    a &= 0xffff
    if a < 0x40 and a < 0x20:
        # TIA
        if a == 0x0c:
            return input_fire[0]
        if a == 0x0d:
            return input_fire[1]
        return 0x80
    if a < 0x40:
        if a == 0x28:
            return mstat
        return 0
    if a == 0x280:
        return input_swcha
    if 0x280 <= a < 0x300:
        return 0
    r = ram_addr(a)
    if r is not None:
        return mem[r]
    return mem[a]


def wr(a, v):
    a &= 0xffff
    v &= 0xff
    if a < 0x40:
        if a >= 0x20:
            maria[a] = v
            if a == 0x24:
                wsync[0] = True
        return
    r = ram_addr(a)
    if r is not None:
        mem[r] = v


wsync = [False]

# ---------------------------------------------------------------------------
# 6502 core (official opcodes)
# ---------------------------------------------------------------------------
A = X = Y = 0
SP = 0xff
PC = 0
C = Z = I = D = V = N = 0
cycles = 0


def p_get():
    return (N << 7) | (V << 6) | 0x20 | (D << 3) | (I << 2) | (Z << 1) | C


def p_set(v):
    global N, V, D, I, Z, C
    N = (v >> 7) & 1; V = (v >> 6) & 1; D = (v >> 3) & 1
    I = (v >> 2) & 1; Z = (v >> 1) & 1; C = v & 1


def push(v):
    global SP
    wr(0x100 + SP, v)
    SP = (SP - 1) & 0xff


def pull():
    global SP
    SP = (SP + 1) & 0xff
    return rd(0x100 + SP)


def nz(v):
    global N, Z
    N = (v >> 7) & 1
    Z = 1 if v == 0 else 0
    return v


def rd16(a):
    return rd(a) | (rd(a + 1) << 8)


def rd16zp(a):
    return rd(a & 0xff) | (rd((a + 1) & 0xff) << 8)


# addressing: returns address (or None for immediate value handled separately)
def am(mode):
    global PC
    if mode == 'imm':
        a = PC; PC += 1; return a
    if mode == 'zp':
        a = rd(PC); PC += 1; return a
    if mode == 'zpx':
        a = (rd(PC) + X) & 0xff; PC += 1; return a
    if mode == 'zpy':
        a = (rd(PC) + Y) & 0xff; PC += 1; return a
    if mode == 'abs':
        a = rd16(PC); PC += 2; return a
    if mode == 'abx':
        a = (rd16(PC) + X) & 0xffff; PC += 2; return a
    if mode == 'aby':
        a = (rd16(PC) + Y) & 0xffff; PC += 2; return a
    if mode == 'izx':
        z = (rd(PC) + X) & 0xff; PC += 1; return rd16zp(z)
    if mode == 'izy':
        z = rd(PC); PC += 1; return (rd16zp(z) + Y) & 0xffff
    raise Exception(mode)


def adc(v):
    global A, C, V
    s = A + v + C
    V = 1 if (~(A ^ v) & (A ^ s) & 0x80) else 0
    C = 1 if s > 0xff else 0
    A = nz(s & 0xff)


def sbc(v):
    adc(v ^ 0xff)


def cmp(r, v):
    global C
    C = 1 if r >= v else 0
    nz((r - v) & 0xff)


OPS = {}


def op(code, name, mode, cyc):
    OPS[code] = (name, mode, cyc)


for (name, base) in [('ORA', 0x00), ('AND', 0x20), ('EOR', 0x40), ('ADC', 0x60), ('STA', 0x80), ('LDA', 0xa0), ('CMP', 0xc0), ('SBC', 0xe0)]:
    for (off, mode, cyc) in [(0x01, 'izx', 6), (0x05, 'zp', 3), (0x09, 'imm', 2), (0x0d, 'abs', 4), (0x11, 'izy', 5), (0x15, 'zpx', 4), (0x19, 'aby', 4), (0x1d, 'abx', 4)]:
        if name == 'STA' and mode == 'imm':
            continue
        op(base + off, name, mode, cyc)
for (name, base) in [('ASL', 0x00), ('ROL', 0x20), ('LSR', 0x40), ('ROR', 0x60), ('DEC', 0xc0), ('INC', 0xe0)]:
    for (off, mode, cyc) in [(0x06, 'zp', 5), (0x0e, 'abs', 6), (0x16, 'zpx', 6), (0x1e, 'abx', 7)]:
        op(base + off, name, mode, cyc)
for code, name in [(0x0a, 'ASL'), (0x2a, 'ROL'), (0x4a, 'LSR'), (0x6a, 'ROR')]:
    op(code, name, 'acc', 2)
for code, mode, cyc in [(0xa2, 'imm', 2), (0xa6, 'zp', 3), (0xae, 'abs', 4), (0xb6, 'zpy', 4), (0xbe, 'aby', 4)]:
    op(code, 'LDX', mode, cyc)
for code, mode, cyc in [(0xa0, 'imm', 2), (0xa4, 'zp', 3), (0xac, 'abs', 4), (0xb4, 'zpx', 4), (0xbc, 'abx', 4)]:
    op(code, 'LDY', mode, cyc)
for code, mode, cyc in [(0x86, 'zp', 3), (0x8e, 'abs', 4), (0x96, 'zpy', 4)]:
    op(code, 'STX', mode, cyc)
for code, mode, cyc in [(0x84, 'zp', 3), (0x8c, 'abs', 4), (0x94, 'zpx', 4)]:
    op(code, 'STY', mode, cyc)
for code, mode, cyc in [(0xe0, 'imm', 2), (0xe4, 'zp', 3), (0xec, 'abs', 4)]:
    op(code, 'CPX', mode, cyc)
for code, mode, cyc in [(0xc0, 'imm', 2), (0xc4, 'zp', 3), (0xcc, 'abs', 4)]:
    op(code, 'CPY', mode, cyc)
op(0x24, 'BIT', 'zp', 3); op(0x2c, 'BIT', 'abs', 4)
for code, name in [(0x10, 'BPL'), (0x30, 'BMI'), (0x50, 'BVC'), (0x70, 'BVS'), (0x90, 'BCC'), (0xb0, 'BCS'), (0xd0, 'BNE'), (0xf0, 'BEQ')]:
    op(code, name, 'rel', 2)
for code, name in [(0x18, 'CLC'), (0x38, 'SEC'), (0x58, 'CLI'), (0x78, 'SEI'), (0xb8, 'CLV'), (0xd8, 'CLD'), (0xf8, 'SED'),
                   (0xaa, 'TAX'), (0x8a, 'TXA'), (0xa8, 'TAY'), (0x98, 'TYA'), (0xba, 'TSX'), (0x9a, 'TXS'),
                   (0xca, 'DEX'), (0x88, 'DEY'), (0xe8, 'INX'), (0xc8, 'INY'), (0xea, 'NOP')]:
    op(code, name, 'imp', 2)
op(0x48, 'PHA', 'imp', 3); op(0x68, 'PLA', 'imp', 4); op(0x08, 'PHP', 'imp', 3); op(0x28, 'PLP', 'imp', 4)
op(0x4c, 'JMP', 'abs', 3); op(0x6c, 'JMPI', 'abs', 5); op(0x20, 'JSR', 'abs', 6); op(0x60, 'RTS', 'imp', 6)
op(0x40, 'RTI', 'imp', 6); op(0x00, 'BRK', 'imp', 7)


def step():
    global A, X, Y, SP, PC, C, Z, I, D, V, N
    code = rd(PC)
    if code not in OPS:
        raise Exception('Unknown opcode %02x at %04x' % (code, PC))
    name, mode, cyc = OPS[code]
    PC = (PC + 1) & 0xffff
    if mode == 'rel':
        off = rd(PC); PC = (PC + 1) & 0xffff
        if off >= 0x80:
            off -= 0x100
        take = {'BPL': not N, 'BMI': N, 'BVC': not V, 'BVS': V, 'BCC': not C, 'BCS': C, 'BNE': not Z, 'BEQ': Z}[name]
        if take:
            PC = (PC + off) & 0xffff
            cyc += 1
        return cyc
    if mode == 'imp':
        if name == 'CLC': C = 0
        elif name == 'SEC': C = 1
        elif name == 'CLI': I = 0
        elif name == 'SEI': I = 1
        elif name == 'CLV': V = 0
        elif name == 'CLD': D = 0
        elif name == 'SED': D = 1
        elif name == 'TAX': X = nz(A)
        elif name == 'TXA': A = nz(X)
        elif name == 'TAY': Y = nz(A)
        elif name == 'TYA': A = nz(Y)
        elif name == 'TSX': X = nz(SP)
        elif name == 'TXS': SP = X
        elif name == 'DEX': X = nz((X - 1) & 0xff)
        elif name == 'DEY': Y = nz((Y - 1) & 0xff)
        elif name == 'INX': X = nz((X + 1) & 0xff)
        elif name == 'INY': Y = nz((Y + 1) & 0xff)
        elif name == 'NOP': pass
        elif name == 'PHA': push(A)
        elif name == 'PLA': A = nz(pull())
        elif name == 'PHP': push(p_get() | 0x10)
        elif name == 'PLP': p_set(pull())
        elif name == 'RTS':
            lo = pull(); hi = pull(); PC = ((hi << 8) | lo) + 1 & 0xffff
        elif name == 'RTI':
            p_set(pull()); lo = pull(); hi = pull(); PC = (hi << 8) | lo
        elif name == 'BRK':
            raise Exception('BRK at %04x' % (PC - 1))
        return cyc
    if mode == 'acc':
        v = A
        if name == 'ASL': C = v >> 7; v = (v << 1) & 0xff
        elif name == 'LSR': C = v & 1; v >>= 1
        elif name == 'ROL': v, C = ((v << 1) | C) & 0xff, v >> 7
        elif name == 'ROR': v, C = (v >> 1) | (C << 7), v & 1
        A = nz(v)
        return cyc
    if name == 'JMP':
        PC = rd16(PC); return cyc
    if name == 'JMPI':
        a = rd16(PC); PC = rd(a) | (rd((a & 0xff00) | ((a + 1) & 0xff)) << 8); return cyc
    if name == 'JSR':
        a = rd16(PC); ret = (PC + 1) & 0xffff
        push(ret >> 8); push(ret & 0xff); PC = a; return cyc
    a = am(mode)
    if name == 'LDA': A = nz(rd(a))
    elif name == 'LDX': X = nz(rd(a))
    elif name == 'LDY': Y = nz(rd(a))
    elif name == 'STA': wr(a, A)
    elif name == 'STX': wr(a, X)
    elif name == 'STY': wr(a, Y)
    elif name == 'ORA': A = nz(A | rd(a))
    elif name == 'AND': A = nz(A & rd(a))
    elif name == 'EOR': A = nz(A ^ rd(a))
    elif name == 'ADC': adc(rd(a))
    elif name == 'SBC': sbc(rd(a))
    elif name == 'CMP': cmp(A, rd(a))
    elif name == 'CPX': cmp(X, rd(a))
    elif name == 'CPY': cmp(Y, rd(a))
    elif name == 'BIT':
        v = rd(a); N = v >> 7; V = (v >> 6) & 1; Z = 1 if (A & v) == 0 else 0
    else:
        v = rd(a)
        if name == 'ASL': C = v >> 7; v = (v << 1) & 0xff
        elif name == 'LSR': C = v & 1; v >>= 1
        elif name == 'ROL': v, C = ((v << 1) | C) & 0xff, v >> 7
        elif name == 'ROR': v, C = (v >> 1) | (C << 7), v & 1
        elif name == 'INC': v = (v + 1) & 0xff
        elif name == 'DEC': v = (v - 1) & 0xff
        wr(a, nz(v))
    return cyc


def nmi():
    global PC, I
    push(PC >> 8); push(PC & 0xff); push(p_get() & 0xef)
    I = 1
    PC = rd16(0xfffa)


# ---------------------------------------------------------------------------
# Maria
# ---------------------------------------------------------------------------
DMA_LIMIT = 430
stats = {'max_dma': 0, 'max_dma_line': 0, 'truncated_lines': 0}


def render_line(dl, offset, h16, h8, line_px):
    """Renders one line of a zone. Returns Maria DMA cycles used."""
    ctrl = maria[0x3c]
    rm = ctrl & 3
    cycles = 16
    wm = render_line.wm
    p = dl
    truncated = False
    while True:
        b1 = rd(p + 1)
        if (b1 & 0x5f) == 0:
            break
        if (b1 & 0x1f) == 0:
            # 5-byte header
            lo = rd(p); hi = rd(p + 2); pw = rd(p + 3); hpos = rd(p + 4)
            wm = 1 if b1 & 0x80 else 0
            ind = b1 & 0x20
            p += 5
            cycles += 10
        else:
            lo = rd(p); pw = b1; hi = rd(p + 2); hpos = rd(p + 3)
            ind = 0
            p += 4
            cycles += 8
        width = (32 - (pw & 31)) if (pw & 31) else 32
        pal = pw >> 5
        if ind:
            raise Exception('indirect mode not supported by the simulator')
        addr = (((hi + offset) & 0xff) << 8) | lo
        hole_counted = False
        for i in range(width):
            a = (addr + i) & 0xffff
            holey = a >= 0x8000 and ((h16 and (a & 0x1000)) or (h8 and (a & 0x800)))
            if holey:
                if not hole_counted:
                    cycles += 3; hole_counted = True
                continue
            cycles += 3
            if cycles > DMA_LIMIT:
                truncated = True
                break
            data = rd(a)
            x = ((hpos + i * (4 if rm >= 2 and not wm else 2)) * 2) % 512
            if rm == 3:
                if wm == 0:  # 320A: 8 pixels, PpC2
                    for bit in range(8):
                        if data & (0x80 >> bit):
                            px = (hpos * 2 + i * 8 + bit) % 512
                            if px < 320:
                                line_px[px] = maria[0x20 + pal * 4 + 2]
                else:  # 320C: 4 pixels, palette (P2 | pair bits)
                    for bit in range(4):
                        if data & (0x80 >> bit):
                            pp = (data >> 2) & 3 if bit < 2 else data & 3
                            pn = (pal & 4) | pp
                            px = (hpos * 2 + i * 4 + bit) % 512
                            if px < 320:
                                line_px[px] = maria[0x20 + pn * 4 + 2]
            elif rm == 0 and wm == 0:  # 160A: 4 pixels, PpC1-3
                for k in range(4):
                    c = (data >> (6 - 2 * k)) & 3
                    if c:
                        for s in range(2):
                            px = ((hpos + i * 4 + k) * 2 + s) % 512
                            if px < 320:
                                line_px[px] = maria[0x20 + pal * 4 + c]
            elif rm == 0:  # 160B: 2 pixels, color + palette bits per pixel
                cells = [((data & 12) >> 2, (data >> 6) & 3), (data & 3, (data >> 4) & 3)]
                for k, (pp, c) in enumerate(cells):
                    if c:
                        pn = (pal & 4) | pp
                        for s in range(2):
                            px = ((hpos + i * 2 + k) * 2 + s) % 512
                            if px < 320:
                                line_px[px] = maria[0x20 + pn * 4 + c]
        if truncated:
            break
    render_line.wm = wm
    if truncated:
        stats['truncated_lines'] += 1
    return min(cycles, DMA_LIMIT)


render_line.wm = 0

# NTSC-ish palette: hue 0 = grey, 1..15 around the color wheel
import colorsys


def color_rgb(c):
    """Rough approximation of the NTSC 7800 palette."""
    hue = c >> 4
    lum = (c & 15) / 15.0
    if hue == 0:
        v = int(lum * 255)
        return (v, v, v)
    h = ((45 - (hue - 1) * 24) % 360) / 360.0
    r, g, b = colorsys.hsv_to_rgb(h, 0.85 - 0.4 * lum, 0.25 + 0.75 * lum)
    return (int(r * 255), int(g * 255), int(b * 255))


def write_png(fname, rows):
    h = len(rows); w = len(rows[0])
    raw = bytearray()
    for r in rows:
        raw.append(0)
        for _ in range(2):
            pass
        line = bytearray()
        for c in r:
            rgb = color_rgb(c)
            line += bytes(rgb) * 2
        raw += line
    # double height
    raw2 = bytearray()
    stride = 1 + w * 6
    for y in range(h):
        seg = raw[y * stride:(y + 1) * stride]
        raw2 += seg + seg
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w * 2, h * 2, 8, 2, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(bytes(raw2))) + chunk(b'IEND', b'')
    open(fname, 'wb').write(png)


# ---------------------------------------------------------------------------
# Frame loop
# ---------------------------------------------------------------------------
LINES = 263
FIRST_DMA_LINE = 16       # DLL processing starts here
VISIBLE_LINES = 243
CPU_PER_LINE = 114


def run_frame(frame_rows, cpu_stats):
    global cycles, mstat
    pending_cycles = 0
    dpp = (maria[0x2c] << 8) | maria[0x30]
    dma_on = (maria[0x3c] & 0x60) == 0x40
    # Build list of (line -> zone info)
    zone_ptr = dpp
    zone_line = 0
    zone_h = 0
    zone_entry = None
    busy_cycles = 0
    for line in range(LINES):
        mstat = 0x80 if (line < FIRST_DMA_LINE or line >= FIRST_DMA_LINE + VISIBLE_LINES) else 0
        dma = 0
        dli = False
        if dma_on and FIRST_DMA_LINE <= line < FIRST_DMA_LINE + VISIBLE_LINES:
            if zone_entry is None or zone_line > zone_h:
                b0 = rd(zone_ptr); dlh = rd(zone_ptr + 1); dll_ = rd(zone_ptr + 2)
                zone_entry = (b0, (dlh << 8) | dll_)
                zone_ptr += 3
                zone_h = b0 & 15
                zone_line = 0
            b0, dl = zone_entry
            offset = zone_h - zone_line
            line_px = [maria[0x20]] * 320
            dma = render_line(dl, offset, b0 & 0x40, b0 & 0x20, line_px)
            if dma > stats['max_dma']:
                stats['max_dma'] = dma
                stats['max_dma_line'] = line - FIRST_DMA_LINE
            frame_rows.append(line_px)
            if offset == 0 and (b0 & 0x80):
                dli = True
            zone_line += 1
        avail = CPU_PER_LINE - (dma + 3) // 4
        c = 0
        while c < avail:
            wsync[0] = False
            c += step()
            if wsync[0]:
                break
            if not I and False:
                pass
        busy_cycles += c
        if dli:
            nmi()
    return busy_cycles


def load(fname):
    data = open(fname, 'rb').read()
    rom = data[128:]
    base = 0x10000 - len(rom)
    mem[base:0x10000] = rom
    return base


def main():
    global PC, input_swcha, input_fire
    cart, prefix, script = sys.argv[1], sys.argv[2], sys.argv[3]
    load(cart)
    PC = rd16(0xfffc)
    keymap = {'r': ('a', 0x80), 'l': ('a', 0x40), 'd': ('a', 0x20), 'u': ('a', 0x10),
              'R': ('a', 0x08), 'L': ('a', 0x04), 'D': ('a', 0x02), 'U': ('a', 0x01),
              'f': ('f', 0), 'F': ('f', 1)}
    frame = 0
    shot = 0
    for stepdef in script.split(','):
        parts = stepdef.split(':')
        n = int(parts[0]); keys = parts[1] if len(parts) > 1 else ''
        input_swcha = 0xff
        input_fire = [0x80, 0x80]
        for k in keys:
            if k in keymap:
                t, v = keymap[k]
                if t == 'a':
                    input_swcha &= ~v
                else:
                    input_fire[v] = 0
        for _ in range(n):
            rows = []
            run_frame(rows, None)
            frame += 1
        if 's' in keys:
            fname = '%s_%02d_f%d.png' % (prefix, shot, frame)
            write_png(fname, rows[9:9 + 224] if len(rows) >= 233 else rows)
            shot += 1
            print('screenshot', fname)
    print('frames %d, max DMA %d cycles (display line %d), truncated lines %d' % (
        frame, stats['max_dma'], stats['max_dma_line'] - 9, stats['truncated_lines']))
    if len(sys.argv) > 4:
        dump_dls([int(z) for z in sys.argv[4].split(',')])


def dump_dls(zones):
    """Prints the display lists of the given playfield zones (0-11) and their DMA cost per line.
    The playfield zones start at the 6th DLL entry (2 blank, header, blank, top border)."""
    global DMA_LIMIT
    dll = (maria[0x2c] << 8) | maria[0x30]
    for z in zones:
        e = dll + 15 + 3 * z
        b0 = rd(e); p = (rd(e + 1) << 8) | rd(e + 2)
        print('zone %d entry %02x dl %04x' % (z, b0, p))
        q = p
        while True:
            b1 = rd(q + 1)
            if b1 & 0x5f == 0:
                break
            if b1 & 0x1f == 0:
                lo, hi, pw, hp = rd(q), rd(q + 2), rd(q + 3), rd(q + 4); t = '5B wm%d' % (b1 >> 7); q += 5
            else:
                lo, pw, hi, hp = rd(q), b1, rd(q + 2), rd(q + 3); t = '4B'; q += 4
            w = (32 - (pw & 31)) if pw & 31 else 32
            print('   %s addr %02x%02x pal %d w %d hpos %d' % (t, hi, lo, pw >> 5, w, hp))
        lim = DMA_LIMIT
        DMA_LIMIT = 100000
        costs = [render_line(p, off, b0 & 0x40, b0 & 0x20, [0] * 320) for off in range(b0 & 15, -1, -1)]
        DMA_LIMIT = lim
        print('   DMA per line:', costs)


if __name__ == '__main__':
    main()
