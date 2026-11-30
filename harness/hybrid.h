/*
 * hybrid.h - run a ROM on the engine in hybrid mode (docs/harness.md,
 * "Hybrid execution"). A game's runner calls nmd_hybrid_main() with its
 * routine table: routines with C run as C, all others as original code.
 * With an empty table this is nmd-hybrid: the starting point of a
 * decompilation. Comparing the trace of a run with some C against a run
 * with none checks the C on the engine's own timing.
 *
 * Usage: PROGRAM ROM --frames N --idle START:END [--sym FILE] [--input FILE]
 *                [--trace FILE] [--state-out FILE] [--max-cycles N] [--wav FILE] [--no-c]
 *
 * --no-c runs the game with none of its 68000 C (the original code everywhere) but with its
 * Z80 program and chips: the run to compare the C against when the game has a Z80 program
 * (nmd-hybrid, with no game, has no Z80 program and so no DAC).
 */
#ifndef NMD_HARNESS_HYBRID_H
#define NMD_HARNESS_HYBRID_H

#include "nativemd/nativemd.h"

int nmd_hybrid_main(int argc, char **argv, const nmd_game *game);

#endif
