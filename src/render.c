/*
 * render.c - the VDP's picture, one line at a time (milestone 4).
 *
 * vdp_line() calls vdp_render_line() for every active line before the line's HINT, so
 * what an HINT handler changes (palette, scroll) shows from the next line on, in the
 * engine and in the oracle alike. Mode 5 only: planes A and B (full / cell / line
 * horizontal scroll, full / two-cell vertical scroll), the window, sprites (the link
 * list, the per-line sprite and dot limits, masking by X = 0), the three priority
 * levels, the backdrop, the left-column blank. Not yet: shadow / highlight, interlace,
 * mode 4, the partial first column of two-cell vertical scroll.
 * Art packs (pack.c, a mod): tiles drawn with a replacement image or an alpha, blended over
 * the layers below; with no pack the composition is the VDP's.
 * Pixels are 0xFFRRGGBB; colours are CRAM's 3 bits per channel scaled to 8 bits.
 */
#include <stdlib.h>
#include <string.h>

#include "internal.h"

#define V (NMD.vdp)

uint32_t nmd_fb[NMD_FB_WIDTH * NMD_FB_HEIGHT];

static uint32_t rgb(uint16_t c)
{
    static const uint8_t level[8] = { 0, 36, 73, 109, 146, 182, 219, 255 };
    return 0xFF000000u | (uint32_t)level[(c >> 1) & 7] << 16 | (uint32_t)level[(c >> 5) & 7] << 8 |
           level[(c >> 9) & 7];
}

static bool h40(void) { return (V.reg[12] & 0x81) != 0; }
unsigned vdp_width(void)
{
    if (!h40()) return 256;
    unsigned w = NMD.cfg.width;
    return w > 320 && w <= NMD_WIDTH_MAX ? w & ~15u : 320;
}

/* A wide picture: the 320-pixel view sits in its middle, (width - 320) / 2 from the left. */
static unsigned wide_off(unsigned width) { return width > 320 ? (width - 320) / 2 : 0; }

/* A sprite's X: 9 bits, as the VDP; and bit 9 in a picture so wide that its right side is
 * past X 511 (nmd_config.width), where the 9 bits alone would mean the left of the picture. */
static unsigned sprite_x(const uint8_t *e, unsigned width)
{
    return (unsigned)(e[6] << 8 | e[7]) & (128 + 320 + wide_off(width) > 512 ? 0x3FFu : 0x1FFu);
}

/* One layer's pixel: palette index (0-63, 0 in a line = transparent) and priority; with an
 * art pack also its transparency (255 - alpha; 0 = opaque) and a replacement colour
 * (0xFFRRGGBB; 0 = CRAM's colour of col). */
typedef struct { uint8_t col, pri, tr, fx; uint32_t argb; uint8_t id; } px;   /* fx: an hblend tile */
static int smoothing;                                   /* nmd_set_smoothing: 0 off, 1 soft edges, 2-4 EPX, 5-7 xBR, 8 soft edges (xBR) */
/* id: the element the pixel is from (smoothing, below): 1 plane B, 2 plane A, 3 the window,
 * 4 + n the sprite table's entry n. */

/* A tile pixel through the art pack's entry (pack.c): row / col of the stored tile. */
/* A plane cell's place, for a pattern's variants (pack.c hashes it). */
static unsigned cell_place(unsigned cx, unsigned cy, unsigned which) { return (cx & 0xFF) | (cy & 0xFF) << 8 | which << 16; }

/* A pixel of this line came through the art pack (pack_pixel): the line is composed with
 * blending; a line without one takes the plain path (the same picture, much cheaper), so a
 * pack whose tiles are not on screen costs nothing. */
static bool line_packed;

static px pack_pixel(const pack_entry *e, uint8_t pal, uint8_t p, uint8_t pri, unsigned row, unsigned col,
                     unsigned layer, unsigned place, int ax, int ay)   /* place: cell_place; (ax, ay): plane pixel or -1 */
{
    px r = { 0, pri, 0, (uint8_t)((pack_entry_hblend(e) & layer) != 0), 0, 0 };
    line_packed = true;
    unsigned alpha;
    if (pack_entry_has_image(e)) {
        alpha = pack_entry_alpha(e, 0);
        uint32_t img = pack_entry_pixel(e, row, col);
        alpha = alpha * (img >> 24) / 255;
        r.argb = img | 0xFF000000u;
        if (alpha) r.col = p ? (uint8_t)(pal + p) : (uint8_t)(pal + 1);   /* drawn, even on index 0 */
    } else {
        p = (uint8_t)pack_entry_index(e, p, row, col, place, ax, ay);   /* a replacement pattern's, if any */
        alpha = pack_entry_alpha(e, p);
        if (p && alpha) r.col = (uint8_t)(pal + p);
        uint32_t s = alpha == 255 && r.col ? 0 : pack_entry_streak(e, place, ax, ay);   /* not over opaque pixels */
        if (s >> 24) {                                  /* a drop over it */
            unsigned sa = s >> 24;
            uint32_t c = 0xFF000000u | (s & 0xFFFFFFu);      /* nothing under it: the drop's colour */
            if (r.col) {                                /* over the tile's pixel: blended */
                uint32_t under = rgb(V.cram[r.col]);
                c = 0xFF000000u;
                for (int sh = 0; sh < 24; sh += 8)
                    c |= (uint32_t)((((s >> sh) & 0xFF) * sa + ((under >> sh) & 0xFF) * (255 - sa) + 127) / 255) << sh;
            }
            if (!r.col) r.col = (uint8_t)(pal + 1);
            r.argb = c;
            if (sa > alpha) alpha = sa;
        }
    }
    r.tr = (uint8_t)(255 - alpha);
    return r;
}

/*
 * Interlace mode 2 (register 12 bits 1-2 = 11: Sonic 2's two-player screens): 448 lines a
 * frame in two fields, cells 8x16, a pattern 64 bytes (tile n at n * 64), vertical scroll in
 * those lines, sprites' Y 10 bits from 256 and their cells 16 lines tall. The picture is the
 * even field: line L of the output is line 2L (half the vertical detail, no flicker); with
 * nmd_set_interlace, both: each line drawn twice, the odd field's into fb_odd, joined by
 * finish(). Art packs (keyed on 32-byte patterns) are not applied in this mode.
 */
static unsigned field;                                  /* the one being drawn: 0 even, 1 odd */
static int interlace;                                   /* nmd_set_interlace */
static unsigned interlace_lines;
static bool il_line[NMD_FB_HEIGHT];                     /* drawn in both fields */
static uint32_t fb_odd[NMD_FB_WIDTH * NMD_FB_HEIGHT];
static bool im2(void) { return (V.reg[12] & 6) == 6; }

static uint8_t pattern_pixel_im2(unsigned tile, unsigned row, unsigned col)
{
    uint8_t b = V.vram[(tile * 64 + row * 4 + (col >> 1)) & 0xFFFF];
    return (col & 1) ? (b & 0x0F) : (b >> 4);
}

static uint8_t pattern_pixel(unsigned tile, unsigned row, unsigned col)
{
    uint8_t b = V.vram[(tile * 32 + row * 4 + (col >> 1)) & 0xFFFF];
    return (col & 1) ? (b & 0x0F) : (b >> 4);
}

/* The pixel of a name-table entry at (x, y) inside its cell. */
static px cell_pixel(uint16_t name, unsigned x, unsigned y)
{
    unsigned row = (name & 0x1000) ? 7 - (y & 7) : (y & 7);
    unsigned col = (name & 0x0800) ? 7 - (x & 7) : (x & 7);
    uint8_t p = pattern_pixel(name & 0x7FF, row, col);
    if (nmd_pack_active()) {
        const pack_entry *e = pack_lookup(name & 0x7FF, (name >> 13) & 3, (name >> 11) & 3);
        if (e) return pack_pixel(e, (uint8_t)(((name >> 13) & 3) * 16), p, (uint8_t)(name >> 15), row, col, NMD_PACK_WINDOW, 0, -1, -1);
    }
    px r = { (uint8_t)(p ? ((name >> 13) & 3) * 16 + p : 0), (uint8_t)(name >> 15), 0, 0, 0, 0 };
    return r;
}

static const unsigned plane_cells[4] = { 32, 64, 32, 128 };   /* size code 2 is invalid */

/* Plane A (which = 0) or B (1) on this line. */
static void draw_plane(unsigned line, int which, px *out, unsigned width)
{
    unsigned base = which == 0 ? (V.reg[2] & 0x38u) << 10 : (V.reg[4] & 0x07u) << 13;
    unsigned w = plane_cells[V.reg[16] & 3], h = plane_cells[(V.reg[16] >> 4) & 3];
    unsigned hs_base = (V.reg[13] & 0x3Fu) << 10, hs_line;
    switch (V.reg[11] & 3) {
    case 0:  hs_line = 0; break;                        /* whole screen */
    case 1:  hs_line = line & 7; break;                 /* (invalid: the first 8 lines repeat) */
    case 2:  hs_line = line & ~7u; break;               /* per cell */
    default: hs_line = line; break;                     /* per line */
    }
    unsigned hs = be16(V.vram + ((hs_base + hs_line * 4 + (unsigned)which * 2) & 0xFFFF)) & 0x3FF;
    bool cols = (V.reg[11] & 4) != 0;                   /* two-cell vertical scroll */
    bool il = im2();                                    /* cells 8x16, lines doubled */
    unsigned csh = il ? 4 : 3, cmask = il ? 15 : 7, vmask = il ? 0x7FF : 0x3FF;
    unsigned vline = il ? line * 2 + field : line;
    unsigned wmask = w * 8 - 1, hmask = (h * 8 << (il ? 1 : 0)) - 1, vs = V.vsram[which] & vmask;
    unsigned off = wide_off(width);
    bool pack = nmd_pack_active() && !il;
    if (pack) pack_set_plane_height((unsigned)which, h * 8);
    for (unsigned x = 0; x < width;) {
        if (cols) {                                     /* past the 20 columns: the nearest one */
            int c = ((int)x - (int)off) >> 4;
            vs = V.vsram[((c < 0 ? 0 : c > 19 ? 19 : c) * 2 + which) % 40] & vmask;
        }
        unsigned pxl = (x - off - hs) & wmask, pyl = (vline + vs) & hmask;
        uint16_t name = be16(V.vram + ((base + ((pyl >> csh) * w + (pxl >> 3)) * 2) & 0xFFFF));
        unsigned row = (name & 0x1000) ? cmask - (pyl & cmask) : (pyl & cmask);
        const uint8_t *pat = V.vram + ((il ? (name & 0x3FFu) * 64 + row * 4 : (name & 0x7FFu) * 32 + row * 4) & 0xFFFF);
        uint8_t pal = (uint8_t)(((name >> 13) & 3) * 16), pri = (uint8_t)(name >> 15);
        const pack_entry *e = pack ? pack_lookup(name & 0x7FF, (name >> 13) & 3, (name >> 11) & 3) : NULL;
        /* the rest of this cell (and of a two-cell column) */
        unsigned n = 8 - (pxl & 7);
        if (cols && (((x - off) & ~15u) + 16 - (x - off)) < n) n = ((x - off) & ~15u) + 16 - (x - off);
        for (unsigned k = 0; k < n && x < width; k++, x++) {
            unsigned c = (pxl + k) & 7;
            if (name & 0x0800) c = 7 - c;
            uint8_t b = pat[c >> 1], p = (c & 1) ? (b & 0x0F) : (b >> 4);
            if (e) { out[x] = pack_pixel(e, pal, p, pri, row, c, which ? NMD_PACK_PLANE_B : NMD_PACK_PLANE_A,
                                       cell_place(pxl >> 3, pyl >> 3, (unsigned)which),
                                       (int)((pxl + k) & wmask), (int)pyl);
                     out[x].id = (uint8_t)(which ? 1 : 2); continue; }
            out[x].col = p ? (uint8_t)(pal + p) : 0;
            out[x].pri = pri;
            out[x].tr = 0;
            out[x].fx = 0;
            out[x].argb = 0;
            out[x].id = (uint8_t)(which ? 1 : 2);
        }
    }
}

/* The window replaces plane A where it is active (fixed, no scrolling). */
static void draw_window(unsigned line, px *a, unsigned width)
{
    bool wide = h40();
    unsigned base = (V.reg[3] & (wide ? 0x3Cu : 0x3Eu)) << 10, w = wide ? 64 : 32;
    unsigned hp = (V.reg[17] & 0x1Fu) * 16, vp = (V.reg[18] & 0x1Fu) * 8;
    bool right = (V.reg[17] & 0x80) != 0, down = (V.reg[18] & 0x80) != 0;
    bool row_in = down ? line >= vp : line < vp;
    unsigned off = wide_off(width);
    for (unsigned x = off; x < off + (width > 320 ? 320 : width); x++) {   /* the 320 view only */
        unsigned wx = x - off;
        bool col_in = right ? wx >= hp : wx < hp;
        if (!row_in && !col_in) continue;
        if (im2()) {                                    /* 8x16 cells */
            unsigned vl = line * 2 + field;
            uint16_t name = be16(V.vram + ((base + ((vl >> 4) * w + (wx >> 3)) * 2) & 0xFFFF));
            unsigned row = (name & 0x1000) ? 15 - (vl & 15) : (vl & 15);
            unsigned col = (name & 0x0800) ? 7 - (wx & 7) : (wx & 7);
            uint8_t p = pattern_pixel_im2(name & 0x3FF, row, col);
            px r = { (uint8_t)(p ? ((name >> 13) & 3) * 16 + p : 0), (uint8_t)(name >> 15), 0, 0, 0, 0 };
            r.id = 3;
            a[x] = r;
            continue;
        }
        uint16_t name = be16(V.vram + ((base + ((line >> 3) * w + (wx >> 3)) * 2) & 0xFFFF));
        a[x] = cell_pixel(name, wx, line);
        a[x].id = 3;
    }
}

/* under (with an art pack, else NULL): for each pixel, the first sprite pixel below a
 * translucent one there (the VDP keeps only the first sprite's pixel; a see-through sprite
 * shows the sprite behind it), if that one is opaque: two translucent ones (an object's
 * pieces overlapping) would blend twice, a seam (the shield's middle column). */
/*
 * Overlay tiles (nmd_set_overlay_tiles): the game's tile ranges whose sprites are drawn over
 * the host's menu (a game's HUD). Each line marks the pixels such a sprite gives the top
 * sprite layer (ov_mask); nmd_overlay_mask returns them.
 */
static uint16_t ov_range[8][2];
static int ov_ranges;
static uint8_t ov_mask[NMD_FB_HEIGHT][NMD_FB_WIDTH];
void nmd_set_overlay_tiles(const uint16_t (*ranges)[2], int n)
{
    ov_ranges = n < 0 ? 0 : n > 8 ? 8 : n;
    for (int i = 0; i < ov_ranges; i++) { ov_range[i][0] = ranges[i][0]; ov_range[i][1] = ranges[i][1]; }
}
const uint8_t *nmd_overlay_mask(void) { return ov_ranges ? &ov_mask[0][0] : NULL; }
static bool ov_hidden;                                  /* nmd_set_overlay_hidden */
void nmd_set_overlay_hidden(bool hidden) { ov_hidden = hidden; }
static bool ov_tile(unsigned tile)
{
    for (int i = 0; i < ov_ranges; i++) if (tile >= ov_range[i][0] && tile <= ov_range[i][1]) return true;
    return false;
}
static uint16_t st_range[8][2];                         /* nmd_set_status_tiles */
static int st_ranges;
static bool st_hidden;
void nmd_set_status_tiles(const uint16_t (*ranges)[2], int n)
{
    st_ranges = n < 0 ? 0 : n > 8 ? 8 : n;
    for (int i = 0; i < st_ranges; i++) { st_range[i][0] = ranges[i][0]; st_range[i][1] = ranges[i][1]; }
}
void nmd_set_status_hidden(bool hidden) { st_hidden = hidden; }
static bool st_tile(unsigned tile)
{
    for (int i = 0; i < st_ranges; i++) if (tile >= st_range[i][0] && tile <= st_range[i][1]) return true;
    return false;
}

/* ---- Sprites that stay behind a wall (nmd_set_sprites_behind; not state) ------------------ */
#define BEHIND_REACH 40                                 /* lines above and below the centre */
#define BEHIND_SIDES 64                                 /* columns: a wall's edge at the effect's still has its width */
static struct { int range[NMD_BEHIND_RANGES][2], n, x, y, top, bottom; } behind;
static int16_t behind_from[2 * BEHIND_SIDES], behind_to[2 * BEHIND_SIDES];     /* the lines shown, by column */
static bool behind_ready;                               /* made for this frame */
void nmd_set_sprites_behind(const int (*ranges)[2], int n, int x, int y, int top, int bottom)
{
    behind.n = n < 0 ? 0 : n > NMD_BEHIND_RANGES ? NMD_BEHIND_RANGES : n;
    for (int i = 0; i < behind.n; i++) { behind.range[i][0] = ranges[i][0]; behind.range[i][1] = ranges[i][1]; }
    behind.x = x; behind.y = y;
    behind.top = top; behind.bottom = bottom;
}
static void behind_find(unsigned width)
{
    static bool front[2 * BEHIND_SIDES][2 * BEHIND_REACH];     /* column, line */
    static px a[NMD_FB_WIDTH];
    int left = behind.x + (int)wide_off(width) - BEHIND_SIDES, over = behind.y - BEHIND_REACH;
    bool packed = line_packed;                          /* draw_plane's mark is the line's being drawn */
    behind_ready = true;
    for (int j = 0; j < 2 * BEHIND_REACH; j++) {
        int y = over + j;
        bool in = y >= 0 && y < (int)vdp_active_lines();
        if (in) draw_plane((unsigned)y, 0, a, width);
        for (int i = 0; i < 2 * BEHIND_SIDES; i++) {
            int x = left + i;
            front[i][j] = in && x >= 0 && x < (int)width && a[x].col && a[x].pri && !a[x].tr;
        }
    }
    line_packed = packed;
    for (int i = 0; i < 2 * BEHIND_SIDES; i++) {
        behind_from[i] = -32768;
        behind_to[i] = 32767;
        for (int side = 0; side < 2; side++) {          /* down from the centre, then up */
            int step = side ? -1 : 1, end = ((side ? behind.top : behind.bottom) - behind.y) * step;
            for (int d = 0; d < BEHIND_REACH - 1;) {
                int run = 0;
                while (d + run < BEHIND_REACH - 1 && front[i][BEHIND_REACH + (d + run) * step]) run++;
                if (run >= NMD_BEHIND_MIN && d + run > end) {
                    if (side) behind_from[i] = (int16_t)(behind.y - d - run + 1);
                    else      behind_to[i] = (int16_t)(behind.y + d + run - 1);
                    break;
                }
                d += run + 1;
            }
        }
    }
    for (int side = 0; side < 2; side++) {              /* a wall, or something narrow? */
        int16_t *cut = side ? behind_from : behind_to, none = side ? -32768 : 32767;
        for (int i = 0; i < 2 * BEHIND_SIDES;) {
            int n = 0;
            while (i + n < 2 * BEHIND_SIDES && cut[i + n] != none) n++;
            for (int k = 0; k < n && n < NMD_BEHIND_WIDE; k++) cut[i + k] = none;
            i += n + 1;
        }
    }
}
/* Whether the pixel at x (the picture's) of `line` is past the wall */
static bool behind_hides(unsigned line, int x, unsigned width)
{
    if (!behind_ready) behind_find(width);
    int i = x - (behind.x + (int)wide_off(width) - BEHIND_SIDES);
    return i >= 0 && i < 2 * BEHIND_SIDES && ((int)line < behind_from[i] || (int)line > behind_to[i]);
}

static void draw_sprites(unsigned line, px *out, px *under, unsigned width)
{
    if (ov_ranges && line < NMD_FB_HEIGHT) memset(ov_mask[line], 0, NMD_FB_WIDTH);
    bool wide = h40();
    unsigned sat = (V.reg[5] & (wide ? 0x7Eu : 0x7Fu)) << 9;
    /* The per-line limits are the VDP's (20 sprites and 320 dots in H40), in a wide picture
     * too: games rely on them (Sonic 1's title fills a line's dots with off-screen sprites so
     * that Sonic's lower part is not drawn). Only sprites wholly in the wide picture's sides
     * do not count: ones the game would have culled; off-picture ones count as off-screen
     * ones do on the VDP. */
    unsigned max_total = wide ? 80 : 64, max_line = wide ? 20 : 16, max_dots = wide ? 320 : 256;
    bool view_full = false;                             /* the line's limits reached */
    int off = (int)wide_off(width);                     /* a wide picture: the view's offset */
    unsigned index = 0, on_line = 0, dots = 0;
    bool il = im2();                                    /* interlace mode 2: one field */
    unsigned vline = il ? line * 2 + field : line, ch = il ? 16 : 8;
    bool nonzero_x = false, masked = false, pack = nmd_pack_active() && !il;
    memset(out, 0, width * sizeof *out);
    /* Smoothing's elements: an object's pieces are consecutive in the link order and touch or
     * overlap, with the same palette line; such a run is one element (its seams not
     * outlines). group[entry] = the element's first entry. */
    static uint8_t group[128];
    if (smoothing) {
        unsigned gi = 0, prev = 0;
        int px0 = 0, py0 = 0, px1 = -1, py1 = -1, ppal = -1;
        for (unsigned k = 0; k < max_total; k++) {
            const uint8_t *e = V.vram + ((sat + gi * 8) & 0xFFFF);
            int ex = (int)sprite_x(e, width), ey = (int)(be16(e) & 0x3FF);
            int ew = (((e[2] >> 2) & 3) + 1) * 8, eh = ((e[2] & 3) + 1) * (il ? 16 : 8), pal = (e[4] >> 5) & 3;
            bool touch = k && pal == ppal && ex <= px1 + 1 && ex + ew >= px0 - 1 && ey <= py1 + 1 && ey + eh >= py0 - 1;
            group[gi & 127] = touch ? group[prev & 127] : (uint8_t)gi;
            if (touch) {                                /* the run's box grows */
                if (ex < px0) px0 = ex;
                if (ey < py0) py0 = ey;
                if (ex + ew - 1 > px1) px1 = ex + ew - 1;
                if (ey + eh - 1 > py1) py1 = ey + eh - 1;
            } else { px0 = ex; py0 = ey; px1 = ex + ew - 1; py1 = ey + eh - 1; }
            ppal = pal; prev = gi;
            unsigned nl = e[3] & 0x7F;
            if (!nl || nl >= max_total) break;
            gi = nl;
        }
    }
    if (under) memset(under, 0, width * sizeof *under);
    for (unsigned n = 0; n < max_total; n++) {
        const uint8_t *e = V.vram + ((sat + index * 8) & 0xFFFF);
        int y = il ? (int)(be16(e) & 0x3FF) - 256 : (int)(be16(e) & 0x3FF) - 128;
        unsigned hcells = ((e[2] >> 2) & 3) + 1, vcells = (e[2] & 3) + 1;
        unsigned link = e[3] & 0x7F;
        uint16_t name = be16(e + 4);
        unsigned xraw = sprite_x(e, width);
        int vx = (int)xraw - 128;                       /* in the 320 view's coordinates */
        int sw = (int)hcells * 8, side = off;
        bool in_side = (vx + sw > -side && vx + sw <= 0) || (vx >= 320 && vx < 320 + side);
        bool counts = width <= 320 || xraw == 0 || !in_side;   /* X = 0: a mask */
        if ((int)vline >= y && (int)vline < y + (int)(vcells * ch) && !(counts && view_full)) {
            if (counts && ++on_line > max_line) {       /* sprite overflow */
                view_full = true;
                goto next;
            }
            if (xraw == 0 && nonzero_x) masked = true;  /* X = 0 masks the rest of the line */
            if (xraw != 0) nonzero_x = true;
            unsigned sy = vline - (unsigned)y;
            unsigned row = (name & 0x1000) ? vcells * ch - 1 - sy : sy;
            bool walled = false;
            for (int i = 0; i < behind.n && !il; i++)
                walled |= (int)index >= behind.range[i][0] && (int)index < behind.range[i][0] + behind.range[i][1];
            for (unsigned sx = 0; sx < hcells * 8; sx++) {
                if (counts) {
                    if (dots >= max_dots) { view_full = true; break; }   /* dot overflow */
                    dots++;
                }
                if (masked) continue;
                int x = (int)xraw - 128 + (int)sx + off;
                if (x < 0 || x >= (int)width) continue;
                if (walled && behind_hides(line, x, width)) continue;
                px *dst = &out[x];
                if (dst->col) {                         /* taken: below a translucent one only */
                    if (!under || !dst->tr || under[x].col) continue;
                    dst = &under[x];
                }
                unsigned col = (name & 0x0800) ? hcells * 8 - 1 - sx : sx;
                unsigned tile = il ? (name & 0x3FF) + (col >> 3) * vcells + (row >> 4)
                                   : (name & 0x7FF) + (col >> 3) * vcells + (row >> 3);
                if (ov_hidden && ov_ranges && ov_tile(tile)) continue;   /* the HUD left out (the menu) */
                if (st_hidden && st_ranges && st_tile(tile)) continue;   /* the status left out (the bar) */
                uint8_t p = il ? pattern_pixel_im2(tile, row & 15, col & 7) : pattern_pixel(tile, row & 7, col & 7);
                const pack_entry *pe = pack ? pack_lookup(tile, (name >> 13) & 3, (name >> 11) & 3) : NULL;
                if (pe) {
                    px q = pack_pixel(pe, (uint8_t)(((name >> 13) & 3) * 16), p, (uint8_t)(name >> 15), row & 7, col & 7, NMD_PACK_SPRITES, 0, -1, -1);
                    /* nothing drawn: the slot stays free; translucent behind translucent (an
                     * object's own pieces overlapping): the first only, as the VDP */
                    q.id = (uint8_t)(4 + (smoothing ? group[index & 127] : index));
                    if (q.col && !(dst != &out[x] && q.tr)) {
                        *dst = q;
                        if (ov_ranges && dst == &out[x] && line < NMD_FB_HEIGHT) ov_mask[line][x] = ov_tile(tile);
                    }
                } else if (p) {
                    dst->col = (uint8_t)(((name >> 13) & 3) * 16 + p);
                    dst->pri = (uint8_t)(name >> 15);
                    dst->tr = 0;
                    dst->fx = 0;
                    dst->argb = 0;
                    dst->id = (uint8_t)(4 + (smoothing ? group[index & 127] : index));
                    if (ov_ranges && dst == &out[x] && line < NMD_FB_HEIGHT) ov_mask[line][x] = ov_tile(tile);
                }
            }
        }
    next:
        if (link == 0 || link >= max_total) break;
        index = link;
    }
}

/* With an art pack: the layers in the VDP's priority order, each not opaque one blended
 * over what is below it (the next layers, then the backdrop). */
static uint32_t blend(uint32_t over, uint32_t under, unsigned alpha)
{
    uint32_t r = 0xFF000000u;
    for (int sh = 0; sh < 24; sh += 8) {
        unsigned o = (over >> sh) & 0xFF, u = (under >> sh) & 0xFF;
        r |= (uint32_t)((o * alpha + u * (255 - alpha) + 127) / 255) << sh;
    }
    return r;
}
/* Returns whether a pixel was blended across columns (hblend): the line then differs from
 * its layers composed pixel by pixel. */
static bool compose_blended(uint32_t *row, unsigned width, const px *a, const px *b, const px *s,
                            const px *s2, uint32_t backdrop, uint8_t *fx_out)
{
    static bool soft[NMD_FB_WIDTH];
    bool any_soft = false;
    for (unsigned x = 0; x < width; x++) {
        const px *order[8] = { &s[x], &s2[x], &a[x], &b[x], &s[x], &s2[x], &a[x], &b[x] }, *l[4];
        unsigned n = 0;
        bool fx = false, seen_top = false;
        for (int i = 0; i < 8 && n < 4; i++) {
            if ((order[i]->pri != 0) != (i < 4)) continue;
            if (!seen_top && order[i]->fx) fx = true;  /* an hblend tile at or above the first opaque pixel */
            if (order[i]->col) { l[n++] = order[i]; seen_top |= !order[i]->tr; }
        }
        soft[x] = fx;
        any_soft |= fx;
        if (fx_out) fx_out[x] = fx;
        unsigned k = 0;                                 /* the first opaque layer */
        while (k < n && l[k]->tr) k++;
        uint32_t c = k < n ? (l[k]->argb ? l[k]->argb : rgb(V.cram[l[k]->col])) : backdrop;
        while (k-- > 0) {
            uint32_t over = l[k]->argb ? l[k]->argb : rgb(V.cram[l[k]->col]);
            c = blend(over, c, 255u - l[k]->tr);
        }
        row[x] = c;
    }
    if (!any_soft) return false;
    static uint32_t sharp[NMD_FB_WIDTH];
    memcpy(sharp, row, width * sizeof *row);
    for (unsigned x = 0; x < width; x++) {
        if (!soft[x]) continue;
        uint32_t l = sharp[x ? x - 1 : x], m = sharp[x], r = sharp[x + 1 < width ? x + 1 : x], c = 0xFF000000u;
        for (int sh = 0; sh < 24; sh += 8)
            c |= (((l >> sh) & 0xFF) + 2 * ((m >> sh) & 0xFF) + ((r >> sh) & 0xFF) + 2) / 4 << sh;
        row[x] = c;
    }
    return true;
}

void nmd_set_width(unsigned width) { NMD.cfg.width = width > 320 && width <= NMD_WIDTH_MAX ? width & ~15u : 0; }
unsigned nmd_get_width(void) { return NMD.cfg.width; }
static unsigned fit_width;                              /* nmd_set_fit_width (not state) */
void nmd_set_fit_width(unsigned width) { fit_width = width; }
unsigned nmd_get_fit_width(void) { return fit_width; }

static void finish(void);
void nmd_render_again(void)
{
    /* A split screen (interlaced: Sonic 2's two players) changes the scrolling and the sprites
     * at its middle, gone from the VDP by now: its lines as they were drawn. */
    if (!im2()) for (unsigned line = 0; line < vdp_active_lines(); line++) vdp_render_line(line);
    finish();
}
void nmd_set_early_display(bool on) { NMD.cfg.early_display = on; }
bool nmd_get_early_display(void) { return NMD.cfg.early_display; }

void nmd_wide_blank(unsigned left, unsigned right)
{
    NMD.wide_blank[0] = left;
    NMD.wide_blank[1] = right;
}
static bool wide_extend;                                /* not state */
void nmd_wide_extend(bool on) { wide_extend = on; }

/* ---- Smoothing (a picture option, not the VDP: nmd_set_smoothing) ----------------------
 * Each element of the picture (plane B, plane A, the window, each sprite) smoothed on its
 * own, so outlines never blend between elements. The line renderer keeps, per line, its
 * four layers (B, A with the window, the top sprite, the sprite under a translucent one)
 * with every pixel's colour as that line shows it (mid-screen palette and scroll changes
 * kept), priority, transparency and element; at the frame's end (nmd_render_finish):
 * - soft edges (1): the 3x picture below averaged back to the console's resolution
 *   (antialiasing by coverage of the shapes each element's upscaling rebuilds);
 * - xBR 2x / 3x / 4x (5-7): as below with xBR instead of EPX (xbr_at, further down);
 * - soft edges (xBR) (8): soft edges from xBR's 3x instead of EPX's (one-pixel details and
 *   diagonals inside elements softer);
 * - 2x / 3x / 4x: each layer scaled with EPX (Scale2x / Scale3x; 4x = 2x twice), a pixel's
 *   neighbours "the same" only when of the same element and colour (empty = empty): corners
 *   and diagonals of each element rounded inside its own outline, then composed pixel by
 *   pixel at that resolution with the VDP's priorities and the packs' transparency.
 * Lines with the display off or in mode 4 stay flat (the backdrop or black). Pixels an art
 * pack blends across columns (hblend: lay_fx) are kept as drawn, not smoothed. */
typedef struct { uint32_t c; uint8_t id, pri, tr; } lp;   /* id 0: empty */
static lp lay[4][NMD_FB_HEIGHT][NMD_FB_WIDTH];          /* B, A, S, S2 */
static uint32_t lay_backdrop[NMD_FB_HEIGHT];
static uint8_t lay_kind[NMD_FB_HEIGHT];                 /* 0 layers, 1 flat (lay_backdrop) */
static uint16_t lay_blank[NMD_FB_HEIGHT][2];            /* black columns: left, right */
static uint32_t nmd_fb_hi[NMD_FB_WIDTH * 4 * NMD_FB_HEIGHT * 4];
static unsigned hi_scale = 1, hi_width, hi_height;      /* the last finished picture */

static bool lay_used[4];                                /* a layer had a pixel this frame */
static bool lay_hblend[NMD_FB_HEIGHT];                  /* the line had hblended pixels */
static uint8_t lay_fx[NMD_FB_HEIGHT][NMD_FB_WIDTH];     /* which (valid where lay_hblend) */
static uint8_t lay_edge[NMD_FB_HEIGHT][NMD_FB_WIDTH];   /* find_edges: bit l, layer l has an edge */
static void keep_layers(unsigned line, unsigned width, const px *b, const px *a, const px *s,
                        const px *s2, uint32_t backdrop)
{
    const px *src[4] = { b, a, s, s2 };
    if (line == 0) memset(lay_used, 0, sizeof lay_used);
    for (int l = 0; l < 4; l++) {
        if (src[l]) for (unsigned x = 0; x < width && !lay_used[l]; x++) if (src[l][x].col) lay_used[l] = true;
        for (unsigned x = 0; x < width; x++) {
            lp *d = &lay[l][line][x];
            if (!src[l] || !src[l][x].col) { d->c = 0; d->id = 0; d->pri = 0; d->tr = 0; continue; }
            d->c = src[l][x].argb ? src[l][x].argb | 0xFF000000u : rgb(V.cram[src[l][x].col]);
            d->id = src[l][x].id ? src[l][x].id : (uint8_t)(l + 1);
            d->pri = src[l][x].pri;
            d->tr = src[l][x].tr;
        }
    }
    lay_backdrop[line] = backdrop;
    lay_kind[line] = 0;
}

void nmd_set_smoothing(int mode) { smoothing = mode < 0 || mode > 8 ? 0 : mode; }
int  nmd_get_smoothing(void) { return smoothing; }

/* One pixel from the four layers (B, A, S, S2) and the backdrop: the VDP's priority order,
 * translucent ones blended over what is below. */
static uint32_t compose_lp(const lp *b, const lp *a, const lp *sp, const lp *s2, uint32_t backdrop)
{
    const lp *order[8] = { sp, s2, a, b, sp, s2, a, b }, *l[4];
    unsigned n = 0;
    for (int i = 0; i < 8 && n < 4; i++)
        if (order[i]->id && (order[i]->pri != 0) == (i < 4)) l[n++] = order[i];
    unsigned k = 0;
    while (k < n && l[k]->tr) k++;
    uint32_t c = k < n ? l[k]->c : backdrop;
    while (k-- > 0) c = blend(l[k]->c, c, 255u - l[k]->tr);
    return c;
}

static bool same(const lp *p, const lp *q) { return p->id == q->id && (!p->id || p->c == q->c); }
/* Every field equal: composed the same (a smoothed pixel that is its source pixel). */
static bool equal(const lp *p, const lp *q) { return p->c == q->c && p->id == q->id && p->pri == q->pri && p->tr == q->tr; }

/* lay_edge[y][x] bit l: layer l's pixel differs (same()) from one of its 4 neighbours (an
 * edge: EPX may change it); found in one pass over the used layers, each pixel's colour and
 * element as one key. */
static inline uint32_t lp_key(const lp *p) { return p->id ? (p->c & 0xFFFFFFu) | (uint32_t)p->id << 24 : 0; }
static void find_edges(unsigned w, unsigned h)
{
    for (unsigned y = 0; y < h; y++) memset(lay_edge[y], 0, w);
    static uint32_t key[2][NMD_FB_WIDTH];
    for (int l = 0; l < 4; l++) {
        if (!lay_used[l]) continue;
        uint8_t bit = (uint8_t)(1u << l);
        for (unsigned x = 0; x < w; x++) key[0][x] = lp_key(&lay[l][0][x]);
        for (unsigned y = 0; y < h; y++) {
            uint32_t *k0 = key[y & 1], *k1 = key[(y + 1) & 1];
            uint8_t *e = lay_edge[y];
            for (unsigned x = 0; x + 1 < w; x++)
                if (k0[x] != k0[x + 1]) { e[x] |= bit; e[x + 1] |= bit; }
            if (y + 1 < h) {
                for (unsigned x = 0; x < w; x++) k1[x] = lp_key(&lay[l][y + 1][x]);
                uint8_t *e1 = lay_edge[y + 1];
                for (unsigned x = 0; x < w; x++)
                    if (k0[x] != k1[x]) { e[x] |= bit; e1[x] |= bit; }
            }
        }
    }
}

/* EPX's block for one pixel from its 3 x 3 neighbourhood (A B C / D E F / G H I; a neighbour
 * past the picture's edge is E itself), factor 2 (Scale2x: o[4]) or 3 (Scale3x / AdvMAME3x:
 * o[9]), row-major. A pixel's neighbours are "the same" only when of the same element and
 * colour (same()). A corner is rounded only where it is one: the two sides alike and the
 * diagonal pixel not E's (a crossing of regions, as a checkerboard's corners, stays square;
 * so does a thin diagonal connection). */
static void epx_core(const lp *A, const lp *B, const lp *C, const lp *D, const lp *E, const lp *F,
                     const lp *G, const lp *H, const lp *I, unsigned f, lp *o)
{
    if (same(B, E) && same(H, E) && same(D, E) && same(F, E)) {   /* flat: the block is E */
        for (unsigned i = 0; i < f * f; i++) o[i] = *E;
        return;
    }
    bool c = !same(B, H) && !same(D, F);
    bool dB = same(D, B) && !same(E, A), bF = same(B, F) && !same(E, C);
    bool dH = same(D, H) && !same(E, G), hF = same(H, F) && !same(E, I);
    if (f == 2) {
        o[0] = c && dB ? *D : *E;
        o[1] = c && bF ? *F : *E;
        o[2] = c && dH ? *D : *E;
        o[3] = c && hF ? *F : *E;
        return;
    }
    o[0] = c && dB ? *D : *E;
    o[1] = c && ((dB && !same(E, C)) || (bF && !same(E, A))) ? *B : *E;
    o[2] = c && bF ? *F : *E;
    o[3] = c && ((dB && !same(E, G)) || (dH && !same(E, A))) ? *D : *E;
    o[4] = *E;
    o[5] = c && ((bF && !same(E, I)) || (hF && !same(E, C))) ? *F : *E;
    o[6] = c && dH ? *D : *E;
    o[7] = c && ((dH && !same(E, I)) || (hF && !same(E, G))) ? *H : *E;
    o[8] = c && hF ? *F : *E;
}

/* Layer l's block (factor 2 or 3) for its pixel (x, y) of a w x h picture. */
static void epx_at(int l, unsigned w, unsigned h, unsigned x, unsigned y, unsigned f, lp *o)
{
    const lp *E = &lay[l][y][x];
    const unsigned sw = NMD_FB_WIDTH;
    const lp *B = y ? E - sw : E, *H = y + 1 < h ? E + sw : E;
    const lp *D = x ? E - 1 : E, *F = x + 1 < w ? E + 1 : E;
    const lp *A = y && x ? E - sw - 1 : E, *C = y && x + 1 < w ? E - sw + 1 : E;
    const lp *G = y + 1 < h && x ? E + sw - 1 : E, *I = y + 1 < h && x + 1 < w ? E + sw + 1 : E;
    epx_core(A, B, C, D, E, F, G, H, I, f, o);
}

/* 4x: each used layer's Scale2x picture (lay2x), then a pixel's 4 x 4 block is Scale2x of
 * its own 2 x 2 there (past the 2x picture's edges, as for a whole picture, a neighbour is
 * the pixel itself). */
static lp lay2x[4][NMD_FB_HEIGHT * 2][NMD_FB_WIDTH * 2];
static void make_2x(int l, unsigned w, unsigned h)
{
    for (unsigned y = 0; y < h; y++)
        for (unsigned x = 0; x < w; x++) {
            lp *d0 = &lay2x[l][y * 2][x * 2], *d1 = &lay2x[l][y * 2 + 1][x * 2];
            if (!(lay_edge[y][x] >> l & 1)) {           /* flat: the pixel */
                d0[0] = d0[1] = d1[0] = d1[1] = lay[l][y][x];
                continue;
            }
            lp q[4];
            epx_at(l, w, h, x, y, 2, q);
            d0[0] = q[0]; d0[1] = q[1]; d1[0] = q[2]; d1[1] = q[3];
        }
}
static void epx4_at(int l, unsigned w, unsigned h, unsigned x, unsigned y, lp o[16])
{
    int w2 = (int)w * 2, h2 = (int)h * 2;
    for (int j = 0; j < 2; j++)
        for (int i = 0; i < 2; i++) {
            int gx = (int)x * 2 + i, gy = (int)y * 2 + j;
            const lp *E = &lay2x[l][gy][gx];
#define NB(ddx, ddy) (gx + (ddx) < 0 || gy + (ddy) < 0 || gx + (ddx) >= w2 || gy + (ddy) >= h2 ? E : &lay2x[l][gy + (ddy)][gx + (ddx)])
            lp t[4];
            epx_core(NB(-1, -1), NB(0, -1), NB(1, -1), NB(-1, 0), E, NB(1, 0), NB(-1, 1), NB(0, 1), NB(1, 1), 2, t);
#undef NB
            lp *q = &o[(j * 2) * 4 + i * 2];
            q[0] = t[0]; q[1] = t[1]; q[4] = t[2]; q[5] = t[3];
        }
}


/*
 * xBR (Hyllian's xBR-lv2, 2x / 3x / 4x: smoothing 5-7), on each layer apart like EPX. For
 * each of a pixel's 4 corners (the 5 x 5 neighbourhood turned so that the corner is the
 * bottom right one) the weighted colour distances across the two diagonals tell whether an
 * edge runs there and how steep it is (45 degrees, shallow, steep); the block's pixels on its
 * side are blended toward the neighbour across it (1/8 to all of it, by the edge's slope).
 * Distances: colours in YUV (48 Y, 7 U, 6 V, as xBR), another element (or empty against a
 * pixel) the largest. Blending in a layer: two pixels of one element mix their colours; a
 * pixel and an empty one give the pixel with that much coverage (its transparency: drawn
 * over what is behind, antialiased); two elements do not mix (the larger share wins), so each
 * element's outline stays its own.
 */
static int lp_yuv_dist(const lp *a, const lp *b)
{
    if (a->id != b->id || !a->id) return a->id == b->id ? 0 : 100000;   /* another element */
    if (a->c == b->c) return 0;
    int dr = (int)(a->c >> 16 & 0xFF) - (int)(b->c >> 16 & 0xFF);
    int dg = (int)(a->c >> 8 & 0xFF) - (int)(b->c >> 8 & 0xFF);
    int db = (int)(a->c & 0xFF) - (int)(b->c & 0xFF);
    int dy = 77 * dr + 150 * dg + 29 * db, du = -43 * dr - 85 * dg + 128 * db, dv = 128 * dr - 107 * dg - 21 * db;
    return (48 * (dy < 0 ? -dy : dy) + 7 * (du < 0 ? -du : du) + 6 * (dv < 0 ? -dv : dv)) >> 8;   /* YUV x 256 */
}
static bool lp_eq(const lp *a, const lp *b) { return same(a, b); }

/* dst blended toward src by w / 256. */
static void lp_blend(lp *dst, const lp *src, unsigned w)
{
    if (w >= 256) { *dst = *src; return; }
    if (!w || equal(dst, src)) return;
    if (dst->id && dst->id == src->id) {                /* one element: the colours mixed */
        uint32_t c = 0xFF000000u;
        for (int sh = 0; sh < 24; sh += 8) {
            unsigned a = dst->c >> sh & 0xFF, b = src->c >> sh & 0xFF;
            c |= (uint32_t)((a * (256 - w) + b * w + 128) >> 8) << sh;
        }
        dst->c = c;
        dst->tr = (uint8_t)((dst->tr * (256 - w) + src->tr * w + 128) >> 8);
        return;
    }
    if (dst->id && !src->id) {                          /* toward nothing: less coverage */
        unsigned a = (255u - dst->tr) * (256 - w) >> 8;
        dst->tr = (uint8_t)(255u - a);
        return;
    }
    if (!dst->id && src->id) {                          /* from nothing: some coverage */
        unsigned a = (255u - src->tr) * w >> 8;
        *dst = *src;
        dst->tr = (uint8_t)(255u - a);
        return;
    }
    if (w >= 128) *dst = *src;                          /* two elements: the larger share */
}

/* One corner (the bottom right of the block, the neighbourhood turned so) of xBR-lv2.
 * nf: the 5 x 5 neighbourhood (row-major), read turned through tn; o: the block (f x f,
 * turned alike: o(r, c) through the index table at). */
#define XN(r, c) nf[tn[((r) + 2) * 5 + (c) + 2]]
static void xbr_corner(const lp *const nf[25], const uint8_t *tn, unsigned f, lp *o, const uint8_t *at)
{
    const lp *PE = XN(0, 0), *PI = XN(1, 1), *PH = XN(1, 0), *PF = XN(0, 1), *PG = XN(1, -1);
    const lp *PC = XN(-1, 1), *PD = XN(0, -1), *PB = XN(-1, 0);
    const lp *H5 = XN(2, 0), *I5 = XN(2, 1), *F4 = XN(0, 2), *I4 = XN(1, 2);
    if (lp_eq(PE, PH) || lp_eq(PE, PF)) return;
    int e = lp_yuv_dist(PE, PC) + lp_yuv_dist(PE, PG) + lp_yuv_dist(PI, H5) + lp_yuv_dist(PI, F4) + 4 * lp_yuv_dist(PH, PF);
    int i = lp_yuv_dist(PH, PD) + lp_yuv_dist(PH, I5) + lp_yuv_dist(PF, I4) + lp_yuv_dist(PF, PB) + 4 * lp_yuv_dist(PE, PI);
    const lp *pn = lp_yuv_dist(PE, PF) <= lp_yuv_dist(PE, PH) ? PF : PH;   /* the neighbour across */
#define O(r, c) (&o[at[(r) * f + (c)]])
    if (e < i && ((!lp_eq(PF, PB) && !lp_eq(PH, PD)) || (lp_eq(PE, PI) && !lp_eq(PF, I4) && !lp_eq(PH, I5)) ||
                  lp_eq(PE, PG) || lp_eq(PE, PC))) {
        int ke = lp_yuv_dist(PF, PG), ki = lp_yuv_dist(PH, PC);
        bool ex2 = !lp_eq(PE, PC) && !lp_eq(PB, PC), ex3 = !lp_eq(PE, PG) && !lp_eq(PD, PG);
        bool shallow = 2 * ke <= ki && ex3, steep = ke >= 2 * ki && ex2;
        unsigned L = f - 1;                             /* the last row / column */
        if (f == 2) {
            if (shallow && steep) { lp_blend(O(1, 1), pn, 224); lp_blend(O(1, 0), pn, 64); *O(0, 1) = *O(1, 0); }
            else if (shallow) { lp_blend(O(1, 1), pn, 192); lp_blend(O(1, 0), pn, 64); }
            else if (steep) { lp_blend(O(1, 1), pn, 192); lp_blend(O(0, 1), pn, 64); }
            else lp_blend(O(1, 1), pn, 128);
        } else if (f == 3) {
            if (shallow && steep) {
                lp_blend(O(2, 1), pn, 192); lp_blend(O(2, 0), pn, 64);
                *O(1, 2) = *O(2, 1); *O(0, 2) = *O(2, 0); *O(2, 2) = *pn;
            } else if (shallow) {
                lp_blend(O(2, 1), pn, 192); lp_blend(O(1, 2), pn, 64); lp_blend(O(2, 0), pn, 64); *O(2, 2) = *pn;
            } else if (steep) {
                lp_blend(O(1, 2), pn, 192); lp_blend(O(2, 1), pn, 64); lp_blend(O(0, 2), pn, 64); *O(2, 2) = *pn;
            } else {
                lp_blend(O(2, 2), pn, 224); lp_blend(O(1, 2), pn, 32); lp_blend(O(2, 1), pn, 32);
            }
        } else {
            if (shallow && steep) {
                lp_blend(O(L, 1), pn, 192); lp_blend(O(L, 0), pn, 64);
                *O(L, L) = *pn; *O(L, 2) = *pn; *O(2, L) = *pn;
                *O(2, 2) = *O(L, 0); *O(0, L) = *O(L, 0); *O(1, L) = *O(L, 1);
            } else if (shallow) {
                lp_blend(O(2, L), pn, 192); lp_blend(O(L, 1), pn, 192);
                lp_blend(O(2, 2), pn, 64); lp_blend(O(L, 0), pn, 64);
                *O(L, 2) = *pn; *O(L, L) = *pn;
            } else if (steep) {
                lp_blend(O(L, 2), pn, 192); lp_blend(O(1, L), pn, 192);
                lp_blend(O(2, 2), pn, 64); lp_blend(O(0, L), pn, 64);
                *O(2, L) = *pn; *O(L, L) = *pn;
            } else {
                lp_blend(O(2, L), pn, 128); lp_blend(O(L, 2), pn, 128); *O(L, L) = *pn;
            }
        }
    } else if (e <= i) lp_blend(O(f - 1, f - 1), pn, 128);
#undef O
}
#undef XN

/* Layer l's xBR block (f x f, row-major) for its pixel (x, y) of a w x h picture (past the
 * picture's edges a neighbour is the nearest pixel inside). */
static uint8_t xbr_n_at[4][25];                         /* turned neighbourhood -> original */
static uint8_t xbr_o_at[4][5][16];                      /* turned block -> original (by f) */
static void xbr_tables(void)
{
    static bool done;
    if (done) return;
    done = true;
    for (int t = 0; t < 4; t++) {
        for (int r = 0; r < 5; r++)
            for (int c = 0; c < 5; c++) {
                int rr = r, cc = c;
                for (int k = 0; k < t; k++) { int tmp = rr; rr = 4 - cc; cc = tmp; }
                xbr_n_at[t][r * 5 + c] = (uint8_t)(rr * 5 + cc);
            }
        for (unsigned f = 2; f <= 4; f++)
            for (unsigned r = 0; r < f; r++)
                for (unsigned c = 0; c < f; c++) {
                    unsigned rr = r, cc = c;
                    for (int k = 0; k < t; k++) { unsigned tmp = rr; rr = f - 1 - cc; cc = tmp; }
                    xbr_o_at[t][f][r * f + c] = (uint8_t)(rr * f + cc);
                }
    }
}
static void xbr_at(int l, unsigned w, unsigned h, unsigned x, unsigned y, unsigned f, lp *o)
{
    const lp *nf[25];
    for (int r = -2; r <= 2; r++) {
        int Y = (int)y + r;
        Y = Y < 0 ? 0 : Y >= (int)h ? (int)h - 1 : Y;
        for (int c = -2; c <= 2; c++) {
            int X = (int)x + c;
            X = X < 0 ? 0 : X >= (int)w ? (int)w - 1 : X;
            nf[(r + 2) * 5 + c + 2] = &lay[l][Y][X];
        }
    }
    for (unsigned i = 0; i < f * f; i++) o[i] = lay[l][y][x];
    /* The 4 corners: the neighbourhood and the block turned by 0, 90, 180, 270 degrees
     * (clockwise), so that each corner is processed as the bottom right one. */
    for (int t = 0; t < 4; t++) xbr_corner(nf, xbr_n_at[t], f, o, xbr_o_at[t][f]);
}


/*
 * Soft edges, long steps: MLAA (morphological antialiasing) on each element's outline. EPX
 * rounds 45-degree steps only; a steep or shallow staircase (a spike's sides: one pixel
 * across every 3-4 rows) kept its steps. Along each boundary between an element's pixel and
 * an empty one (in its own layer: elements stay apart), a straight run of 2 or more pixels
 * whose ends both step the same way (a staircase, MLAA's "Z") is crossed by the line through
 * the middles of the two steps; each pixel on either side gets the share of it the line
 * leaves to the element: the element's pixel less coverage (its transparency), the empty
 * pixel some of the element (the neighbour's colour). Runs along columns (steep) and rows
 * (shallow). In soft edges such a pixel's layer takes that one value for its 9 sub-pixels.
 */
static uint8_t ml_in[4][NMD_FB_HEIGHT][NMD_FB_WIDTH];   /* the element pixel's coverage, 255: whole */
static uint8_t ml_out[4][NMD_FB_HEIGHT][NMD_FB_WIDTH];  /* an empty pixel's coverage by a neighbour */
static uint8_t ml_from[4][NMD_FB_HEIGHT][NMD_FB_WIDTH]; /* that neighbour: 0 left, 1 right, 2 up, 3 down */

static uint8_t ml_id(int l, bool horiz, int a, int c) { return horiz ? lay[l][c][a].id : lay[l][a][c].id; }

/* Layer l's boundaries between across-positions b - 1 and b, along a: element on side s. */
static int ml_edge(int l, bool horiz, int a, int b, int s, int na, int nc, uint8_t *id)
{
    if (a < 0 || a >= na || b < 1 || b >= nc) return 0;
    uint8_t in = ml_id(l, horiz, a, s > 0 ? b : b - 1), out = ml_id(l, horiz, a, s > 0 ? b - 1 : b);
    if (!in || out) return 0;                           /* element against empty only */
    if (*id && in != *id) return 0;
    *id = in;
    return 1;
}

/* A run along boundary b (side s), along-positions a0..a1, of element id: its coverages
 * when its two ends step the same way. */
static void ml_run(int l, bool horiz, int b, int s, int a0, int a1, uint8_t id, int na, int nc)
{
    int k = a1 - a0 + 1;
    if (k < 2) return;
    uint8_t t1 = id, t2 = id, b1 = id, b2 = id;
    int dt = ml_edge(l, horiz, a0 - 1, b + 1, s, na, nc, &t1) ? 1 : ml_edge(l, horiz, a0 - 1, b - 1, s, na, nc, &t2) ? -1 : 0;
    int db = ml_edge(l, horiz, a1 + 1, b + 1, s, na, nc, &b1) ? 1 : ml_edge(l, horiz, a1 + 1, b - 1, s, na, nc, &b2) ? -1 : 0;
    if (!dt || dt != -db) return;                       /* not a staircase */
    int ex = s > 0 ? b : b - 1, ox = s > 0 ? b - 1 : b;
    for (int j = 0; j < k; j++) {
        double u = dt * (0.5 - (j + 0.5) / k);
        double cin = 1 - s * u, cout = -s * u;
        int A = a0 + j;
        unsigned ix = (unsigned)(horiz ? A : ex), iy = (unsigned)(horiz ? ex : A);
        unsigned qx = (unsigned)(horiz ? A : ox), qy = (unsigned)(horiz ? ox : A);
        if (cin < 1) {
            uint8_t v = (uint8_t)(cin * 255 + 0.5);
            if (v < ml_in[l][iy][ix]) ml_in[l][iy][ix] = v;
        }
        if (cout > 0) {
            uint8_t v = (uint8_t)(cout * 255 + 0.5);
            if (v > ml_out[l][qy][qx]) {
                ml_out[l][qy][qx] = v;
                ml_from[l][qy][qx] = (uint8_t)(horiz ? (s > 0 ? 3 : 2) : (s > 0 ? 1 : 0));
            }
        }
    }
}

/* All runs of layer l, both directions, scanning the picture row by row (memory order): a
 * run along a row (horizontal boundaries) ends within the row; one along a column (vertical
 * boundaries) is kept open per boundary and side until a row breaks it. */
static void ml_pass(int l, unsigned w, unsigned h)
{
    static int vstart[2][NMD_FB_WIDTH];
    static uint8_t vid[2][NMD_FB_WIDTH];
    memset(vid, 0, sizeof vid);
    for (unsigned y = 0; y <= h; y++) {
        /* vertical boundaries b (between x = b - 1 and b) at row y */
        for (unsigned b = 1; b < w; b++)
            for (int si = 0; si < 2; si++) {
                int s = si ? 1 : -1;
                uint8_t id = 0;
                bool e = false;
                if (y < h) {
                    unsigned in = s > 0 ? b : b - 1;
                    e = (lay_edge[y][in] >> l & 1) && ml_edge(l, false, (int)y, (int)b, s, (int)h, (int)w, &id);
                }
                if (vid[si][b] && (!e || id != vid[si][b])) {   /* the open run ends */
                    ml_run(l, false, (int)b, s, vstart[si][b], (int)y - 1, vid[si][b], (int)h, (int)w);
                    vid[si][b] = 0;
                }
                if (e && !vid[si][b]) { vid[si][b] = id; vstart[si][b] = (int)y; }
            }
        if (y == 0 || y >= h) continue;
        /* horizontal boundary b = y (between rows y - 1 and y), runs along x */
        for (int si = 0; si < 2; si++) {
            int s = si ? 1 : -1;
            unsigned in = s > 0 ? y : y - 1;
            for (int a = 0; a < (int)w;) {
                uint8_t id = 0;
                if (!(lay_edge[in][a] >> l & 1) || !ml_edge(l, true, a, (int)y, s, (int)w, (int)h, &id)) { a++; continue; }
                int a0 = a;
                while (a + 1 < (int)w) { uint8_t i2 = id; if (!ml_edge(l, true, a + 1, (int)y, s, (int)w, (int)h, &i2)) break; a++; }
                ml_run(l, true, (int)y, s, a0, a, id, (int)w, (int)h);
                a++;
            }
        }
    }
}

static void ml_layers(unsigned w, unsigned h)
{
    for (int l = 0; l < 4; l++) {
        if (!lay_used[l]) continue;
        for (unsigned y = 0; y < h; y++) {
            memset(ml_in[l][y], 255, w);
            memset(ml_out[l][y], 0, w);
        }
        ml_pass(l, w, h);
    }
}

/*
 * Soft edges, one-pixel details inside an element (the user: a lone highlight, a notch in
 * an eye's edge stayed hard): EPX keeps a pixel whose opposite neighbours match (a lone
 * pixel, a bump, a notch). Where 3 or 4 of its sides are one colour X of the same element
 * (not empty: outlines stay whole), its 3 x 3 block is rounded toward X: the corner
 * sub-pixels between two X sides become X (4 sides: a diamond, 5 / 9 of the pixel left; 3
 * sides: the two corners on the middle X side's ends).
 */
static void bump_round(int l, unsigned w, unsigned h, unsigned x, unsigned y, lp o[9])
{
    const lp *E = &lay[l][y][x];
    if (!E->id) return;
    const lp *nb[4] = { y ? E - NMD_FB_WIDTH : NULL, x + 1 < w ? E + 1 : NULL,
                        y + 1 < h ? E + NMD_FB_WIDTH : NULL, x ? E - 1 : NULL };   /* up right down left */
    for (int k = 0; k < 4; k++) {
        const lp *X = nb[k];
        if (!X || !X->id || X->id != E->id || same(X, E)) continue;
        unsigned sides = 0, count = 0;
        for (int j = 0; j < 4; j++) if (nb[j] && same(nb[j], X)) { sides |= 1u << j; count++; }
        if (count < 3) continue;
        /* a corner between two X sides: up + right 2, right + down 8, down + left 6, left + up 0 */
        if ((sides & 1) && (sides & 2)) o[2] = *X;
        if ((sides & 2) && (sides & 4)) o[8] = *X;
        if ((sides & 4) && (sides & 8)) o[6] = *X;
        if ((sides & 8) && (sides & 1)) o[0] = *X;
        return;
    }
}

/* Layer l's pixel (x, y) as MLAA leaves it (*m), when it changed it. */
static bool ml_pixel(int l, unsigned x, unsigned y, lp *m)
{
    const lp *E = &lay[l][y][x];
    if (E->id && ml_in[l][y][x] < 255) {
        *m = *E;
        m->tr = (uint8_t)(255u - (255u - E->tr) * ml_in[l][y][x] / 255u);
        return true;
    }
    if (!E->id && ml_out[l][y][x]) {
        static const int dx[4] = { -1, 1, 0, 0 }, dy[4] = { 0, 0, -1, 1 };
        const lp *n = &lay[l][(int)y + dy[ml_from[l][y][x]]][(int)x + dx[ml_from[l][y][x]]];
        *m = *n;
        m->tr = (uint8_t)(255u - (255u - n->tr) * ml_out[l][y][x] / 255u);
        return true;
    }
    return false;
}

/* Both fields in one picture (nmd_set_interlace), if a line was drawn so: 448 lines, or the two
 * halves of the screen side by side. No smoothing then. Lines not interlaced: twice. */
static uint32_t il_fb[NMD_INTERLACE_WIDTH * NMD_FB_HEIGHT * 2];
static unsigned il_w, il_h, il_view_w, il_view_h;       /* its size (0: none), the size it stands for */
static bool join_fields(void)
{
    il_w = 0;
    unsigned lines = vdp_active_lines(), width = vdp_width();
    if (lines > NMD_FB_HEIGHT) lines = NMD_FB_HEIGHT;
    bool any = false;
    for (unsigned y = 0; y < lines && interlace; y++) any |= il_line[y];
    if (!any || NMD.cfg.no_render) return false;
    bool sides = interlace == NMD_INTERLACE_SIDES && width <= 320;
    unsigned shown = sides && interlace_lines && interlace_lines < lines ? interlace_lines : lines;
    for (unsigned y = 0; y < lines * 2; y++) {
        const uint32_t *from = (y & 1 && il_line[y / 2] ? fb_odd : nmd_fb) + y / 2 * NMD_FB_WIDTH;
        uint32_t *to = il_fb + (sides ? y % lines : y) * NMD_INTERLACE_WIDTH;
        if (sides && y >= lines) to += width + NMD_INTERLACE_GAP;
        else for (unsigned x = width; sides && x < width + NMD_INTERLACE_GAP; x++) to[x] = 0xFF000000u;
        memcpy(to, from, width * sizeof *to);
    }
    il_w = il_view_w = sides ? width * 2 + NMD_INTERLACE_GAP : width;
    il_h = sides ? shown : lines * 2;
    il_view_h = shown;
    return true;
}
void nmd_set_interlace(int mode, unsigned lines)
{
    interlace = mode >= 0 && mode <= NMD_INTERLACE_SIDES ? mode : 0;
    interlace_lines = lines;
}
int nmd_get_interlace(void) { return interlace; }
void nmd_framebuffer_view(int *width, int *height)
{
    if (width) *width = (int)(il_w ? il_view_w : vdp_width());
    if (height) *height = (int)(il_w ? il_view_h : vdp_active_lines());
}

/* The finished picture with smoothing: soft edges at 1x, or the scaled picture. */
static void finish(void)
{
    hi_scale = 1;
    if (join_fields() || !smoothing || NMD.cfg.no_render) return;
    unsigned width = vdp_width(), lines = vdp_active_lines();
    if (lines > NMD_FB_HEIGHT) lines = NMD_FB_HEIGHT;
    find_edges(width, lines);
    /* soft edges: the 3x picture averaged back to 1x, 3 x 3 pixels each (antialiasing by
     * coverage of the shapes each element's own upscaling rebuilds: outlines and inner
     * contours rounded, not blurred; elements apart). Computed only where a layer has an
     * edge: elsewhere the 9 pixels are the pixel itself and so is their average. */
    if (smoothing == 1 || smoothing == 8) {
        if (smoothing == 8) xbr_tables();
        ml_layers(width, lines);
        for (unsigned y = 0; y < lines; y++) {
            if (lay_kind[y]) continue;
            for (unsigned x = lay_blank[y][0]; x < width - lay_blank[y][1]; x++) {
                unsigned edge = lay_edge[y][x];         /* the layers with an edge here */
                if (!edge) continue;                    /* the 1x pixel as drawn */
                if (lay_hblend[y] && lay_fx[y][x]) continue;   /* blended across columns: as drawn */
                static const lp none;
                const lp *E[4];
                for (int l = 0; l < 4; l++) E[l] = lay_used[l] ? &lay[l][y][x] : &none;
                /* A layer without an edge gives its pixel to all 9 (EPX keeps a flat pixel);
                 * a sub-pixel equal to the source pixel in every layer is the source's
                 * colour, composed once. */
                lp sub[4][9];
                for (int l = 0; l < 4; l++) {
                    if (!(edge >> l & 1)) continue;
                    lp m;
                    if (ml_pixel(l, x, y, &m)) for (int i = 0; i < 9; i++) sub[l][i] = m;   /* MLAA's */
                    else {
                        if (smoothing == 8) xbr_at(l, width, lines, x, y, 3, sub[l]);   /* soft edges (xBR) */
                        else epx_at(l, width, lines, x, y, 3, sub[l]);
                        bump_round(l, width, lines, x, y, sub[l]);
                    }
                }
                /* the source's colour: the line as drawn (its layers composed alike) */
                uint32_t ce = lay_hblend[y] ? compose_lp(E[0], E[1], E[2], E[3], lay_backdrop[y])
                                            : nmd_fb[y * NMD_FB_WIDTH + x];
                unsigned sum[3] = { 0, 0, 0 };
                for (int i = 0; i < 9; i++) {
                    const lp *q[4];
                    bool as_e = true;
                    for (int l = 0; l < 4; l++) {
                        q[l] = edge >> l & 1 ? &sub[l][i] : E[l];
                        if (q[l] != E[l] && !equal(q[l], E[l])) as_e = false;
                    }
                    uint32_t c = as_e ? ce : compose_lp(q[0], q[1], q[2], q[3], lay_backdrop[y]);
                    sum[0] += (c >> 16) & 0xFF; sum[1] += (c >> 8) & 0xFF; sum[2] += c & 0xFF;
                }
                nmd_fb[y * NMD_FB_WIDTH + x] = 0xFF000000u | (sum[0] / 9) << 16 | (sum[1] / 9) << 8 | sum[2] / 9;
            }
        }
        return;
    }
    bool xbr = smoothing >= 5;
    unsigned k = (unsigned)(xbr ? smoothing - 3 : smoothing), hw = width * k, hh = lines * k;
    static const lp none;
    if (k == 4 && !xbr)
        for (int l = 0; l < 4; l++) if (lay_used[l]) make_2x(l, width, lines);
    if (xbr) xbr_tables();
    /* Block by block: a pixel where no layer has an edge is its colour k x k (EPX and xBR
     * keep flat pixels); elsewhere each layer's block is made there (the layers with an edge;
     * EPX 4x: also at a neighbour, whose 2x pixels may differ; the others keep the pixel) and
     * each scaled pixel composed, the source's colour where it equals the source in every
     * layer. The source's colour: the line as drawn (its layers composed alike), else
     * composed. Nothing kept at the scaled size but the picture (memory, not instructions,
     * was the cost). */
    for (unsigned sy = 0; sy < lines; sy++) {
        uint32_t *row0 = nmd_fb_hi + (size_t)sy * k * hw;
        const uint32_t *src = nmd_fb + sy * NMD_FB_WIDTH;
        if (lay_kind[sy]) {
            for (unsigned j = 0; j < k; j++)
                for (unsigned x = 0; x < hw; x++) row0[j * hw + x] = src[x / k];
            continue;
        }
        for (unsigned sx = 0; sx < width; sx++) {
            uint32_t *o = row0 + sx * k;
            const lp *E[4];
            for (int l = 0; l < 4; l++) E[l] = lay_used[l] ? &lay[l][sy][sx] : &none;
            bool blank = sx < lay_blank[sy][0] || sx >= width - lay_blank[sy][1];
            bool fx = lay_hblend[sy] && lay_fx[sy][sx];    /* blended across columns: as drawn */
            unsigned edge = blank || fx ? 0 : lay_edge[sy][sx];
            uint32_t ce = blank || fx || !lay_hblend[sy] ? src[sx] : compose_lp(E[0], E[1], E[2], E[3], lay_backdrop[sy]);
            if (!edge) {
                for (unsigned j = 0; j < k; j++)
                    for (unsigned i = 0; i < k; i++) o[j * hw + i] = ce;
                continue;
            }
            lp blk[4][16];
            const lp *q[4];
            unsigned make = 0;                          /* the layers whose block is made */
            unsigned near = edge;                       /* 4x: an edge here or around */
            if (k == 4 && !xbr)
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        int X = (int)sx + dx, Y = (int)sy + dy;
                        if (X >= 0 && Y >= 0 && X < (int)width && Y < (int)lines) near |= lay_edge[Y][X];
                    }
            for (int l = 0; l < 4; l++) {
                if (!lay_used[l] || !(near >> l & 1)) continue;
                make |= 1u << l;
                if (xbr) xbr_at(l, width, lines, sx, sy, k, blk[l]);
                else if (k == 4) epx4_at(l, width, lines, sx, sy, blk[l]);
                else epx_at(l, width, lines, sx, sy, k, blk[l]);
            }
            for (unsigned j = 0; j < k; j++)
                for (unsigned i = 0; i < k; i++) {
                    bool as_e = true;
                    for (int l = 0; l < 4; l++) {
                        q[l] = make >> l & 1 ? &blk[l][j * k + i] : E[l];
                        if (q[l] != E[l] && !equal(q[l], E[l])) as_e = false;
                    }
                    o[j * hw + i] = as_e ? ce : compose_lp(q[0], q[1], q[2], q[3], lay_backdrop[sy]);
                }
        }
    }
    hi_scale = k; hi_width = hw; hi_height = hh;
}

void nmd_render_finish(void) { finish(); }

const uint32_t *render_picture(int *width, int *height, unsigned *stride)
{
    if (il_w) {
        if (width) *width = (int)il_w;
        if (height) *height = (int)il_h;
        if (stride) *stride = NMD_INTERLACE_WIDTH;
        return il_fb;
    }
    if (hi_scale > 1) {
        if (width) *width = (int)hi_width;
        if (height) *height = (int)hi_height;
        if (stride) *stride = hi_width;
        return nmd_fb_hi;
    }
    if (width) *width = (int)vdp_width();
    if (height) *height = (int)vdp_active_lines();
    if (stride) *stride = NMD_FB_WIDTH;
    return nmd_fb;
}
unsigned nmd_get_render_scale(void) { return hi_scale; }

static void render_line(unsigned line, uint32_t *row)
{
    unsigned width = vdp_width();
    uint32_t backdrop = rgb(V.cram[V.reg[7] & 0x3F]);
    lay_kind[line] = 1;
    lay_blank[line][0] = lay_blank[line][1] = 0;
    if (!(V.reg[1] & 0x04)) {                           /* mode 4: not rendered */
        for (unsigned x = 0; x < NMD_FB_WIDTH; x++) row[x] = 0xFF000000u;
        return;
    }
    if (!(V.reg[1] & 0x40)) {                           /* display off: the backdrop */
        for (unsigned x = 0; x < NMD_FB_WIDTH; x++) row[x] = backdrop;
        return;
    }
    px a[NMD_FB_WIDTH], b[NMD_FB_WIDTH], s[NMD_FB_WIDTH], s2[NMD_FB_WIDTH];
    bool pack = nmd_pack_active();
    line_packed = false;
    draw_plane(line, 1, b, width);
    draw_plane(line, 0, a, width);
    draw_window(line, a, width);
    unsigned side = wide_off(width);                    /* past the ends: black, or the view's edges */
    unsigned bl = NMD.wide_blank[0] < side ? NMD.wide_blank[0] : side;
    unsigned br = NMD.wide_blank[1] < side ? NMD.wide_blank[1] : side;
    if (wide_extend) {
        for (unsigned x = 0; x < bl; x++) { a[x] = a[side]; b[x] = b[side]; }
        for (unsigned x = width - br; x < width; x++) { a[x] = a[width - side - 1]; b[x] = b[width - side - 1]; }
        bl = br = 0;
    }
    draw_sprites(line, s, pack ? s2 : NULL, width);
    if (smoothing && !field) keep_layers(line, width, b, a, s, pack ? s2 : NULL, backdrop);
    lay_hblend[line] = false;
    if (pack && line_packed) lay_hblend[line] = compose_blended(row, width, a, b, s, s2, backdrop, smoothing ? lay_fx[line] : NULL);
    else for (unsigned x = 0; x < width; x++) {
        const px *top;
        if      (s[x].col && s[x].pri) top = &s[x];
        else if (a[x].col && a[x].pri) top = &a[x];
        else if (b[x].col && b[x].pri) top = &b[x];
        else if (s[x].col)             top = &s[x];
        else if (a[x].col)             top = &a[x];
        else if (b[x].col)             top = &b[x];
        else                           top = NULL;
        row[x] = top ? rgb(V.cram[top->col]) : backdrop;
    }
    for (unsigned x = 0; x < bl; x++) row[x] = 0xFF000000u;
    for (unsigned x = width - br; x < width; x++) row[x] = 0xFF000000u;
    if ((V.reg[0] & 0x20) && width <= 320) {            /* left column blank (not in a wide picture) */
        for (unsigned x = 0; x < 8; x++) row[x] = backdrop;
        if (bl < 8) bl = 8;
    }
    lay_blank[line][0] = (uint16_t)bl;                  /* smoothing: these columns as drawn */
    lay_blank[line][1] = (uint16_t)br;
    for (unsigned x = width; x < NMD_FB_WIDTH; x++) row[x] = 0xFF000000u;
}

void vdp_render_line(unsigned line)
{
    if (line >= NMD_FB_HEIGHT || NMD.cfg.no_render) return;
    if (!line) behind_ready = false;
    il_line[line] = interlace && im2();
    if (il_line[line]) {
        field = 1;
        render_line(line, fb_odd + line * NMD_FB_WIDTH);
        field = 0;
    }
    render_line(line, nmd_fb + line * NMD_FB_WIDTH);
}
