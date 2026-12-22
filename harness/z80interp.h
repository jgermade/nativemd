/*
 * z80interp.h - the original Z80 program, interpreted: the reference for a game's Z80 C.
 *
 * Runs the program in Z80 RAM instruction by instruction against the contract itself
 * (z80.h): data accesses through z80_rd / z80_wr (traced like the C's), time through
 * z80_delay with every instruction's cycles. The same frames, 68000 and chips, so the
 * two programs' traces can be compared.
 */
#ifndef NATIVEMD_Z80INTERP_H
#define NATIVEMD_Z80INTERP_H

#include "nativemd/nativemd.h"

/* A game's Z80 routine table (one entry, 0000) that runs the original program. */
extern const nmd_z80_routine nmd_z80_original[1];

/* The addresses executed since the program started, for coverage (8 KB, 1 = executed). */
const uint8_t *nmd_z80_original_coverage(void);

#endif /* NATIVEMD_Z80INTERP_H */
