/*
    Styx7800
    A Styx/Qix-like game for the Atari 7800, built with cc7800.

    Display principles (see README.md for the details):

    - CTRL read mode is 160A/B. The display is 224 lines high: a 16-line header
      (scores and STYX logo, 160A from ROM), then the playfield.
    - The playfield is a grid of 24 x 24 cells of
      4 pixels x 8 lines (96 x 192 pixels), shown in 12 zones of 16 lines, plus
      two 1-line zones for the top and bottom borders. Each zone holds 2 rows
      of cells ("halves"), so the claimed area of a zone is a 2-bit mask per column.
    - The background part of each zone's display list is built from ROM objects only:
        1. 160B image objects over every column with at least one claimed half
           (always the full 16 lines),
        2. 160A black "hide" windows over the unclaimed halves of these columns,
        3. 160A white vertical edges and horizontal lines on the borders.
      Windows are 160A objects pointing into a holey DMA block (winblk). Moving
      the object's high address byte shows only some lines of the zone: the
      other lines are read from the DMA holes, i.e. transparent and almost free.
    - The Styx is drawn into RAM: the low 64 bytes of each of the 16 RAM pages
      ($18xx-$27xx) form 64 "tiles" of 4x16 pixels (160A), that Maria reads as a
      16-line zone graphic. Two buffers of 32 tiles: at each step, the 8 last
      segments (ring buffer) are redrawn with Bresenham in the hidden buffer,
      which is then displayed. The 3 shades of grey are the 3 colors of one 160A
      palette (2 white, 3 light grey, 3 dark grey segments).
*/

#include "prosystem.h"

unsigned char X, Y;

// ---------------------------------------------------------------------------
// RAM layout. cc7800 allocates ramchip variables in declaration order from
// $1800, then jumps to $2200 after $2040. Every page starts with 64 bytes of
// Styx tiles. Do not add ramchip variables elsewhere: it would shift the map.
// Use the free* arrays for new variables.
// ---------------------------------------------------------------------------
#define DL_SIZE 128
// Page $18
ramchip char tiles18[64];
ramchip char dl0[DL_SIZE];
ramchip char zmask0[24], bg_len[12], dl_end[12], dirty[12], free18[4];
// Page $19
ramchip char tiles19[64];
ramchip char dl1[DL_SIZE];
ramchip char zmask1[24], seg_x0[8], seg_y0[8], seg_x1[8], seg_y1[8], free19[8];
// Page $1A
ramchip char tiles1a[64];
ramchip char dl2[DL_SIZE];
ramchip char zmask2[24], seg_z0[8], seg_nz[8], seg_min[24];
// Page $1B
ramchip char tiles1b[64];
ramchip char dl3[DL_SIZE];
ramchip char zmask3[24], seg_max[24], free1b[16];
// Page $1C
ramchip char tiles1c[64];
ramchip char dl4[DL_SIZE];
ramchip char zmask4[24], sb_col[24], free1c[16];
// Page $1D
ramchip char tiles1d[64];
ramchip char dl5[DL_SIZE];
ramchip char zmask5[24], sb_w[24], free1d[16];
// Page $1E
ramchip char tiles1e[64];
ramchip char dl6[DL_SIZE];
ramchip char zmask6[24], sb_hpos[24], free1e[16];
// Page $1F
ramchip char tiles1f[64];
ramchip char dl7[DL_SIZE];
ramchip char zmask7[24], zmin[12], zmax[12], free1f[16];
// Page $20 (only $2000-$203F is free: $2040-$20FF is the zeropage shadow)
ramchip char tiles20[64];
// Page $21: $2100-$213F are tiles too, but not allocated by cc7800
// (the rest of the page is the stack shadow)
// Page $22
ramchip char tiles22[64];
ramchip char dl8[DL_SIZE];
ramchip char zmask8[24], zcol[12], border_dl[6], free22[22];
// Page $23
ramchip char tiles23[64];
ramchip char dl9[DL_SIZE];
ramchip char zmask9[24], hmask[24], free23[16];
// Page $24
ramchip char tiles24[64];
ramchip char dl10[DL_SIZE];
ramchip char zmask10[24], free24[40];
// Page $25
ramchip char tiles25[64];
ramchip char dl11[DL_SIZE];
ramchip char zmask11[24], free25[40];
// Page $26
ramchip char tiles26[64];
ramchip char dll[60], free26[132];
// Page $27
ramchip char tiles27[64];
ramchip char hdr_dl[56], score[12], free27[124];

#include "styx_gfx.c"

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------
#define ZONES 12
#define COLS 24             // Playfield columns (cells of 4 pixels)
#define ROWS 24             // Playfield rows (cells of 8 lines)
#define PF_X 32             // Horizontal position of the playfield (160 mode pixels)
#define PF_W 96             // Width in pixels
#define PF_H 192            // Height in lines

// Palettes. The 160B image uses P0-P3 (12 colors). 160A objects:
// P4: Styx: C1 = white, C2 = light grey, C3 = dark grey
// P5: player 1 (C1: cursor, C2: rubber band; C1-C3: score gradient)
// P6: player 2
// P7: C1 = black (hides), C2 = white (edges and lines)
#define PAL_IMAGE 0
#define PAL_STYX 4
#define PAL_PLAYER1 5
#define PAL_LINES 7

// Window deltas (added to the winblk high address byte)
#define DELTA_TOP_HALF 0xf8     // -8: lines 0-7
#define DELTA_BOTTOM_HALF 8     // lines 8-15
#define DELTA_LINE0 0xf1        // -15: line 0 only
#define DELTA_LINE8 8           // with the T1 group: line 8 only

#define MAX_IMG_COLS 15         // 4-byte headers can't encode a width of 32
#define BG_LIMIT 96             // Max bytes used by the background part of a DL
#define DL_LIMIT (DL_SIZE - 6)

#define NB_SEGS 8
#define BUF_TILES 32
#define TILE_PAGE 0x18
#define MAX_SEG_DY 32
#define MAX_SEG_DX 40
#define STYX_BUDGET0 60      // Pixels drawn in the frame of a Styx move
#define STYX_BUDGET 170      // Pixels drawn in the next frames

const char *dls[ZONES] = {dl0, dl1, dl2, dl3, dl4, dl5, dl6, dl7, dl8, dl9, dl10, dl11};
const char *zmasks[ZONES] = {zmask0, zmask1, zmask2, zmask3, zmask4, zmask5, zmask6, zmask7, zmask8, zmask9, zmask10, zmask11};
const char *bgzones[ZONES] = {bg_zone0, bg_zone1, bg_zone2, bg_zone3, bg_zone4, bg_zone5, bg_zone6, bg_zone7, bg_zone8, bg_zone9, bg_zone10, bg_zone11};
// Tile row pointers: row 0 (top line of a zone) is read from the last page
const char *tile_rows[16] = {0x2700, 0x2600, 0x2500, 0x2400, 0x2300, 0x2200, 0x2100, 0x2000, 0x1f00, 0x1e00, 0x1d00, 0x1c00, 0x1b00, 0x1a00, 0x1900, 0x1800};
// Vertical window for a 2-bit half mask (1 = top half, 2 = bottom half, 3 = both)
const char half_delta[4] = {0, DELTA_TOP_HALF, DELTA_BOTTOM_HALF, 0};
// 160A pixel masks
const char pix_mask[4] = {0xc0, 0x30, 0x0c, 0x03};
// Color of a segment according to its age (0 = newest): 2 white, 3 light grey, 3 dark grey
const char age_color[NB_SEGS] = {0x55, 0x55, 0xaa, 0xaa, 0xaa, 0xff, 0xff, 0xff};
const char next_seg[NB_SEGS] = {1, 2, 3, 4, 5, 6, 7, 0};
// Styx endpoint speeds (pixels per step)
const char styx_speed[8] = {-6, -4, -3, -2, 2, 3, 4, 6};
const char seg3[NB_SEGS] = {0, 3, 6, 9, 12, 15, 18, 21};

// ---------------------------------------------------------------------------
// Zeropage variables
// ---------------------------------------------------------------------------
char *dlp, *mp, *pp, *gp, *tp;
char zz, dlx, c, m, n, start, i, j, k, h, w, lo, hi, pal, hpos, wm, delta, hcorner;
char frame_cnt, loop_cnt, end_flag;
char rnd, ok, scoring;

// Styx
char seg_head;                  // Ring buffer index of the newest segment
char sdisp;                     // Displayed tile buffer (0 or 1)
char sax, say, sbx, sby;        // Endpoints (x in playfield pixels 0..95, y in lines 0..191)
char savx, savy, sbvx, sbvy;    // Velocities (signed)
char nax, nay, nbx, nby;
char lx0, ly0, lx1, ly1, ldx, ldy, lsx, lerr, lbx, lpix, lrow, lzone, lstepy, ldiff, lmask, lcolpat;
char nmin[3], nmax[3], nz0, nnz;
char styx_phase, styx_k, styx_i, styx_budget, lcount, sb_end[2];

// Players
char pgx[2], pgy[2], pax[2], pay[2], pdraw[2], pdelay[2];
char rx0, rx1, ry0, ry1;

// ---------------------------------------------------------------------------
// Display list interrupt at the end of the playfield
// ---------------------------------------------------------------------------
void interrupt dli()
{
    end_flag = 1;
    frame_cnt++;
}

char random()
{
    // 8-bit xorshift
    rnd ^= rnd << 3;
    rnd ^= rnd >> 5;
    rnd ^= rnd << 4;
    return rnd;
}

// ---------------------------------------------------------------------------
// Background display lists (ROM objects only)
// ---------------------------------------------------------------------------

// Emits a 160A object (lo, hi, w, pal, hpos) in dlp at dlx, with a 5-byte
// header if the write mode has to be switched.
void emit_160a()
{
    if (dlx >= BG_LIMIT) return;
    Y = dlx;
    if (wm) {
        dlp[Y++] = lo;
        dlp[Y++] = 0x40;
        dlp[Y++] = hi;
        dlp[Y++] = pal | ((-w) & 31);
        dlp[Y++] = hpos;
        wm = 0;
    } else {
        dlp[Y++] = lo;
        dlp[Y++] = pal | ((-w) & 31);
        dlp[Y++] = hi;
        dlp[Y++] = hpos;
    }
    dlx = Y;
}

// Emits horizontal line runs: columns where (hmask & h) != 0, using the
// window group ending at corner byte hcorner, with high byte hi.
void emit_hlines()
{
    c = 0;
    while (c != COLS) {
        X = c;
        if (hmask[X] & h) {
            start = c;
            do {
                c++;
                X++;
            } while (c != COLS && (hmask[X] & h));
            n = c - start;
            lo = hcorner - n;
            w = n + 1;
            hpos = PF_X + (start << 2);
            emit_160a();
        } else c++;
    }
}

void build_bg()
{
    X = zz;
    dlp = dls[X];
    mp = zmasks[X];
    gp = bgzones[X];
    if (X) pp = zmasks[--X]; else pp = mp;
    dlx = 0;

    // 1. 160B image runs over columns with at least one claimed half
    wm = 0xff; // Unknown write mode: force a 5-byte header
    c = 0;
    while (c != COLS) {
        Y = c;
        if (mp[Y]) {
            start = c;
            do {
                c++;
                Y++;
            } while (c != COLS && mp[Y] && c - start != MAX_IMG_COLS);
            n = c - start;
            lo = gp;
            lo += start << 1;
            hi = gp >> 8;
            Y = dlx;
            if (wm != 1) {
                dlp[Y++] = lo;
                dlp[Y++] = 0xc0; // 5-byte header, write mode 1 (160B)
                dlp[Y++] = hi;
                dlp[Y++] = (PAL_IMAGE << 5) | ((-(n << 1)) & 31);
                dlp[Y++] = PF_X + (start << 2);
                wm = 1;
            } else {
                dlp[Y++] = lo;
                dlp[Y++] = (PAL_IMAGE << 5) | ((-(n << 1)) & 31);
                dlp[Y++] = hi;
                dlp[Y++] = PF_X + (start << 2);
            }
            dlx = Y;
        } else c++;
    }
    if (wm == 0xff) wm = 1; // No image: the first 160A object needs a 5-byte header too

    // 2. Black hides over the unclaimed half of half claimed columns
    pal = PAL_LINES << 5;
    c = 0;
    while (c != COLS) {
        Y = c;
        m = mp[Y];
        if (m == 1 || m == 2) {
            start = c;
            do {
                c++;
                Y++;
            } while (c != COLS && mp[Y] == m);
            w = c - start;
            hpos = PF_X + (start << 2);
            lo = winblk;
            lo += WIN_HIDE_U;
            X = m ^ 3; // The other half
            hi = (winblk >> 8) + half_delta[X];
            emit_160a();
        } else c++;
    }

    // 3. Vertical edges (grid lines 0..24)
    w = 1;
    lo = winblk;
    lo += WIN_EDGE_U;
    for (c = 0; c != COLS + 1; c++) {
        Y = c;
        if (c == 0 || c == COLS) {
            m = 3;
        } else {
            m = mp[Y];
            Y--;
            m ^= mp[Y];
        }
        if (m) {
            X = m;
            hi = (winblk >> 8) + half_delta[X];
            hpos = PF_X + (c << 2);
            emit_160a();
        }
    }

    // 4. Horizontal lines on top of each half (bit 0: line 0, bit 1: line 8)
    for (Y = 0; Y != COLS; Y++) {
        m = mp[Y];
        h = ((m ^ (m >> 1)) & 1) << 1;        // Line 8: top half != bottom half
        if (zz) h |= ((pp[Y] >> 1) ^ m) & 1;  // Line 0: bottom half of the zone above != top half
        hmask[Y] = h;
    }
    h = 1;
    hi = (winblk >> 8) + DELTA_LINE0;
    hcorner = winblk;
    hcorner += WIN_HL_U_CORNER;
    emit_hlines();
    h = 2;
    hi = (winblk >> 8) + DELTA_LINE8;
    hcorner = winblk;
    hcorner += WIN_HL_T1_CORNER;
    emit_hlines();

    X = zz;
    bg_len[X] = dlx;
    Y = dlx;
    dlp[++Y] = 0; // Terminate (in case no dynamic part is added)
}

// Rebuilds one dirty zone, if any
void rebuild_dirty()
{
    for (X = 0; X != ZONES; X++) {
        if (dirty[X]) {
            dirty[X] = 0;
            zz = X;
            build_bg();
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// Dynamic part of the display lists (cursors, rubber bands, Styx)
// ---------------------------------------------------------------------------

// Appends a 4-byte header object to zone X's DL (lo, hi, w, pal, hpos).
// 160A write mode is guaranteed since every background ends with 160A edges.
void dyn_emit()
{
    dlp = dls[X];
    Y = dl_end[X];
    if (Y < DL_LIMIT) {
        dlp[Y++] = lo;
        dlp[Y++] = pal | ((-w) & 31);
        dlp[Y++] = hi;
        dlp[Y++] = hpos;
        dl_end[X] = Y;
    }
}

// Cursor of player k, centered on grid point (pgx, pgy)
void dyn_cursor()
{
    X = k;
    h = (pgy[X] << 3) + 9; // Top line of the sprite + 16
    hpos = PF_X - 1 + (pgx[X] << 2);
    pal = (PAL_PLAYER1 + k) << 5;
    w = 1;
    lo = cursor_gfx;
    i = h >> 4; // zone + 1
    j = h & 15;
    if (i != 0 && i <= ZONES) {
        X = i - 1;
        hi = (cursor_gfx >> 8) + j;
        dyn_emit();
    }
    if (j && i < ZONES) {
        X = i;
        hi = (cursor_gfx >> 8) + j - 16;
        dyn_emit();
    }
}

// Rubber band rectangle of player k
void dyn_rubber()
{
    X = k;
    if (pgx[X] < pax[X]) { rx0 = pgx[X]; rx1 = pax[X]; } else { rx0 = pax[X]; rx1 = pgx[X]; }
    if (pgy[X] < pay[X]) { ry0 = pgy[X]; ry1 = pay[X]; } else { ry0 = pay[X]; ry1 = pgy[X]; }
    pal = (PAL_PLAYER1 + k) << 5;
    // Horizontal lines (not on the borders, which are always drawn)
    for (i = 0; i != 2; i++) {
        if (i) m = ry1; else m = ry0;
        if (m != 0 && m != ROWS) {
            if (m & 1) {
                hi = (winblk >> 8) + DELTA_LINE8;
                lo = winblk;
                lo += WIN_HL_T1_CORNER;
            } else {
                hi = (winblk >> 8) + DELTA_LINE0;
                lo = winblk;
                lo += WIN_HL_U_CORNER;
            }
            n = rx1 - rx0;
            lo -= n;
            w = n + 1;
            hpos = PF_X + (rx0 << 2);
            X = m >> 1;
            dyn_emit();
        }
    }
    // Vertical lines: rows ry0 .. ry1 - 1
    w = 1;
    for (zz = ry0 >> 1; zz != ZONES; zz++) {
        h = zz << 1; // First row of the zone
        if (h >= ry1) break;
        m = 0;
        if (h >= ry0) m = 1;
        if (h + 1 < ry1) m |= 2;
        X = m;
        hi = (winblk >> 8) + half_delta[X];
        lo = winblk;
        lo += WIN_EDGE_U;
        hpos = PF_X + (rx0 << 2);
        X = zz;
        dyn_emit();
        hpos = PF_X + (rx1 << 2);
        X = zz;
        dyn_emit();
    }
}

void build_dynamic()
{
    for (X = 0; X != ZONES; X++) {
        dl_end[X] = bg_len[X];
    }
    // Players first: if a line runs out of DMA time, Maria drops the last objects
    for (k = 0; k != 2; k++) {
        X = k;
        if (pdraw[X]) dyn_rubber();
        dyn_cursor();
    }
    // Styx: one object per zone from the displayed tile buffer
    pal = PAL_STYX << 5;
    hi = TILE_PAGE;
    if (sdisp) i = ZONES; else i = 0;
    for (zz = 0; zz != ZONES; zz++) {
        X = i;
        w = sb_w[X];
        if (w) {
            lo = sb_col[X];
            hpos = sb_hpos[X];
            X = zz;
            dyn_emit();
        }
        i++;
    }
    // Terminate all display lists
    for (X = 0; X != ZONES; X++) {
        dlp = dls[X];
        Y = dl_end[X];
        dlp[++Y] = 0;
    }
}

// ---------------------------------------------------------------------------
// Claimed area
// ---------------------------------------------------------------------------

void score_add10();

// Fills cells [rx0, rx1[ x [ry0, ry1[ and marks the zones as dirty
void fill_rect()
{
    for (h = ry0; h != ry1; h++) {
        X = h >> 1;
        mp = zmasks[X];
        dirty[X] = 1;
        m = (h & 1) + 1;
        for (Y = rx0; Y != rx1; Y++) {
            if (!(mp[Y] & m)) {
                mp[Y] |= m;
                if (scoring) score_add10();
            }
        }
    }
    X = ry1 >> 1;
    if (X < ZONES) dirty[X] = 1; // Bottom line of the rectangle
}

// Is the cell of pixel (c, h) claimed ? Result in ok.
void cell_claimed()
{
    X = h >> 4;
    mp = zmasks[X];
    Y = c >> 2;
    ok = mp[Y] & (((h >> 3) & 1) + 1);
}

// ---------------------------------------------------------------------------
// Styx
// ---------------------------------------------------------------------------

// Bresenham setup for the segment (lx0, ly0) - (lx1, ly1), ly0 <= ly1
void line_setup()
{
    lrow = ly0 & 15;
    lzone = ly0 >> 4;
    if (lx1 >= lx0) {
        ldx = lx1 - lx0;
        lsx = 0;
    } else {
        ldx = lx0 - lx1;
        lsx = 1;
    }
    ldy = ly1 - ly0;
    if (ldx >= ldy) {
        lerr = ldx >> 1;
        n = ldx + 1;
        ldiff = ldx - ldy;
    } else {
        lerr = ldy >> 1;
        n = ldy + 1;
        ldiff = ldy - ldx;
    }
}

// Measures the tile columns used by the segment in each zone (nz0, nnz, nmin, nmax).
// Only the zone changes matter: they happen on y steps.
void line_measure()
{
    line_setup();
    lbx = lx0;
    nz0 = lzone;
    nnz = 0;
    c = lx0 >> 2;
    nmin[0] = c; nmax[0] = c;
    // Distance in lines to the next zone
    k = 16 - lrow;
    do {
        // Step
        if (ldx >= ldy) {
            if (lsx) lbx--; else lbx++;
            if (lerr < ldy) {
                lerr += ldiff;
                lstepy = 1;
            } else {
                lerr -= ldy;
                lstepy = 0;
            }
        } else {
            lstepy = 1;
            if (lerr < ldx) {
                lerr += ldiff;
                if (lsx) lbx--; else lbx++;
            } else {
                lerr -= ldx;
            }
        }
        n--;
        if (!n) break;
        c = lbx >> 2;
        if (lstepy) {
            k--;
            if (!k) {
                k = 16;
                X = ++nnz;
                nmin[X] = c; nmax[X] = c;
                continue;
            }
        }
        X = nnz;
        if (c < nmin[X]) nmin[X] = c;
        if (c > nmax[X]) nmax[X] = c;
    } while (1);
    nnz++;
}

// Next zone while drawing: Y is converted to the new zone's tile columns
void line_next_zone()
{
    lrow = 0;
    X = lzone;
    h = Y - (zcol[X] - zmin[X]); // Byte column in the playfield
    lzone++;
    X++;
    Y = zcol[X] - zmin[X] + h;
}

// Draws the segment in the hidden tile buffer (zcol/zmin), with color pattern lcolpat
// (0x55: C1, 0xaa: C2, 0xff: C3). One loop per octant group to keep it fast.
void line_draw()
{
    line_setup();
    X = lzone;
    Y = zcol[X] - zmin[X] + (lx0 >> 2);
    X = lx0 & 3;
    lmask = pix_mask[X];
    tp = tile_rows[X = lrow];
    if (ldx >= ldy) {
        if (lsx) {
            do {
                tp[Y] ^= (tp[Y] ^ lcolpat) & lmask;
                lmask <<= 2;
                if (!lmask) { lmask = 0x03; Y--; }
                if (lerr < ldy) {
                    lerr += ldiff;
                    lrow++;
                    if (lrow == 16) line_next_zone();
                    tp = tile_rows[X = lrow];
                } else lerr -= ldy;
            } while (--n);
        } else {
            do {
                tp[Y] ^= (tp[Y] ^ lcolpat) & lmask;
                lmask >>= 2;
                if (!lmask) { lmask = 0xc0; Y++; }
                if (lerr < ldy) {
                    lerr += ldiff;
                    lrow++;
                    if (lrow == 16) line_next_zone();
                    tp = tile_rows[X = lrow];
                } else lerr -= ldy;
            } while (--n);
        }
    } else {
        if (lsx) {
            do {
                tp[Y] ^= (tp[Y] ^ lcolpat) & lmask;
                if (lerr < ldx) {
                    lerr += ldiff;
                    lmask <<= 2;
                    if (!lmask) { lmask = 0x03; Y--; }
                } else lerr -= ldx;
                lrow++;
                if (lrow == 16) line_next_zone();
                tp = tile_rows[X = lrow];
            } while (--n);
        } else {
            do {
                tp[Y] ^= (tp[Y] ^ lcolpat) & lmask;
                if (lerr < ldx) {
                    lerr += ldiff;
                    lmask >>= 2;
                    if (!lmask) { lmask = 0xc0; Y++; }
                } else lerr -= ldx;
                lrow++;
                if (lrow == 16) line_next_zone();
                tp = tile_rows[X = lrow];
            } while (--n);
        }
    }
}

void styx_move()
{
    // A
    nax = sax + savx;
    if (nax >= PF_W - 1 || nax == 0) { savx = -savx; nax = sax + savx; }
    nay = say + savy;
    if (nay >= PF_H - 1 || nay == 0) { savy = -savy; nay = say + savy; }
    // Bounce on the claimed area (unless already inside it, so that it can get out)
    c = sax; h = say; cell_claimed();
    if (!ok) {
        c = nax; h = nay; cell_claimed();
        if (ok) { savx = -savx; savy = -savy; nax = sax; nay = say; }
    }
    // B
    nbx = sbx + sbvx;
    if (nbx >= PF_W - 1 || nbx == 0) { sbvx = -sbvx; nbx = sbx + sbvx; }
    nby = sby + sbvy;
    if (nby >= PF_H - 1 || nby == 0) { sbvy = -sbvy; nby = sby + sbvy; }
    c = sbx; h = sby; cell_claimed();
    if (!ok) {
        c = nbx; h = nby; cell_claimed();
        if (ok) { sbvx = -sbvx; sbvy = -sbvy; nbx = sbx; nby = sby; }
    }
    // Random changes of velocity
    if ((random() & 7) == 0) {
        h = random();
        X = (h >> 1) & 7;
        if (h & 1) savx = styx_speed[X]; else savy = styx_speed[X];
    }
    if ((random() & 7) == 0) {
        h = random();
        X = (h >> 1) & 7;
        if (h & 1) sbvx = styx_speed[X]; else sbvy = styx_speed[X];
    }
}

// B comes closer to A (the new segment was too long or the Styx too big)
void styx_shrink()
{
    if (sbx < sax) sbvx = 2; else sbvx = -2;
    if (sby < say) sbvy = 2; else sbvy = -2;
    sbx += sbvx;
    sby += sbvy;
}

void styx_draw();
void styx_step();

// One Styx step every 2 frames (3 when it is big): move it and draw a few segments,
// then draw the others and show the buffer
void styx_update()
{
    // Note: keep this function after one that doesn't end by storing styx_phase
    // (cc7800 would then drop the load of styx_phase below)
    if (styx_phase) {
        styx_budget = STYX_BUDGET;
        styx_draw();
    } else styx_step();
}

// Moves the Styx and prepares the hidden tile buffer
void styx_step()
{
    styx_move();
    // The new segment, ordered by y
    if (nay <= nby) {
        lx0 = nax; ly0 = nay; lx1 = nbx; ly1 = nby;
    } else {
        lx0 = nbx; ly0 = nby; lx1 = nax; ly1 = nay;
    }
    if (lx1 >= lx0) h = lx1 - lx0; else h = lx0 - lx1;
    if (ly1 - ly0 > MAX_SEG_DY || h > MAX_SEG_DX) {
        styx_shrink();
        return;
    }
    line_measure();

    // Tiles needed per zone: union of the 7 previous segments and the new one
    for (X = 0; X != ZONES; X++) {
        zmin[X] = 0xff;
        zmax[X] = 0;
    }
    k = seg_head;
    for (i = 0; i != NB_SEGS - 1; i++) {
        X = k;
        n = seg_nz[X];
        zz = seg_z0[X];
        j = seg3[X];
        while (n) {
            X = j;
            h = seg_min[X];
            c = seg_max[X];
            X = zz;
            if (h < zmin[X]) zmin[X] = h;
            if (c > zmax[X]) zmax[X] = c;
            zz++;
            j++;
            n--;
        }
        k = next_seg[X = k];
        k = next_seg[X = k];
        k = next_seg[X = k];
        k = next_seg[X = k];
        k = next_seg[X = k];
        k = next_seg[X = k];
        k = next_seg[X = k]; // k - 1 (mod 8)
    }
    zz = nz0;
    for (j = 0; j != nnz; j++) {
        X = j;
        h = nmin[X];
        c = nmax[X];
        X = zz;
        if (h < zmin[X]) zmin[X] = h;
        if (c > zmax[X]) zmax[X] = c;
        zz++;
    }
    // Hidden buffer: allocate the tiles zone by zone
    if (sdisp) { i = 0; start = 0; } else { i = ZONES; start = BUF_TILES; }
    h = start + BUF_TILES;
    j = i; // Remember the buffer's first index
    for (zz = 0; zz != ZONES; zz++) {
        X = zz;
        if (zmin[X] != 0xff) {
            w = zmax[X] - zmin[X] + 1;
            zcol[X] = start;
            start += w;
        }
    }
    if (start > h) {
        styx_shrink(); // Too big for the buffer
        return;
    }
    // Accepted: store the new segment in place of the oldest one
    sax = nax; say = nay; sbx = nbx; sby = nby;
    seg_head = next_seg[X = seg_head];
    X = seg_head;
    seg_x0[X] = lx0; seg_y0[X] = ly0; seg_x1[X] = lx1; seg_y1[X] = ly1;
    seg_z0[X] = nz0; seg_nz[X] = nnz;
    Y = seg3[X];
    for (X = 0; X != nnz; X++) {
        seg_min[Y] = nmin[X];
        seg_max[Y] = nmax[X];
        Y++;
    }

    // Clear the tiles previously used in the hidden buffer (16 stores per column)
    X = sdisp ^ 1;
    h = sb_end[X];
    sb_end[X] = start;
    if (X) X = BUF_TILES; else X = 0;
    while (X != h) {
        asm("LDA #0", 2);
        asm("STA $1800,X", 3); asm("STA $1900,X", 3); asm("STA $1A00,X", 3); asm("STA $1B00,X", 3);
        asm("STA $1C00,X", 3); asm("STA $1D00,X", 3); asm("STA $1E00,X", 3); asm("STA $1F00,X", 3);
        asm("STA $2000,X", 3); asm("STA $2100,X", 3); asm("STA $2200,X", 3); asm("STA $2300,X", 3);
        asm("STA $2400,X", 3); asm("STA $2500,X", 3); asm("STA $2600,X", 3); asm("STA $2700,X", 3);
        X++;
    }
    // Record the new layout
    i = j;
    for (zz = 0; zz != ZONES; zz++) {
        X = zz;
        if (zmin[X] != 0xff) {
            w = zmax[X] - zmin[X] + 1;
            c = zcol[X];
            h = PF_X + (zmin[X] << 2);
            X = i;
            sb_w[X] = w;
            sb_col[X] = c;
            sb_hpos[X] = h;
        } else {
            X = i;
            sb_w[X] = 0;
        }
        i++;
    }
    // Draw the segments from the oldest one, with a small budget in this frame
    // (which already had to move, measure and clear)
    styx_k = next_seg[X = seg_head];
    styx_i = NB_SEGS - 1;
    styx_budget = STYX_BUDGET0;
    styx_draw();
}

// Draws the segments of the ring buffer, from the oldest to the newest, until the
// pixel budget of the frame is spent. Shows the buffer when all are drawn.
void styx_draw()
{
    do {
        X = styx_k;
        if (seg_nz[X]) {
            lx0 = seg_x0[X]; ly0 = seg_y0[X]; lx1 = seg_x1[X]; ly1 = seg_y1[X];
            // Pixel count: the longest of dx and dy, plus 1
            if (lx1 >= lx0) lcount = lx1 - lx0; else lcount = lx0 - lx1;
            h = ly1 - ly0;
            if (h > lcount) lcount = h;
            lcount++;
            if (lcount > styx_budget) break; // Next frame
            styx_budget -= lcount;
            X = styx_i;
            lcolpat = age_color[X];
            line_draw();
        }
        styx_k = next_seg[X = styx_k];
        styx_i--;
        if (styx_i == 0xff) {
            sdisp ^= 1; // Display it
            styx_phase = 0;
            return;
        }
    } while (1);
    styx_phase = 1;
}

// ---------------------------------------------------------------------------
// Players (placeholder gameplay: draw rectangles with the joystick + button)
// ---------------------------------------------------------------------------
void players_update()
{
    for (k = 0; k != 2; k++) {
        if (k) {
            h = ~*SWCHA & 0x0f;
            m = *INPT5 & 0x80;
        } else {
            h = (~*SWCHA) >> 4;
            m = *INPT4 & 0x80;
        }
        X = k;
        if (pdelay[X]) pdelay[X]--;
        else if (h) {
            pdelay[X] = 4;
            if ((h & 8) && pgx[X] != COLS) pgx[X]++;
            if ((h & 4) && pgx[X] != 0) pgx[X]--;
            if ((h & 2) && pgy[X] != ROWS) pgy[X]++;
            if ((h & 1) && pgy[X] != 0) pgy[X]--;
        }
        if (!m) {
            // Button pressed
            if (!pdraw[X]) {
                pdraw[X] = 1;
                pax[X] = pgx[X];
                pay[X] = pgy[X];
            }
        } else if (pdraw[X]) {
            pdraw[X] = 0;
            if (pgx[X] < pax[X]) { rx0 = pgx[X]; rx1 = pax[X]; } else { rx0 = pax[X]; rx1 = pgx[X]; }
            if (pgy[X] < pay[X]) { ry0 = pgy[X]; ry1 = pay[X]; } else { ry0 = pay[X]; ry1 = pgy[X]; }
            if (rx0 != rx1 && ry0 != ry1) {
                scoring = 1;
                fill_rect();
                scoring = 0;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Initialization
// ---------------------------------------------------------------------------
void build_dll()
{
    X = 0;
    // 243 lines: 9 + 10 lines outside of the 224 lines display
    dll[X++] = 0x08; dll[X++] = blank_dl >> 8; dll[X++] = blank_dl;
    // Header: logo and scores (a 16-line zone between 7 blank lines)
    dll[X++] = 0x06; dll[X++] = blank_dl >> 8; dll[X++] = blank_dl;
    dll[X++] = 0x0f; dll[X++] = hdr_dl >> 8; dll[X++] = hdr_dl;
    dll[X++] = 0x06; dll[X++] = blank_dl >> 8; dll[X++] = blank_dl;
    // Top border: a 1-line zone
    dll[X++] = 0x00; dll[X++] = border_dl >> 8; dll[X++] = border_dl;
    // 12 playfield zones of 16 lines, holey DMA 16 lines enabled
    for (Y = 0; Y != ZONES; Y++) {
        if (Y == ZONES - 1) dll[X++] = 0xcf; // DLI at the end of the playfield
        else dll[X++] = 0x4f;
        dlp = dls[Y];
        dll[X++] = dlp >> 8;
        dll[X++] = dlp;
    }
    // Bottom border
    dll[X++] = 0x00; dll[X++] = border_dl >> 8; dll[X++] = border_dl;
    // 10 blank lines at the bottom
    dll[X++] = 0x09; dll[X++] = blank_dl >> 8; dll[X++] = blank_dl;
    // Border display list: one line over the 24 columns + corner (U group: any page)
    lo = winblk;
    lo += WIN_HL_U_CORNER - COLS;
    border_dl[0] = lo;
    border_dl[1] = (PAL_LINES << 5) | ((-(COLS + 1)) & 31);
    border_dl[2] = winblk >> 8;
    border_dl[3] = PF_X;
    border_dl[4] = 0;
    border_dl[5] = 0;
    // Header display list: logo (5-byte header to set the 160A write mode), then 2 x 6 digits
    hdr_dl[0] = logo_gfx;
    hdr_dl[1] = 0x40;
    hdr_dl[2] = logo_gfx >> 8;
    hdr_dl[3] = (PAL_STYX << 5) | ((-12) & 31);
    hdr_dl[4] = 56;
    X = 5;
    for (Y = 0; Y != 12; Y++) {
        hdr_dl[X++] = digits_gfx;
        if (Y < 6) {
            hdr_dl[X++] = (PAL_PLAYER1 << 5) | 30;
        } else {
            hdr_dl[X++] = ((PAL_PLAYER1 + 1) << 5) | 30;
        }
        hdr_dl[X++] = digits_gfx >> 8;
        if (Y < 6) h = 4 + (Y << 3); else h = 108 - 48 + (Y << 3);
        hdr_dl[X++] = h;
    }
    hdr_dl[X++] = 0;
    hdr_dl[X] = 0;
}

// Updates the score digits in the header display list
void update_header()
{
    X = 5;
    for (Y = 0; Y != 12; Y++) {
        hdr_dl[X] = digits_gfx + (score[Y] << 1);
        X += 4;
    }
}

// Adds 10 points to player k
void score_add10()
{
    if (k) X = 10; else X = 4;
    do {
        score[X]++;
        if (score[X] != 10) return;
        score[X] = 0;
        X--;
    } while (X != 0xff && X != 5);
}

void main()
{
    *CTRL = 0x7f; // DMA off during initialization
    *BACKGRND = 0x00;
    // 160B image colors (sunset). Keep in sync with PALETTE in tools/gen_gfx.py
    *P0C1 = 0x50; *P0C2 = 0x52; *P0C3 = 0x62;
    *P1C1 = 0x42; *P1C2 = 0x44; *P1C3 = 0x46;
    *P2C1 = 0x26; *P2C2 = 0x28; *P2C3 = 0x2a;
    *P3C1 = 0x1a; *P3C2 = 0x1c; *P3C3 = 0x1e;
    // 160A colors
    *P4C1 = 0x0f; *P4C2 = 0x09; *P4C3 = 0x05; // Styx: white, light grey, dark grey
    *P5C1 = 0xde; *P5C2 = 0xda; *P5C3 = 0xd5; // Player 1 (green-yellow)
    *P6C1 = 0x9e; *P6C2 = 0x9a; *P6C3 = 0x95; // Player 2 (cyan)
    *P7C1 = 0x00; *P7C2 = 0x0f;               // Black hides, white lines
    *CTLSWA = 0;
    *CTLSWB = 0;

    rnd = 0x5a;
    end_flag = 0;

    // Clear all the tiles and the masks: the cc7800 bootstrap clears $1800-$1FFF
    // and $2200-$26FF only.
    for (i = 0; i != 16; i++) {
        tp = tile_rows[X = i];
        for (Y = 0; Y != 64; Y++) tp[Y] = 0;
    }
    for (X = 0; X != 12; X++) score[X] = 0;
    scoring = 0;
    for (X = 0; X != COLS; X++) {
        zmask8[X] = 0; zmask9[X] = 0; zmask10[X] = 0; zmask11[X] = 0;
    }

    // Initial claimed area: a few rectangles
    rx0 = 2; rx1 = 8; ry0 = 2; ry1 = 7; fill_rect();
    rx0 = 6; rx1 = 12; ry0 = 5; ry1 = 9; fill_rect();
    rx0 = 16; rx1 = 23; ry0 = 13; ry1 = 22; fill_rect();
    rx0 = 0; rx1 = 4; ry0 = 17; ry1 = 24; fill_rect();
    rx0 = 19; rx1 = 24; ry0 = 0; ry1 = 3; fill_rect();
    for (zz = 0; zz != ZONES; zz++) {
        X = zz;
        dirty[X] = 0;
        build_bg();
    }

    // Styx
    for (X = 0; X != NB_SEGS; X++) seg_nz[X] = 0;
    for (X = 0; X != 2 * ZONES; X++) sb_w[X] = 0;
    seg_head = 0;
    styx_phase = 0;
    sb_end[0] = 0; sb_end[1] = BUF_TILES;
    sdisp = 0;
    sax = 40; say = 80; sbx = 52; sby = 92;
    savx = 2; savy = 1; sbvx = -1; sbvy = 3;

    // Players
    pgx[0] = 8; pgy[0] = ROWS; pgx[1] = 16; pgy[1] = ROWS;
    pdraw[0] = 0; pdraw[1] = 0; pdelay[0] = 0; pdelay[1] = 0;

    build_dynamic();
    build_dll();

    // Wait for VBLANK before enabling DMA
    while (!(*MSTAT & 0x80));
    *DPPH = dll >> 8;
    *DPPL = dll;
    *CTRL = 0x40; // DMA on, 160A/B read mode

    do {
        // End of the playfield: ~70 lines until the first playfield zone starts again.
        // Display lists are changed here only.
        end_flag = 0;
        while (!end_flag);
        rebuild_dirty();
        build_dynamic();
        update_header();
        // Game logic. The Styx is drawn in the hidden tile buffer: it can run during the display
        players_update();
        styx_update();
        loop_cnt++;
    } while (1);
}
