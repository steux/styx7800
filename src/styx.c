/*
    Styx7800 - display prototype
    A Styx/Qix-like game for the Atari 7800, built with cc7800.

    Display principles (see README.md for the full explanation):

    - CTRL read mode is 160A/B. The background picture is a 160B image (12 colors)
      stored in ROM as 11 zones of 16 lines. The playfield is a grid of 39 columns
      (4 pixels) x 43 rows (4 lines). Each zone holds 4 rows ("quads") per column,
      so the claimed area of a zone is a 4-bit mask per column.
    - For each zone, a display list is built from ROM parts only:
        1. 160B image objects over every column that has at least one claimed quad
           (always the full 16 lines),
        2. 160A black "hide" windows over the unclaimed quads of these columns,
        3. 160A white vertical edges and horizontal lines on the borders.
      Windows are 160A objects pointing into a holey DMA block where each group
      of columns has only its bottom L lines set. Shifting the object's high
      address byte moves an L-line window anywhere in the zone: everything else is
      read from the DMA holes, i.e. transparent.
    - The Styx is drawn into RAM: the low 64 bytes of each of the 16 RAM pages
      ($18xx-$27xx) form 64 "tiles" of 4x16 pixels (160A), readable by Maria as a
      16-line zone graphic. 9 slots of 7 tiles each: a new segment is
      rasterized at each step in the slot that is not displayed, and 8 slots are
      displayed (2 white, 3 light grey, 3 dark grey).
*/

#include "prosystem.h"

unsigned char X, Y;

// ---------------------------------------------------------------------------
// RAM layout. cc7800 allocates ramchip variables in declaration order from
// $1800, then jumps to $2200 after $2040. Every page starts with 64 bytes of
// Styx tiles. Do not add ramchip variables elsewhere: it would shift the map.
// ---------------------------------------------------------------------------
#define DL_SIZE 176
// Page $18
ramchip char tiles18[64];
ramchip char dl0[DL_SIZE];
ramchip char bg_len[11];
ramchip char pad18[5];
// Page $19
ramchip char tiles19[64];
ramchip char dl1[DL_SIZE];
ramchip char dl_end[11];
ramchip char pad19[5];
// Page $1A
ramchip char tiles1a[64];
ramchip char dl2[DL_SIZE];
ramchip char dirty[11];
ramchip char pad1a[5];
// Page $1B
ramchip char tiles1b[64];
ramchip char dl3[DL_SIZE];
ramchip char slot_n[9];
ramchip char pad1b[7];
// Page $1C
ramchip char tiles1c[64];
ramchip char dl4[DL_SIZE];
ramchip char border_dl[10];
ramchip char pad1c[6];
// Page $1D
ramchip char tiles1d[64];
ramchip char dl5[DL_SIZE];
ramchip char misc1d[16];
// Page $1E
ramchip char tiles1e[64];
ramchip char dl6[DL_SIZE];
ramchip char misc1e[16];
// Page $1F
ramchip char tiles1f[64];
ramchip char dl7[DL_SIZE];
ramchip char misc1f[16];
// Page $20 (only $2000-$203F is free: $2040-$20FF is the zeropage shadow)
ramchip char tiles20[64];
// Page $21: $2100-$213F are tiles too, but not allocated by cc7800 (see TILES21)
// Page $22
ramchip char tiles22[64];
ramchip char dl8[DL_SIZE];
ramchip char misc22[16];
// Page $23
ramchip char tiles23[64];
ramchip char dl9[DL_SIZE];
ramchip char misc23[16];
// Page $24
ramchip char tiles24[64];
ramchip char dl10[DL_SIZE];
ramchip char misc24[16];
// Page $25
ramchip char tiles25[64];
ramchip char zmask0[39], zmask1[39], zmask2[39], zmask3[39];
ramchip char slot_zone[18];
ramchip char pad25[18];
// Page $26
ramchip char tiles26[64];
ramchip char zmask4[39], zmask5[39], zmask6[39], zmask7[39];
ramchip char slot_hpos[18];
ramchip char slot_w[18];
// Page $27
ramchip char tiles27[64];
ramchip char zmask8[39], zmask9[39], zmask10[39];
ramchip char dll[54];
ramchip char slot_col[18];
ramchip char pad27[3];

#include "styx_gfx.c"
#include "styx_tables.c"

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------
#define ZONES 11
#define COLS 39             // Playfield columns (cells of 8 pixels)
#define ROWS 43             // Playfield rows (cells of 4 lines)
#define GRID_W 39           // Grid lines are 0..39 horizontally
#define GRID_H 43           // and 0..43 vertically


// Palettes. The 160B image uses P0-P3 (12 colors). 160A objects:
// P4: C1 = white (Styx), C2/C3 = player 1 color (rubber band, cursor)
// P5: C1 = light grey (Styx), C2/C3 = player 2 color
// P6: C1 = dark grey (Styx)
// P7: C1 = black (hides), C2 = white (edges and lines)
#define PAL_IMAGE 0
#define PAL_PLAYER1 4
#define PAL_WHITE 4
#define PAL_LGREY 5
#define PAL_DGREY 6
#define PAL_LINES 7

// Header limits (4-byte headers can't encode a width of 32)
#define MAX_IMG_COLS 15
#define MAX_HIDE_COLS 31
#define MAX_HLINE_COLS 30
#define BG_LIMIT 92         // Max bytes used by the background part of a DL
#define DL_LIMIT (DL_SIZE - 6)

#define NB_SLOTS 9
#define SLOT_TILES 7
#define TILE_PAGE 0x18

const char *dls[ZONES] = {dl0, dl1, dl2, dl3, dl4, dl5, dl6, dl7, dl8, dl9, dl10};
const char *zmasks[ZONES] = {zmask0, zmask1, zmask2, zmask3, zmask4, zmask5, zmask6, zmask7, zmask8, zmask9, zmask10};
const char *bgzones[ZONES] = {bg_zone0, bg_zone1, bg_zone2, bg_zone3, bg_zone4, bg_zone5, bg_zone6, bg_zone7, bg_zone8, bg_zone9, bg_zone10};
// Valid quads per zone (the last zone has only 3 rows of cells: 43 = 10 * 4 + 3)
const char zvalid[ZONES] = {15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 7};
// Tile row pointers: row 0 (top line of a zone) is read from the last page
const char *tile_rows[16] = {0x2700, 0x2600, 0x2500, 0x2400, 0x2300, 0x2200, 0x2100, 0x2000, 0x1f00, 0x1e00, 0x1d00, 0x1c00, 0x1b00, 0x1a00, 0x1900, 0x1800};
const char slot_base[NB_SLOTS] = {0, 7, 14, 21, 28, 35, 42, 49, 56};
const char pixel_c1[4] = {0x40, 0x10, 0x04, 0x01}; // 160A pixel in color 1
const char quadbit[4] = {1, 2, 4, 8};
const char quadmask_upto[4] = {1, 3, 7, 15};   // quads 0..n
const char quadmask_below[4] = {0, 1, 3, 7};   // quads 0..n-1
// Shade of a segment, according to its age (0 = newest)
const char age_palette[8] = {PAL_WHITE << 5, PAL_WHITE << 5, PAL_LGREY << 5, PAL_LGREY << 5, PAL_LGREY << 5, PAL_DGREY << 5, PAL_DGREY << 5, PAL_DGREY << 5};
const char next_slot[NB_SLOTS] = {1, 2, 3, 4, 5, 6, 7, 8, 0};
const char prev_slot[NB_SLOTS] = {8, 0, 1, 2, 3, 4, 5, 6, 7};

// ---------------------------------------------------------------------------
// Zeropage variables
// ---------------------------------------------------------------------------
char *dlp, *mp, *pp, *tp, *gp;
char zz, dlx, c, m, n, start, i, j, k, h, w, lo, hi, pal, hpos, valid, wm;
char frame_cnt, loop_cnt, mid_flag, end_flag, dli_phase;
char rnd, hcorner;
char hmask[40];

// Styx
char styx_head;               // Slot of the newest segment
char sax, say, sbx, sby;      // Endpoints (x in 160 mode pixels, y in lines)
char savx, savy, sbvx, sbvy;  // Velocities (signed)
char nax, nay, nbx, nby;
char lx0, ly0, lx1, ly1, ldx, ldy, lsx, lerr, lbx, lbm, lrow, lpart, plot_mode, ok;
char pmin[2], pmax[2], w0, w1, nparts, lstepx;

// Players
char pgx[2], pgy[2], pax[2], pay[2], pdraw[2], pfire[2], pdelay[2];
char rx0, rx1, ry0, ry1;

// ---------------------------------------------------------------------------
// Display list interrupt: one at the end of zone 4 (middle of the playfield),
// one at the end of zone 10 (end of the playfield).
// ---------------------------------------------------------------------------
void interrupt dli()
{
    if (dli_phase) {
        end_flag = 1;
        dli_phase = 0;
        frame_cnt++;
    } else {
        mid_flag = 1;
        dli_phase = 1;
    }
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
// Display list emission helpers (dlp, dlx = current DL and write index)
// ---------------------------------------------------------------------------

// Emits a 160A object (lo, hi, w, pal, hpos), switching write mode if needed
void emit_160a()
{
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

// ---------------------------------------------------------------------------
// Background display list of zone zz (ROM objects only)
// ---------------------------------------------------------------------------
void build_bg()
{
    X = zz;
    dlp = dls[X];
    mp = zmasks[X];
    gp = bgzones[X];
    valid = zvalid[X];
    if (X) pp = zmasks[--X]; else pp = mp;
    dlx = 0;

    // 1. 160B image runs over columns with at least one claimed quad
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
            if (dlx < BG_LIMIT) {
                lo = gp;
                lo += start << 1;
                hi = gp >> 8;
                Y = dlx;
                if (wm != 1) {
                    dlp[Y++] = lo;
                    dlp[Y++] = 0xc0; // 5-byte header, write mode 1 (160B)
                    dlp[Y++] = hi;
                    dlp[Y++] = (PAL_IMAGE << 5) | ((-(n << 1)) & 31);
                    dlp[Y++] = start << 2;
                    wm = 1;
                } else {
                    dlp[Y++] = lo;
                    dlp[Y++] = (PAL_IMAGE << 5) | ((-(n << 1)) & 31);
                    dlp[Y++] = hi;
                    dlp[Y++] = start << 2;
                }
                dlx = Y;
            }
        } else c++;
    }
    if (wm == 0xff) wm = 1; // No image: the first 160A object needs a 5-byte header too

    // 2. Black hides over the unclaimed quads of image columns
    pal = PAL_LINES << 5;
    c = 0;
    while (c != COLS) {
        Y = c;
        m = mp[Y];
        X = m;
        if (hide_cnt[X]) {
            start = c;
            do {
                c++;
                Y++;
            } while (c != COLS && mp[Y] == m && c - start != MAX_HIDE_COLS);
            w = c - start;
            hpos = start << 2;
            j = m << 1;
            for (i = hide_cnt[X]; i != 0; i--) {
                X = j;
                if (dlx < BG_LIMIT) {
                    lo = winblk;
                    lo += hide_col[X];
                    hi = (winblk >> 8) + hide_delta[X];
                    emit_160a();
                }
                j++;
            }
        } else c++;
    }

    // 3. Vertical edges (grid lines 0..39)
    pal = PAL_LINES << 5;
    w = 1;
    for (c = 0; c != GRID_W + 1; c++) {
        Y = c;
        if (c == 0 || c == GRID_W) {
            m = valid;
        } else {
            m = mp[Y];
            Y--;
            m ^= mp[Y];
        }
        X = m;
        if (edge_cnt[X]) {
            hpos = c << 2;
            j = m << 1;
            for (i = edge_cnt[X]; i != 0; i--) {
                X = j;
                if (dlx < BG_LIMIT) {
                    lo = winblk;
                    lo += edge_col[X];
                    hi = (winblk >> 8) + edge_delta[X];
                    emit_160a();
                }
                j++;
            }
        }
    }

    // 4. Horizontal lines. hmask bit q = there's a line on top of quad q
    for (Y = 0; Y != COLS; Y++) {
        m = mp[Y] << 1;
        if (pp[Y] & 8) m |= 1;
        m ^= m >> 1;
        // The top and bottom borders (row lines 0 and 43) are drawn by their own 1-line zones
        if (zz == 0) m &= 0xfe;
        if (zz == ZONES - 1) m &= 7;
        hmask[Y] = m & 15;
    }
    for (k = 0; k != 4; k++) {
        X = k;
        h = quadbit[X];
        hi = (winblk >> 8) + hline_delta[X];
        hcorner = winblk;
        hcorner += hline_col[X];
        hcorner += HL_CORNER_OFFSET; // Corner byte of this line group
        c = 0;
        while (c != COLS) {
            X = c;
            if (hmask[X] & h) {
                start = c;
                do {
                    c++;
                    X++;
                } while (c != COLS && (hmask[X] & h) && c - start != MAX_HLINE_COLS);
                n = c - start;
                if (dlx < BG_LIMIT) {
                    lo = hcorner - n;
                    w = n + 1;
                    hpos = start << 2;
                    emit_160a();
                }
            } else c++;
        }
    }
    if (zz == ZONES - 1) {
        // The last zone is only 12 lines high: add 4 to all the high address
        // bytes, so that lines 0-11 read the same data as in a 16-line zone.
        Y = 0;
        while (Y < dlx) {
            Y++;
            if (dlp[Y] & 0x1f) {
                Y++;
                dlp[Y] = dlp[Y] + 4;
                Y += 2;
            } else {
                Y++;
                dlp[Y] = dlp[Y] + 4;
                Y += 3;
            }
        }
    }
    X = zz;
    bg_len[X] = dlx;
    Y = dlx;
    dlp[++Y] = 0; // Terminate (in case no dynamic part is added)
}

// ---------------------------------------------------------------------------
// Dynamic part of the display lists (Styx, cursors, rubber bands)
// ---------------------------------------------------------------------------

// Appends a 4-byte header object to zone X's DL (lo, hi, w, pal, hpos)
// 160A write mode is guaranteed since every background ends with 160A edges.
void dyn_emit()
{
    dlp = dls[X];
    Y = dl_end[X];
    if (X == ZONES - 1) hi += 4; // 12-line zone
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
    h = (pgy[X] << 2) + 9; // Top line of the sprite + 16
    hpos = (pgx[X] << 2) - 1;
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

// Rubber band rectangle of player k, for zone zz
void dyn_rubber()
{
    X = k;
    if (pgx[X] < pax[X]) { rx0 = pgx[X]; rx1 = pax[X]; } else { rx0 = pax[X]; rx1 = pgx[X]; }
    if (pgy[X] < pay[X]) { ry0 = pgy[X]; ry1 = pay[X]; } else { ry0 = pay[X]; ry1 = pgy[X]; }
    pal = (PAL_PLAYER1 + k) << 5;
    for (zz = 0; zz != ZONES; zz++) {
        h = zz << 2; // First row of the zone
        // Horizontal lines
        for (i = 0; i != 2; i++) {
            if (i) m = ry1; else m = ry0;
            if ((m >> 2) == zz) {
                X = m & 3;
                hi = (winblk >> 8) + hline_delta[X];
                hcorner = winblk;
                hcorner += hline_col[X];
                hcorner += HL_CORNER_OFFSET;
                start = rx0;
                n = rx1 - rx0;
                do {
                    if (n > MAX_HLINE_COLS) j = MAX_HLINE_COLS; else j = n;
                    lo = hcorner - j;
                    w = j + 1;
                    hpos = start << 2;
                    X = zz;
                    dyn_emit();
                    start += j;
                    n -= j;
                } while (n);
            }
        }
        // Vertical lines: rows ry0 .. ry1 - 1
        if (ry1 > h && ry0 < h + 4) {
            if (ry0 > h) j = ry0 - h; else j = 0;          // first quad
            if (ry1 < h + 4) n = ry1 - h - 1; else n = 3;  // last quad
            // Quad mask j..n -> edge window
            X = n;
            m = quadmask_upto[X];
            X = j;
            m &= ~quadmask_below[X];
            X = m << 1;
            lo = winblk;
            lo += edge_col[X];
            hi = (winblk >> 8) + edge_delta[X];
            w = 1;
            hpos = rx0 << 2;
            X = zz;
            dyn_emit();
            hpos = rx1 << 2;
            X = zz;
            dyn_emit();
        }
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
    // Styx: 8 newest slots, from the oldest (darkest) to the newest
    k = prev_slot[X = styx_head];
    for (i = 0; i != 7; i++) {
        k = prev_slot[X = k];
    }
    for (i = 7; i != 0xff; i--) {
        X = i;
        pal = age_palette[X];
        X = k;
        n = slot_n[X];
        j = k << 1;
        while (n) {
            X = j;
            lo = slot_col[X];
            w = slot_w[X];
            hpos = slot_hpos[X];
            hi = TILE_PAGE;
            X = slot_zone[X];
            dyn_emit();
            j++;
            n--;
        }
        k = next_slot[X = k];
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

// Fills cells [rx0, rx1[ x [ry0, ry1[ and marks the zones as dirty
void fill_rect()
{
    for (h = ry0; h != ry1; h++) {
        X = h >> 2;
        mp = zmasks[X];
        dirty[X] = 1;
        X = h & 3;
        m = quadbit[X];
        for (Y = rx0; Y != rx1; Y++) {
            mp[Y] |= m;
        }
    }
    X = ry1 >> 2;
    if (X < ZONES) dirty[X] = 1; // Bottom line of the rectangle
}

// Is cell (x in pixels, y in lines) claimed ? Returns in ok.
void cell_claimed()
{
    X = h >> 4;
    mp = zmasks[X];
    X = (h >> 2) & 3;
    Y = c >> 2;
    ok = mp[Y] & quadbit[X];
}

// Rebuilds one dirty zone between zones i and j (included), if any.
void rebuild_dirty()
{
    for (X = i; X != j; X++) {
        if (dirty[X]) {
            dirty[X] = 0;
            zz = X;
            build_bg();
            // Re-append the dynamic objects of this zone: simplest is to rebuild them all
            // (they are only rewritten in zones that are not being displayed)
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// Styx
// ---------------------------------------------------------------------------

// Line plotting / measurement in the slot k. Endpoints (lx0, ly0) -> (lx1, ly1),
// x in 160 mode pixels, ly0 <= ly1, ly1 - ly0 <= 16 (so at most 2 zones).
void line_plot()
{
    lrow = ly0 & 15;
    lpart = 0;
    X = lx0 & 3;
    lbm = pixel_c1[X];
    lbx = lx0 >> 2;
    if (lx1 >= lx0) {
        ldx = lx1 - lx0;
        lsx = 0;
    } else {
        ldx = lx0 - lx1;
        lsx = 1;
    }
    ldy = ly1 - ly0;
    if (plot_mode == 0) {
        pmin[0] = lbx; pmax[0] = lbx;
        pmin[1] = 0xff; pmax[1] = 0;
    } else {
        tp = tile_rows[X = lrow];
    }
    if (ldx >= ldy) {
        lerr = ldx >> 1;
        n = ldx + 1;
    } else {
        lerr = ldy >> 1;
        n = ldy + 1;
    }
    do {
        // Plot (lbx, lrow) of part lpart
        X = lpart;
        if (plot_mode == 0) {
            if (lbx < pmin[X]) pmin[X] = lbx;
            if (lbx >= pmax[X]) pmax[X] = lbx;
        } else {
            Y = lbx - pmin[X] + start;
            if (X) Y += w0;
            tp[Y] |= lbm;
        }
        // Step
        if (ldx >= ldy) {
            lstepx = 1;  // step x
            if (lerr < ldy) {
                lerr += ldx - ldy;
                h = 1;   // step y
            } else {
                lerr -= ldy;
                h = 0;
            }
        } else {
            h = 1;
            if (lerr < ldx) {
                lerr += ldy - ldx;
                lstepx = 1;
            } else {
                lerr -= ldx;
                lstepx = 0;
            }
        }
        if (lstepx) {
            if (lsx) {
                lbm <<= 2;
                if (!lbm) { lbm = 0x01; lbx--; }
            } else {
                lbm >>= 2;
                if (!lbm) { lbm = 0x40; lbx++; }
            }
        }
        if (h) {
            lrow++;
            if (lrow == 16) {
                lrow = 0;
                lpart = 1;
            }
            if (plot_mode) tp = tile_rows[X = lrow];
        }
        n--;
    } while (n);
}

// Moves one endpoint coordinate (value in nax, velocity in savx...) with bouncing.
void styx_move()
{
    // A
    nax = sax + savx;
    if (nax < 2 || nax > 153) { savx = -savx; nax = sax + savx; }
    nay = say + savy;
    if (nay < 2 || nay > 169) { savy = -savy; nay = say + savy; }
    // Bounce on the claimed area (unless already inside it, so that it can get out)
    c = sax; h = say; cell_claimed();
    if (!ok) {
        c = nax; h = nay; cell_claimed();
        if (ok) { savx = -savx; savy = -savy; nax = sax; nay = say; }
    }
    // B
    nbx = sbx + sbvx;
    if (nbx < 2 || nbx > 153) { sbvx = -sbvx; nbx = sbx + sbvx; }
    nby = sby + sbvy;
    if (nby < 2 || nby > 169) { sbvy = -sbvy; nby = sby + sbvy; }
    c = sbx; h = sby; cell_claimed();
    if (!ok) {
        c = nbx; h = nby; cell_claimed();
        if (ok) { sbvx = -sbvx; sbvy = -sbvy; nbx = sbx; nby = sby; }
    }
    // Random changes of velocity
    if ((random() & 15) == 0) {
        h = random();
        if (h & 1) savx = (h & 6) - 3; else savy = ((h >> 1) & 6) - 3;
    }
    if ((random() & 15) == 0) {
        h = random();
        if (h & 1) sbvx = (h & 6) - 3; else sbvy = ((h >> 1) & 6) - 3;
    }
    if (savx == 0) savx = 1;
    if (sbvx == 0) sbvx = -1;
}

void styx_step()
{
    styx_move();
    // Order endpoints by y
    if (nay <= nby) {
        lx0 = nax; ly0 = nay; lx1 = nbx; ly1 = nby;
    } else {
        lx0 = nbx; ly0 = nby; lx1 = nax; ly1 = nay;
    }
    ok = 0;
    if (ly1 - ly0 <= 16) {
        if (lx1 >= lx0) h = lx1 - lx0; else h = lx0 - lx1;
        if (h < 60) {
            plot_mode = 0;
            line_plot();
            w0 = pmax[0] - pmin[0] + 1;
            nparts = 1;
            w1 = 0;
            if (pmin[1] != 0xff) {
                nparts = 2;
                w1 = pmax[1] - pmin[1] + 1;
            }
            if (w0 + w1 <= SLOT_TILES) ok = 1;
        }
    }
    if (!ok) {
        // Too large for a slot: A stays, B comes closer to A
        if (sbx < sax) sbvx = 2; else sbvx = -2;
        if (sby < say) sbvy = 2; else sbvy = -2;
        sbx += sbvx;
        sby += sbvy;
        return;
    }
    sax = nax; say = nay; sbx = nbx; sby = nby;

    // Slot to recycle: the oldest one, not displayed
    k = next_slot[X = styx_head];
    X = k;
    start = slot_base[X];
    slot_n[X] = 0;
    // Clear its tiles
    for (i = 0; i != 16; i++) {
        tp = tile_rows[X = i];
        Y = start;
        for (j = SLOT_TILES; j != 0; j--) {
            tp[Y++] = 0;
        }
    }
    // Plot
    plot_mode = 1;
    line_plot();
    // Record the parts
    X = k << 1;
    slot_zone[X] = ly0 >> 4;
    slot_hpos[X] = pmin[0] << 2;
    slot_w[X] = w0;
    slot_col[X] = start;
    if (nparts == 2) {
        X++;
        slot_zone[X] = (ly0 >> 4) + 1;
        slot_hpos[X] = pmin[1] << 2;
        slot_w[X] = w1;
        slot_col[X] = start + w0;
    }
    X = k;
    slot_n[X] = nparts;
    styx_head = k;
}

// ---------------------------------------------------------------------------
// Players (minimal gameplay: draw rectangles with the joystick + button)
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
            pdelay[X] = 2;
            if ((h & 8) && pgx[X] != GRID_W) pgx[X]++;
            if ((h & 4) && pgx[X] != 0) pgx[X]--;
            if ((h & 2) && pgy[X] != GRID_H) pgy[X]++;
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
            if (rx0 != rx1 && ry0 != ry1) fill_rect();
        }
    }
}

// ---------------------------------------------------------------------------
// Initialization
// ---------------------------------------------------------------------------
void build_dll()
{
    X = 0;
    // 24 blank lines on top
    dll[X++] = 0x0f; dll[X++] = blank_dl >> 8; dll[X++] = blank_dl;
    dll[X++] = 0x07; dll[X++] = blank_dl >> 8; dll[X++] = blank_dl;
    // Top border: a 1-line zone
    dll[X++] = 0x00; dll[X++] = border_dl >> 8; dll[X++] = border_dl;
    // 10 playfield zones of 16 lines + 1 of 12 lines, holey DMA 16 lines enabled
    for (Y = 0; Y != ZONES; Y++) {
        if (Y == 4) dll[X++] = 0xcf;                // DLI at the end of zone 4
        else if (Y == ZONES - 1) dll[X++] = 0xcb;   // 12 lines, DLI at the end
        else dll[X++] = 0x4f;
        dlp = dls[Y];
        dll[X++] = dlp >> 8;
        dll[X++] = dlp;
    }
    // Bottom border: a 1-line zone (line 172 of the playfield)
    dll[X++] = 0x00; dll[X++] = border_dl >> 8; dll[X++] = border_dl;
    // 44 blank lines at the bottom (status zone to come)
    dll[X++] = 0x0f; dll[X++] = blank_dl >> 8; dll[X++] = blank_dl;
    dll[X++] = 0x0f; dll[X++] = blank_dl >> 8; dll[X++] = blank_dl;
    dll[X++] = 0x0b; dll[X++] = blank_dl >> 8; dll[X++] = blank_dl;
    // Bottom border display list: 2 objects over the 39 columns + corner
    hi = winblk >> 8;           // U group, any page shows the line
    lo = winblk;
    lo += hline_col[0] + 1;     // 31 bytes of $FF
    border_dl[0] = lo;
    border_dl[1] = (PAL_LINES << 5) | ((-31) & 31);
    border_dl[2] = hi;
    border_dl[3] = 0;
    lo = winblk;
    lo += hline_col[0] + 24;    // 8 bytes of $FF + corner
    border_dl[4] = lo;
    border_dl[5] = (PAL_LINES << 5) | ((-9) & 31);
    border_dl[6] = hi;
    border_dl[7] = 31 << 2;
    border_dl[8] = 0;
    border_dl[9] = 0;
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
    *P4C1 = 0x0f; *P4C2 = 0xda; *P4C3 = 0xde; // Styx white, player 1 (green-yellow)
    *P5C1 = 0x09; *P5C2 = 0x96; *P5C3 = 0x9a; // Styx light grey, player 2 (cyan)
    *P6C1 = 0x05;                             // Styx dark grey
    *P7C1 = 0x00; *P7C2 = 0x0f;               // Black hides, white lines
    *CTLSWA = 0;
    *CTLSWB = 0;

    rnd = 0x5a;
    dli_phase = 0;
    mid_flag = 0;
    end_flag = 0;

    // Clear all the tiles and page $27: the cc7800 bootstrap clears $1800-$1FFF
    // and $2200-$26FF only.
    for (i = 0; i != 16; i++) {
        tp = tile_rows[X = i];
        for (Y = 0; Y != 64; Y++) tp[Y] = 0;
    }
    for (X = 0; X != COLS; X++) {
        zmask8[X] = 0;
        zmask9[X] = 0;
        zmask10[X] = 0;
    }

    // Initial claimed area: a few rectangles
    rx0 = 3; rx1 = 12; ry0 = 3; ry1 = 13; fill_rect();
    rx0 = 9; rx1 = 20; ry0 = 10; ry1 = 17; fill_rect();
    rx0 = 26; rx1 = 37; ry0 = 25; ry1 = 41; fill_rect();
    rx0 = 0; rx1 = 6; ry0 = 30; ry1 = 43; fill_rect();
    rx0 = 30; rx1 = 39; ry0 = 0; ry1 = 6; fill_rect();
    for (zz = 0; zz != ZONES; zz++) {
        X = zz;
        dirty[X] = 0;
        build_bg();
    }

    // Styx
    for (X = 0; X != NB_SLOTS; X++) slot_n[X] = 0;
    styx_head = 0;
    sax = 70; say = 80; sbx = 80; sby = 88;
    savx = 2; savy = 1; sbvx = -1; sbvy = 2;

    // Players
    pgx[0] = 13; pgy[0] = 43; pgx[1] = 26; pgy[1] = 43;
    pdraw[0] = 0; pdraw[1] = 0; pdelay[0] = 0; pdelay[1] = 0;

    build_dynamic();
    build_dll();

    // Wait for VBLANK before enabling DMA, so that the first DLI is the mid one
    while (!(*MSTAT & 0x80));
    *DPPH = dll >> 8;
    *DPPL = dll;
    *CTRL = 0x40; // DMA on, 160A/B read mode

    do {
        // Middle of the screen: zones 0-4 have been displayed
        mid_flag = 0;
        while (!mid_flag);
        i = 0; j = 5;
        rebuild_dirty();

        // End of the playfield: ~88 lines without DMA until zone 0 starts again
        end_flag = 0;
        while (!end_flag);
        i = 5; j = ZONES;
        rebuild_dirty();
        build_dynamic();
        // Game logic. The new Styx segment is drawn in a slot that is not displayed
        players_update();
        styx_step();
        loop_cnt++;
    } while (1);
}
