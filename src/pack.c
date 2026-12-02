/*
 * pack.c - art packs: the renderer draws some 8x8 tiles differently (docs/mods.md, "Art
 * overrides", kind A). An entry is keyed by a tile's pattern (its 32 bytes, 4 bits a pixel)
 * and optionally a palette line; it gives either a replacement image (8x8 true colour with
 * alpha) or only an alpha for the tile's own colours (one per colour index: a sprite's
 * highlights can stay opaque while its body is see-through). Nothing here is machine state: VRAM,
 * CRAM and the game are untouched, only the picture differs. With no entry registered the
 * renderer takes its original path.
 *
 * Lookups go through a cache of the 2048 VRAM tiles: each slot remembers the pattern it was
 * resolved for and is re-resolved when VRAM holds another one (a 32-byte comparison, so no
 * VRAM write path needs to know about packs). Only a new entry makes every slot resolve
 * again: an entry's content changed in place (an animation's next image) keeps its key, so
 * the slots that point at it stay right.
 */
#include <stdlib.h>
#include <string.h>

#include "internal.h"

typedef struct pack_entry {
    uint8_t  pattern[32];
    int      palette;           /* 0-3, or -1: any line */
    int      flip;              /* 0-3 (bit 0 H, bit 1 V, as drawn), or -1: any */
    uint8_t  alpha[16];         /* by the pixel's colour index (0-255); an image: [0] for all */
    bool     has_image;
    bool     has_pattern;
    uint8_t  repl[4][32];       /* has_pattern: the pattern(s) drawn instead (4 bits a pixel) */
    uint8_t  variants;          /* how many (1-4): a cell picks one by its place */
    bool     by_column;         /* the place is the cell's column only (a column of cells: one variant) */
    bool     has_signal;        /* column signal: the colour from signal[], by plane position */
    uint16_t signal_mask;       /* the tile's colour indices it replaces (bit i: index i) */
    bool     has_streaks;       /* drops drawn over it (nmd_pack_streaks) */
    uint32_t streak_head, streak_tail;   /* 0xAARRGGBB at a drop's head and its tail's end */
    uint8_t  signal[8][32];
    uint8_t  hblend;            /* layers (NMD_PACK_*) where the picture is blended across columns */
    uint32_t image[64];         /* 0xAARRGGBB, row-major, unflipped */
} pack_entry;

static pack_entry *entries;
static size_t count, cap;

typedef struct tile_slot {
    uint8_t  pattern[32];
    uint32_t gen;               /* resolved at this generation (0: never) */
    const pack_entry *e[4][4];  /* resolved per palette line and flip */
} tile_slot;
static tile_slot slots[2048];
static uint32_t generation = 1;  /* bumped by every change: slots resolve again (no clearing) */
static int select_flip = -1;     /* nmd_pack_select_flip */

bool nmd_pack_active(void) { return count != 0; }

static void invalidate(void) { generation++; }

void nmd_pack_select_flip(int flip) { select_flip = flip < 0 || flip > 3 ? -1 : flip; }

static pack_entry *add(const uint8_t pattern[32], int palette)
{
    if (palette < -1 || palette > 3) palette = -1;
    for (size_t i = 0; i < count; i++)                  /* the same key: replaced */
        if (entries[i].palette == palette && entries[i].flip == select_flip &&
            !memcmp(entries[i].pattern, pattern, 32)) return &entries[i];
    if (count == cap) {
        size_t n = cap ? cap * 2 : 64;
        pack_entry *e = realloc(entries, n * sizeof *e);
        if (!e) nmd_fatal("out of memory (art pack)");
        entries = e;
        cap = n;
    }
    pack_entry *e = &entries[count++];
    invalidate();                                       /* a new key (and maybe moved entries) */
    memset(e, 0, sizeof *e);
    memcpy(e->pattern, pattern, 32);
    e->palette = palette;
    e->flip = select_flip;
    memset(e->alpha, 255, sizeof e->alpha);
    return e;
}

void nmd_pack_alpha(const uint8_t pattern[32], int palette, uint8_t alpha)
{
    pack_entry *e = add(pattern, palette);
    memset(e->alpha, alpha, sizeof e->alpha);
}

void nmd_pack_hblend(const uint8_t pattern[32], int palette, unsigned layers)
{
    pack_entry *e = add(pattern, palette);
    e->hblend = (uint8_t)(layers & NMD_PACK_ALL);
}

void nmd_pack_alphas(const uint8_t pattern[32], int palette, const uint8_t alpha[16])
{
    pack_entry *e = add(pattern, palette);
    memcpy(e->alpha, alpha, sizeof e->alpha);
}

void nmd_pack_image(const uint8_t pattern[32], int palette, const uint32_t argb[64])
{
    pack_entry *e = add(pattern, palette);
    e->has_image = argb != NULL;                        /* NULL: the entry's image dropped */
    if (argb) memcpy(e->image, argb, sizeof e->image);
}

void nmd_pack_clear(void)
{
    free(entries);
    entries = NULL;
    count = cap = 0;
    invalidate();                                       /* every slot's entry gone */
}

/* The best entry for a pattern drawn with a palette line and a flip: the exact line over
 * any line, then the exact flip over any flip. */
static const pack_entry *find(const uint8_t *pattern, int palette, int flip)
{
    /* A blank tile (every pixel index 0) is shared by everything (the planes' empty cells,
     * sprites' gaps): never overridden, else an entry for an art's blank tile would take
     * every empty cell on screen through the pack's slow path. */
    static const uint8_t blank[32];
    if (!memcmp(pattern, blank, 32)) return NULL;
    const pack_entry *best = NULL;
    int best_score = 0;
    for (size_t i = 0; i < count; i++) {
        const pack_entry *e = &entries[i];
        if (memcmp(e->pattern, pattern, 32)) continue;
        int ps = e->palette == palette ? 2 : e->palette < 0 ? 1 : 0;
        int fs = e->flip == flip ? 2 : e->flip < 0 ? 1 : 0;
        int score = ps && fs ? ps * 4 + fs : 0;
        if (score > best_score) { best = e; best_score = score; }
    }
    return best;
}

/* The entry for VRAM tile `tile` drawn with palette line `palette` and flip `flip` (bit 0
 * H, bit 1 V), or NULL. */
const pack_entry *pack_lookup(unsigned tile, unsigned palette, unsigned flip)
{
    tile &= 0x7FF;
    const uint8_t *pat = NMD.vdp.vram + tile * 32;
    tile_slot *s = &slots[tile];
    if (s->gen != generation || memcmp(s->pattern, pat, 32)) {
        memcpy(s->pattern, pat, 32);
        for (int p = 0; p < 4; p++)
            for (int f = 0; f < 4; f++) s->e[p][f] = find(pat, p, f);
        s->gen = generation;
    }
    return s->e[palette & 3][flip & 3];
}

uint8_t pack_entry_alpha(const pack_entry *e, unsigned index) { return e->alpha[index & 15]; }

bool pack_entry_has_image(const pack_entry *e) { return e->has_image; }

/* The colour index at (row, col) of the stored tile: the replacement pattern's, else p. */
/* A plane cell's place (cx | cy << 8 | layer << 16) hashed: which variant it draws. */
static unsigned place_hash(unsigned place, bool by_column)
{
    uint32_t cx = place & 0xFF, cy = by_column ? 0 : (place >> 8) & 0xFF, w = place >> 16;
    uint32_t h = cx * 0x9E3779B1u ^ cy * 0x85EBCA77u ^ w * 0xC2B2AE3Du;
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12;
    return h;
}

static uint8_t column_offset[2][512];                   /* nmd_pack_column_offsets, per plane */

unsigned pack_entry_index(const pack_entry *e, unsigned p, unsigned row, unsigned col, unsigned place, int ax, int ay)
{
    if (e->has_signal && ax >= 0 && (e->signal_mask >> (p & 15)) & 1) {   /* a plane pixel (ax, ay): the column's signal */
        unsigned w = (place >> 16) & 1;
        return e->signal[ax & 7][((unsigned)ay + column_offset[w][ax & 511]) & 31];
    }
    if (!e->has_pattern) return p;
    unsigned v = e->variants > 1 ? place_hash(place, e->by_column) % e->variants : 0;
    uint8_t b = e->repl[v][(row & 7) * 4 + ((col & 7) >> 1)];
    return (col & 1) ? (b & 0x0Fu) : (b >> 4u);
}

void nmd_pack_pattern(const uint8_t pattern[32], int palette, const uint8_t replacement[32])
{
    pack_entry *e = add(pattern, palette);
    e->has_pattern = true;
    e->variants = 1;
    memcpy(e->repl[0], replacement, 32);
}

void nmd_pack_pattern_variants(const uint8_t pattern[32], int palette, int n, const uint8_t replacements[][32])
{
    if (n < 1) return;
    if (n > 4) n = 4;
    pack_entry *e = add(pattern, palette);
    e->has_pattern = true;
    e->variants = (uint8_t)n;
    for (int i = 0; i < n; i++) memcpy(e->repl[i], replacements[i], 32);
}

void nmd_pack_column_signal(const uint8_t pattern[32], int palette, const uint8_t signal[8][32])
{
    pack_entry *e = add(pattern, palette);
    e->has_signal = signal != NULL;
    e->signal_mask = 0xFFFF;
    if (signal) memcpy(e->signal, signal, sizeof e->signal);
}

void nmd_pack_column_signal_mask(const uint8_t pattern[32], int palette, uint16_t mask)
{
    pack_entry *e = add(pattern, palette);
    e->signal_mask = mask;
}

void nmd_pack_column_offsets(int plane, const uint8_t offsets[512])
{
    if (plane == 0 || plane == 1) memcpy(column_offset[plane], offsets, 512);
}

/* Streaks: drops running down plane columns (nmd_pack_streak_state). */
static uint16_t streak_y[2][512][16];
static uint8_t streak_len[2][512][16], streak_n[2];
static unsigned plane_height[2] = { 256, 256 };

void nmd_pack_streaks(const uint8_t pattern[32], int palette, uint32_t head_argb, uint32_t tail_argb)
{
    pack_entry *e = add(pattern, palette);
    e->has_streaks = head_argb || tail_argb;
    e->streak_head = head_argb;
    e->streak_tail = tail_argb;
}

void nmd_pack_streak_state(int plane, int per_column, const uint16_t *head, const uint8_t *length)
{
    if ((plane != 0 && plane != 1) || per_column < 0) return;
    if (per_column > 16) per_column = 16;
    streak_n[plane] = (uint8_t)per_column;
    for (int x = 0; x < 512; x++)
        for (int k = 0; k < per_column; k++) {
            streak_y[plane][x][k] = head[x * per_column + k];
            streak_len[plane][x][k] = length[x * per_column + k];
        }
}

void pack_set_plane_height(unsigned plane, unsigned pixels) { plane_height[plane & 1] = pixels ? pixels : 256; }

/* A drop over the plane pixel (ax, ay) (place >> 16: the plane): its colour (0xAARRGGBB),
 * or 0. The head is at the drop's y; its tail runs up `length` pixels, colour and alpha
 * going linearly from the head's to the tail's. */
uint32_t pack_entry_streak(const pack_entry *e, unsigned place, int ax, int ay)
{
    if (!e->has_streaks || ax < 0) return 0;
    unsigned w = (place >> 16) & 1, h = plane_height[w];
    uint32_t best = 0;
    unsigned best_a = 0;
    for (int k = 0; k < streak_n[w]; k++) {
        unsigned len = streak_len[w][ax & 511][k];
        if (!len) continue;
        unsigned d = ((unsigned)streak_y[w][ax & 511][k] + h - (unsigned)ay) % h;   /* rows above the head */
        if (d >= len) continue;
        uint32_t c = 0;
        for (int sh = 0; sh < 32; sh += 8) {
            unsigned a = (e->streak_head >> sh) & 0xFF, b = (e->streak_tail >> sh) & 0xFF;
            c |= (uint32_t)((a * (len - d) + b * d) / len) << sh;
        }
        if ((c >> 24) > best_a) { best = c; best_a = c >> 24; }
    }
    return best;
}

void nmd_pack_variants_by_column(const uint8_t pattern[32], int palette, bool on)
{
    pack_entry *e = add(pattern, palette);
    e->by_column = on;
}
unsigned pack_entry_hblend(const pack_entry *e) { return e->hblend; }

/* The image's pixel at (row, col) of the unflipped tile (an entry with an image). */
uint32_t pack_entry_pixel(const pack_entry *e, unsigned row, unsigned col)
{
    return e->image[(row & 7) * 8 + (col & 7)];
}
