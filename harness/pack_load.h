/* pack_load.h - an art pack from a directory (docs/mods.md, "Art overrides", kind A). */
#ifndef NMD_HARNESS_PACK_LOAD_H
#define NMD_HARNESS_PACK_LOAD_H

#include <stdbool.h>

/*
 * Reads DIR/pack.txt and registers its entries (nmd_pack_alpha / nmd_pack_image), after
 * nmd_init. One entry a line; '#' starts a comment:
 *
 *   alpha PATTERN LINE ALPHA            the tile's own colours at ALPHA (0-255)
 *   alphas PATTERN LINE A0 .. A15       the same, one alpha per colour index 0-15
 *   pattern PATTERN LINE REPLACEMENT    the tile drawn with REPLACEMENT's pixels (64 hex)
 *   hblend PATTERN LINE [LAYERS]        the picture blended across columns where the tile is,
 *                                       in LAYERS (letters A, B, S(prites), W(indow); all)
 *   image PATTERN LINE FILE X Y [ALPHA] the 8x8 pixels of FILE (PNG, with or without alpha)
 *                                       at (X, Y), times ALPHA (default 255)
 *
 * PATTERN: the tile's 32 bytes as 64 hex digits (as in VRAM: 4 bits a pixel, row by row);
 * LINE: the palette line 0-3, or '*' for any. False (with a message) on an error.
 */
bool nmd_pack_load(const char *dir);

#endif
