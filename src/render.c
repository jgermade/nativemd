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

/* One layer's pixel: palette index (0-63, 0 in a line = transparent) and priority; with an
 * art pack also its transparency (255 - alpha; 0 = opaque) and a replacement colour
 * (0xFFRRGGBB; 0 = CRAM's colour of col). */
typedef struct { uint8_t col, pri, tr, fx; uint32_t argb; uint8_t id; } px;   /* fx: an hblend tile */
static int smoothing;                                   /* nmd_set_smoothing: 0 off, 1 soft edges, 2-4 scale */
/* id: the element the pixel is from (smoothing, below): 1 plane B, 2 plane A, 3 the window,
 * 4 + n the sprite table's entry n. */

/* A tile pixel through the art pack's entry (pack.c): row / col of the stored tile. */
/* A plane cell's place, for a pattern's variants (pack.c hashes it). */
static unsigned cell_place(unsigned cx, unsigned cy, unsigned which) { return (cx & 0xFF) | (cy & 0xFF) << 8 | which << 16; }

static px pack_pixel(const pack_entry *e, uint8_t pal, uint8_t p, uint8_t pri, unsigned row, unsigned col,
                     unsigned layer, unsigned place, int ax, int ay)   /* place: cell_place; (ax, ay): plane pixel or -1 */
{
    px r = { 0, pri, 0, (uint8_t)((pack_entry_hblend(e) & layer) != 0), 0, 0 };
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
 * even field: line L of the output is line 2L (half the vertical detail, no flicker). Art
 * packs (keyed on 32-byte patterns) are not applied in this mode.
 */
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
    unsigned vline = il ? line * 2 : line;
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
        if (im2()) {                                    /* 8x16 cells, the even field */
            unsigned vl = line * 2;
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
static void draw_sprites(unsigned line, px *out, px *under, unsigned width)
{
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
    bool il = im2();                                    /* interlace mode 2: the even field */
    unsigned vline = il ? line * 2 : line, ch = il ? 16 : 8;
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
            int ex = (int)(be16(e + 6) & 0x1FF), ey = (int)(be16(e) & 0x3FF);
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
        unsigned xraw = be16(e + 6) & 0x1FF;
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
            for (unsigned sx = 0; sx < hcells * 8; sx++) {
                if (counts) {
                    if (dots >= max_dots) { view_full = true; break; }   /* dot overflow */
                    dots++;
                }
                if (masked) continue;
                int x = (int)xraw - 128 + (int)sx + off;
                if (x < 0 || x >= (int)width) continue;
                px *dst = &out[x];
                if (dst->col) {                         /* taken: below a translucent one only */
                    if (!under || !dst->tr || under[x].col) continue;
                    dst = &under[x];
                }
                unsigned col = (name & 0x0800) ? hcells * 8 - 1 - sx : sx;
                unsigned tile = il ? (name & 0x3FF) + (col >> 3) * vcells + (row >> 4)
                                   : (name & 0x7FF) + (col >> 3) * vcells + (row >> 3);
                uint8_t p = il ? pattern_pixel_im2(tile, row & 15, col & 7) : pattern_pixel(tile, row & 7, col & 7);
                const pack_entry *pe = pack ? pack_lookup(tile, (name >> 13) & 3, (name >> 11) & 3) : NULL;
                if (pe) {
                    px q = pack_pixel(pe, (uint8_t)(((name >> 13) & 3) * 16), p, (uint8_t)(name >> 15), row & 7, col & 7, NMD_PACK_SPRITES, 0, -1, -1);
                    /* nothing drawn: the slot stays free; translucent behind translucent (an
                     * object's own pieces overlapping): the first only, as the VDP */
                    q.id = (uint8_t)(4 + (smoothing ? group[index & 127] : index));
                    if (q.col && !(dst != &out[x] && q.tr)) *dst = q;
                } else if (p) {
                    dst->col = (uint8_t)(((name >> 13) & 3) * 16 + p);
                    dst->pri = (uint8_t)(name >> 15);
                    dst->tr = 0;
                    dst->fx = 0;
                    dst->argb = 0;
                    dst->id = (uint8_t)(4 + (smoothing ? group[index & 127] : index));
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
static void compose_blended(uint32_t *row, unsigned width, const px *a, const px *b, const px *s,
                            const px *s2, uint32_t backdrop)
{
    static bool soft[NMD_FB_WIDTH];
    bool any_soft = false;
    for (unsigned x = 0; x < width; x++) {
        const px *order[8] = { &s[x], &s2[x], &a[x], &b[x], &s[x], &s2[x], &a[x], &b[x] }, *l[4];
        unsigned n = 0;
        bool fx = false, seen_top = false;
        for (int i = 0; i < 8 && n < 4; i++) {
            if ((order[i]->pri != 0) != (i < 4)) continue;
            if (!seen_top && order[i]->fx) fx = true;  /* an hblend tile at or above the top pixel */
            if (order[i]->col) { l[n++] = order[i]; seen_top = true; }
        }
        soft[x] = fx;
        any_soft |= fx;
        unsigned k = 0;                                 /* the first opaque layer */
        while (k < n && l[k]->tr) k++;
        uint32_t c = k < n ? (l[k]->argb ? l[k]->argb : rgb(V.cram[l[k]->col])) : backdrop;
        while (k-- > 0) {
            uint32_t over = l[k]->argb ? l[k]->argb : rgb(V.cram[l[k]->col]);
            c = blend(over, c, 255u - l[k]->tr);
        }
        row[x] = c;
    }
    if (!any_soft) return;
    static uint32_t sharp[NMD_FB_WIDTH];
    memcpy(sharp, row, width * sizeof *row);
    for (unsigned x = 0; x < width; x++) {
        if (!soft[x]) continue;
        uint32_t l = sharp[x ? x - 1 : x], m = sharp[x], r = sharp[x + 1 < width ? x + 1 : x], c = 0xFF000000u;
        for (int sh = 0; sh < 24; sh += 8)
            c |= (((l >> sh) & 0xFF) + 2 * ((m >> sh) & 0xFF) + ((r >> sh) & 0xFF) + 2) / 4 << sh;
        row[x] = c;
    }
}

void nmd_set_width(unsigned width) { NMD.cfg.width = width > 320 && width <= NMD_WIDTH_MAX ? width & ~15u : 0; }
unsigned nmd_get_width(void) { return NMD.cfg.width; }
static unsigned fit_width;                              /* nmd_set_fit_width (not state) */
void nmd_set_fit_width(unsigned width) { fit_width = width; }
unsigned nmd_get_fit_width(void) { return fit_width; }

static void finish(void);
void nmd_render_again(void)
{
    for (unsigned line = 0; line < vdp_active_lines(); line++) vdp_render_line(line);
    finish();
}
void nmd_set_early_display(bool on) { NMD.cfg.early_display = on; }
bool nmd_get_early_display(void) { return NMD.cfg.early_display; }

void nmd_wide_blank(unsigned left, unsigned right)
{
    NMD.wide_blank[0] = left;
    NMD.wide_blank[1] = right;
}

/* ---- Smoothing (a picture option, not the VDP: nmd_set_smoothing) ----------------------
 * Each element of the picture (plane B, plane A, the window, each sprite) smoothed on its
 * own, so outlines never blend between elements. The line renderer keeps, per line, its
 * four layers (B, A with the window, the top sprite, the sprite under a translucent one)
 * with every pixel's colour as that line shows it (mid-screen palette and scroll changes
 * kept), priority, transparency and element; at the frame's end (nmd_render_finish):
 * - soft edges (1): the steps of each element's outline filled outward: a pixel behind an
 *   element on two sides at a right angle takes part of its colour (the element's own
 *   outline whole); inside an element (pixels whose 4 neighbours are of it) the steps
 *   between its colours the same way, a little less;
 * - 2x / 3x / 4x: each layer scaled with EPX (Scale2x / Scale3x; 4x = 2x twice), a pixel's
 *   neighbours "the same" only when of the same element and colour (empty = empty): corners
 *   and diagonals of each element rounded inside its own outline, then composed pixel by
 *   pixel at that resolution with the VDP's priorities and the packs' transparency.
 * Lines with the display off or in mode 4 stay flat (the backdrop or black). Not kept in the
 * smoothed picture: an art pack's horizontal blend (hblend). */
typedef struct { uint32_t c; uint8_t id, pri, tr; } lp;   /* id 0: empty */
static lp lay[4][NMD_FB_HEIGHT][NMD_FB_WIDTH];          /* B, A, S, S2 */
static uint32_t lay_backdrop[NMD_FB_HEIGHT];
static uint8_t lay_kind[NMD_FB_HEIGHT];                 /* 0 layers, 1 flat (lay_backdrop) */
static uint16_t lay_blank[NMD_FB_HEIGHT][2];            /* black columns: left, right */
static uint32_t nmd_fb_hi[NMD_FB_WIDTH * 4 * NMD_FB_HEIGHT * 4];
static unsigned hi_scale = 1, hi_width, hi_height;      /* the last finished picture */

static bool lay_used[4];                                /* a layer had a pixel this frame */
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

void nmd_set_smoothing(int mode) { smoothing = mode < 0 || mode > 4 ? 0 : mode; }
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

/* EPX on one layer, w x h of src (row stride sw) to dst (stride dw), factor 2 or 3. */
static void epx(const lp *src, unsigned sw, unsigned w, unsigned h, lp *dst, unsigned dw, unsigned f)
{
    for (unsigned y = 0; y < h; y++)
        for (unsigned x = 0; x < w; x++) {
            const lp *E = &src[y * sw + x];
            const lp *B = y ? E - sw : E, *H = y + 1 < h ? E + sw : E;
            const lp *D = x ? E - 1 : E, *F = x + 1 < w ? E + 1 : E;
            lp *o = &dst[(y * f) * dw + x * f];
            if (same(B, E) && same(H, E) && same(D, E) && same(F, E)) {   /* flat: the block is E */
                for (unsigned j = 0; j < f; j++)
                    for (unsigned i = 0; i < f; i++) o[j * dw + i] = *E;
                continue;
            }
            if (f == 2) {
                bool c = !same(B, H) && !same(D, F);
                o[0]      = c && same(D, B) ? *D : *E;
                o[1]      = c && same(B, F) ? *F : *E;
                o[dw]     = c && same(D, H) ? *D : *E;
                o[dw + 1] = c && same(H, F) ? *F : *E;
            } else {                                    /* Scale3x (AdvMAME3x) */
                const lp *A = y && x ? E - sw - 1 : E, *C = y && x + 1 < w ? E - sw + 1 : E;
                const lp *G = y + 1 < h && x ? E + sw - 1 : E, *I = y + 1 < h && x + 1 < w ? E + sw + 1 : E;
                bool c = !same(B, H) && !same(D, F);
                o[0]          = c && same(D, B) ? *D : *E;
                o[1]          = c && ((same(D, B) && !same(E, C)) || (same(B, F) && !same(E, A))) ? *B : *E;
                o[2]          = c && same(B, F) ? *F : *E;
                o[dw]         = c && ((same(D, B) && !same(E, G)) || (same(D, H) && !same(E, A))) ? *D : *E;
                o[dw + 1]     = *E;
                o[dw + 2]     = c && ((same(B, F) && !same(E, I)) || (same(H, F) && !same(E, C))) ? *F : *E;
                o[2 * dw]     = c && same(D, H) ? *D : *E;
                o[2 * dw + 1] = c && ((same(D, H) && !same(E, I)) || (same(H, F) && !same(E, G))) ? *H : *E;
                o[2 * dw + 2] = c && same(H, F) ? *F : *E;
            }
        }
}

/* The finished picture with smoothing: soft edges at 1x, or the scaled picture. */
static void finish(void)
{
    hi_scale = 1;
    if (!smoothing || NMD.cfg.no_render) return;
    unsigned width = vdp_width(), lines = vdp_active_lines();
    if (lines > NMD_FB_HEIGHT) lines = NMD_FB_HEIGHT;
    if (smoothing == 1) {                               /* soft edges */
        /* Each pixel's front element (the first layer in the VDP's order: rank 0 = a
         * priority sprite .. 5 = plane B, 6 = the backdrop) and its composed colour. A
         * pixel with an element in front of it on two sides at a right angle (a step of
         * that element's outline) takes part of their colour: 2 sides 40 %, 3 sides 60 %.
         * The elements themselves are not changed: their outlines stay whole and opaque. */
        static uint8_t rank[NMD_FB_HEIGHT][NMD_FB_WIDTH], eid[NMD_FB_HEIGHT][NMD_FB_WIDTH];
        static uint32_t col[NMD_FB_HEIGHT][NMD_FB_WIDTH];
        for (unsigned y = 0; y < lines; y++)
            for (unsigned x = 0; x < width; x++) {
                rank[y][x] = 7; eid[y][x] = 0;
                col[y][x] = nmd_fb[y * NMD_FB_WIDTH + x];
                if (lay_kind[y] || x < lay_blank[y][0] || x >= width - lay_blank[y][1]) continue;
                const lp *L[4] = { &lay[0][y][x], &lay[1][y][x], &lay[2][y][x], &lay[3][y][x] };
                static const int order[6] = { 2, 1, 0, 2, 1, 0 };   /* S, A, B (S2 under S) */
                rank[y][x] = 6;
                for (int i = 0; i < 6; i++) {
                    const lp *q = L[order[i]];
                    if (q->id && (q->pri != 0) == (i < 3)) { rank[y][x] = (uint8_t)i; eid[y][x] = q->id; break; }
                }
            }
        for (unsigned y = 0; y < lines; y++) {
            if (lay_kind[y]) continue;
            uint32_t *row = nmd_fb + y * NMD_FB_WIDTH;
            for (unsigned x = 0; x < width; x++) {
                if (rank[y][x] == 7) continue;
                /* neighbours: left, right, up, down */
                int nx[4] = { (int)x - 1, (int)x + 1, (int)x, (int)x }, ny[4] = { (int)y, (int)y, (int)y - 1, (int)y + 1 };
                bool front[4] = { false };
                uint8_t who = 0;
                for (int k = 0; k < 4; k++) {
                    if (nx[k] < 0 || nx[k] >= (int)width || ny[k] < 0 || ny[k] >= (int)lines) continue;
                    uint8_t r = rank[ny[k]][nx[k]], id = eid[ny[k]][nx[k]];
                    if (r >= rank[y][x] || !id || id == eid[y][x]) continue;
                    if (who && id != who) continue;     /* one element: the first found */
                    who = id;
                    front[k] = true;
                }
                bool corner = (front[0] || front[1]) && (front[2] || front[3]);
                if (!corner) {
                    /* Inside an element (its 4 neighbours of it: the outline, at its edge, is
                     * never touched): a step between two of its colours, the same way. */
                    uint8_t e = eid[y][x];
                    if (!e || x == 0 || y == 0 || x + 1 >= width || y + 1 >= lines) continue;
                    bool inside = true;
                    for (int k = 0; k < 4 && inside; k++) inside = eid[ny[k]][nx[k]] == e && rank[ny[k]][nx[k]] == rank[y][x];
                    if (!inside) continue;
                    uint32_t me = col[y][x];
                    uint32_t c[4];
                    for (int k = 0; k < 4; k++) c[k] = col[ny[k]][nx[k]];
                    /* the colour on two perpendicular sides (left / right with up / down) */
                    uint32_t d = 0;
                    unsigned n = 0;
                    for (int h = 0; h < 2 && !n; h++)
                        for (int v = 2; v < 4 && !n; v++)
                            if (c[h] == c[v] && c[h] != me &&
                                col[ny[v]][nx[h]] == c[h]) {    /* and the corner between them: */
                                d = c[h];                       /* a step of a larger region, */
                                n = 2 + (c[1 - h] == d) + (c[5 - v] == d);   /* not a detail */
                            }
                    if (!n || n == 4) continue;                  /* n 4: a lone pixel, kept */
                    bool sprite = e >= 4;                       /* characters, objects: lighter */
                    row[x] = blend(d, me, n >= 3 ? (sprite ? 102 : 128) : (sprite ? 64 : 89));
                    continue;
                }
                unsigned n = 0, sum[3] = { 0, 0, 0 };
                for (int k = 0; k < 4; k++)
                    if (front[k]) {
                        uint32_t c = col[ny[k]][nx[k]];
                        sum[0] += (c >> 16) & 0xFF; sum[1] += (c >> 8) & 0xFF; sum[2] += c & 0xFF;
                        n++;
                    }
                uint32_t avg = 0xFF000000u | (sum[0] / n) << 16 | (sum[1] / n) << 8 | sum[2] / n;
                row[x] = blend(avg, col[y][x], n >= 3 ? 153 : 102);
            }
        }
        return;
    }
    unsigned k = (unsigned)smoothing, hw = width * k, hh = lines * k;
    static lp big[NMD_FB_HEIGHT * 2 * NMD_FB_WIDTH * 2];      /* 4x: 2x, then 2x of it */
    static lp out[4][NMD_FB_HEIGHT * 4 * NMD_FB_WIDTH * 4];
    static const lp none;
    for (int l = 0; l < 4; l++) {
        if (!lay_used[l]) continue;                     /* empty all frame: not scaled */
        if (k == 4) {
            epx(&lay[l][0][0], NMD_FB_WIDTH, width, lines, big, width * 2, 2);
            epx(big, width * 2, width * 2, lines * 2, out[l], hw, 2);
        } else epx(&lay[l][0][0], NMD_FB_WIDTH, width, lines, out[l], hw, k);
    }
    for (unsigned y = 0; y < hh; y++) {
        unsigned sy = y / k;
        uint32_t *row = nmd_fb_hi + y * hw;
        if (lay_kind[sy]) {
            for (unsigned x = 0; x < hw; x++) row[x] = nmd_fb[sy * NMD_FB_WIDTH + x / k];
            continue;
        }
        for (unsigned x = 0; x < hw; x++) {
            unsigned sx = x / k;
            if (sx < lay_blank[sy][0] || sx >= width - lay_blank[sy][1]) {
                row[x] = nmd_fb[sy * NMD_FB_WIDTH + sx];
                continue;
            }
            size_t i = (size_t)y * hw + x;
            row[x] = compose_lp(lay_used[0] ? &out[0][i] : &none, lay_used[1] ? &out[1][i] : &none,
                                lay_used[2] ? &out[2][i] : &none, lay_used[3] ? &out[3][i] : &none,
                                lay_backdrop[sy]);
        }
    }
    hi_scale = k; hi_width = hw; hi_height = hh;
}

void nmd_render_finish(void) { finish(); }

const uint32_t *render_picture(int *width, int *height, unsigned *stride)
{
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

void vdp_render_line(unsigned line)
{
    if (line >= NMD_FB_HEIGHT || NMD.cfg.no_render) return;
    uint32_t *row = nmd_fb + line * NMD_FB_WIDTH;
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
    draw_plane(line, 1, b, width);
    draw_plane(line, 0, a, width);
    draw_window(line, a, width);
    draw_sprites(line, s, pack ? s2 : NULL, width);
    if (smoothing) keep_layers(line, width, b, a, s, pack ? s2 : NULL, backdrop);
    if (pack) compose_blended(row, width, a, b, s, s2, backdrop);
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
    unsigned side = wide_off(width);                    /* past the ends: black */
    unsigned bl = NMD.wide_blank[0] < side ? NMD.wide_blank[0] : side;
    unsigned br = NMD.wide_blank[1] < side ? NMD.wide_blank[1] : side;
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
