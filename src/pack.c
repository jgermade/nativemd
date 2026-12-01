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
 * VRAM write path needs to know about packs).
 */
#include <stdlib.h>
#include <string.h>

#include "internal.h"

typedef struct pack_entry {
    uint8_t  pattern[32];
    int      palette;           /* 0-3, or -1: any line */
    uint8_t  alpha[16];         /* by the pixel's colour index (0-255); an image: [0] for all */
    bool     has_image;
    bool     has_pattern;
    uint8_t  repl[32];          /* has_pattern: the pattern drawn instead (4 bits a pixel) */
    uint8_t  hblend;            /* layers (NMD_PACK_*) where the picture is blended across columns */
    uint32_t image[64];         /* 0xAARRGGBB, row-major, unflipped */
} pack_entry;

static pack_entry *entries;
static size_t count, cap;

typedef struct tile_slot {
    uint8_t pattern[32];
    bool    valid;
    const pack_entry *line[4];  /* resolved per palette line */
} tile_slot;
static tile_slot slots[2048];

bool nmd_pack_active(void) { return count != 0; }

static void invalidate(void) { memset(slots, 0, sizeof slots); }

static pack_entry *add(const uint8_t pattern[32], int palette)
{
    if (palette < -1 || palette > 3) palette = -1;
    for (size_t i = 0; i < count; i++)                  /* the same key: replaced */
        if (entries[i].palette == palette && !memcmp(entries[i].pattern, pattern, 32)) return &entries[i];
    if (count == cap) {
        size_t n = cap ? cap * 2 : 64;
        pack_entry *e = realloc(entries, n * sizeof *e);
        if (!e) nmd_fatal("out of memory (art pack)");
        entries = e;
        cap = n;
    }
    pack_entry *e = &entries[count++];
    memset(e, 0, sizeof *e);
    memcpy(e->pattern, pattern, 32);
    e->palette = palette;
    memset(e->alpha, 255, sizeof e->alpha);
    return e;
}

void nmd_pack_alpha(const uint8_t pattern[32], int palette, uint8_t alpha)
{
    pack_entry *e = add(pattern, palette);
    memset(e->alpha, alpha, sizeof e->alpha);
    invalidate();
}

void nmd_pack_hblend(const uint8_t pattern[32], int palette, unsigned layers)
{
    pack_entry *e = add(pattern, palette);
    e->hblend = (uint8_t)(layers & NMD_PACK_ALL);
    invalidate();
}

void nmd_pack_alphas(const uint8_t pattern[32], int palette, const uint8_t alpha[16])
{
    pack_entry *e = add(pattern, palette);
    memcpy(e->alpha, alpha, sizeof e->alpha);
    invalidate();
}

void nmd_pack_image(const uint8_t pattern[32], int palette, const uint32_t argb[64])
{
    pack_entry *e = add(pattern, palette);
    e->has_image = true;
    memcpy(e->image, argb, sizeof e->image);
    invalidate();
}

void nmd_pack_clear(void)
{
    free(entries);
    entries = NULL;
    count = cap = 0;
    invalidate();
}

static const pack_entry *find(const uint8_t *pattern, int palette)
{
    const pack_entry *any = NULL;
    for (size_t i = 0; i < count; i++) {
        if (memcmp(entries[i].pattern, pattern, 32)) continue;
        if (entries[i].palette == palette) return &entries[i];
        if (entries[i].palette < 0) any = &entries[i];
    }
    return any;
}

/* The entry for VRAM tile `tile` drawn with palette line `palette`, or NULL. */
const pack_entry *pack_lookup(unsigned tile, unsigned palette)
{
    tile &= 0x7FF;
    const uint8_t *pat = NMD.vdp.vram + tile * 32;
    tile_slot *s = &slots[tile];
    if (!s->valid || memcmp(s->pattern, pat, 32)) {
        memcpy(s->pattern, pat, 32);
        for (int p = 0; p < 4; p++) s->line[p] = find(pat, p);
        s->valid = true;
    }
    return s->line[palette & 3];
}

uint8_t pack_entry_alpha(const pack_entry *e, unsigned index) { return e->alpha[index & 15]; }

bool pack_entry_has_image(const pack_entry *e) { return e->has_image; }

/* The colour index at (row, col) of the stored tile: the replacement pattern's, else p. */
unsigned pack_entry_index(const pack_entry *e, unsigned p, unsigned row, unsigned col)
{
    if (!e->has_pattern) return p;
    uint8_t b = e->repl[(row & 7) * 4 + ((col & 7) >> 1)];
    return (col & 1) ? (b & 0x0Fu) : (b >> 4u);
}

void nmd_pack_pattern(const uint8_t pattern[32], int palette, const uint8_t replacement[32])
{
    pack_entry *e = add(pattern, palette);
    e->has_pattern = true;
    memcpy(e->repl, replacement, 32);
    invalidate();
}
unsigned pack_entry_hblend(const pack_entry *e) { return e->hblend; }

/* The image's pixel at (row, col) of the unflipped tile (an entry with an image). */
uint32_t pack_entry_pixel(const pack_entry *e, unsigned row, unsigned col)
{
    return e->image[(row & 7) * 8 + (col & 7)];
}
