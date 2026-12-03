/*
 * oracle.h - the original 68000 code on Musashi, with the nativemd hardware
 * model behind it (docs/harness.md, "Oracle").
 *
 * Call nmd_init() first, then oracle_setup(). The oracle uses the engine's
 * machine (memory, VDP, I/O, Z80 area) and the engine's trace sink.
 */
#ifndef NMD_ORACLE_H
#define NMD_ORACLE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Reset Musashi, install callbacks, default filters (stack = 1 KB below the
 * initial SSP, no idle loop). */
void oracle_setup(void);

/*
 * Trace filters. Stack accesses are not traced: by default those between the current A7
 * and the initial SSP (the stack in use at that moment); oracle_set_stack() replaces that
 * with a fixed inclusive range. oracle_min_sp() is the lowest A7 seen since setup or
 * oracle_reset_min_sp(): RAM from there to the SSP may differ from the C's by design.
 */
void oracle_set_stack(uint32_t lo, uint32_t hi);        /* inclusive */
uint32_t oracle_min_sp(void);
void oracle_reset_min_sp(void);
void oracle_set_idle(uint32_t lo, uint32_t hi);         /* [lo, hi)  */
/* A loop where main code waits for something inside the frame ([lo, hi)): its repeated
 * reads collapsed in traces; in hybrid runs each pass after the first yields a display
 * line to the engine (wait_line, machine.h). */
void oracle_set_line_wait(uint32_t lo, uint32_t hi);

/* Symbols ("ADDRESS NAME" lines). resolve() accepts a name or a hex address;
 * *next receives the next symbol's address when there is one. */
bool oracle_load_syms(const char *path);
bool oracle_resolve(const char *text, uint32_t *addr, uint32_t *next, bool *has_next);

/* Frames mode inputs and outputs. */
void oracle_set_pad_script(const uint16_t (*script)[2], size_t frames);
void oracle_enable_coverage(void);
bool oracle_write_coverage(const char *path);
/* Save a state each time PC reaches addr (at most max per address) as
 * DIR/NAME.NNNN.nmds. */
bool oracle_add_capture(uint32_t addr, const char *name);
void oracle_set_capture(const char *dir, unsigned max_per_addr);
/* Keep only every N-th hit of each address (spreads samples over a long run). */
void oracle_set_capture_every(unsigned every);
unsigned oracle_captured(void);

/*
 * Reset and run with NTSC line timing until the RTE of the N-th VINT. With resume_pc
 * != 0 there is no reset: the run starts at resume_pc with the engine's registers and
 * state (a state saved at the end of a frames run, where the main code waits in its
 * idle loop: resume_pc is that loop).
 */
bool oracle_run_frames(uint64_t frames, uint32_t resume_pc);

/*
 * Lag frames of the last oracle_run_frames (needs an idle loop): VINTs taken
 * before the main code had polled the idle loop since the previous VINT. The
 * engine's timing model has none, so full-run comparisons diverge there.
 */
uint64_t oracle_lag_frames(uint64_t *first_vint);

/*
 * Run the original routine at addr from the current machine state and M68K
 * registers until it returns (RTS, or RTE when irq is true); M68K receives
 * the final registers. No interrupts; never diverts into C.
 */
bool oracle_call(uint32_t addr, bool irq, uint64_t max_cycles);

/* The HBlank status bit reads 1 while an HINT handler runs (contract, "VDP timing"): an
 * interrupt call of the HINT vector's handler sets it, on the oracle (oracle_call) and on
 * the C side (oracle_set_hblank, around the suite's call). */
bool oracle_is_hint_handler(uint32_t addr);
void oracle_set_hblank(bool on);

/*
 * Hybrid execution: routines without C run on Musashi; when that code reaches
 * an address that has C, the C runs instead (and returns as by RTS). An ASM
 * idle loop set with oracle_set_idle() yields to the engine (wait_vblank) on
 * its second pass. Installs itself as the engine's missing-routine handler.
 */
void oracle_install_hybrid(uint64_t max_cycles_per_slice);

/* "ignore" or "fatal" (the tools' --rom-writes option; nativemd.h, nmd_rom_writes). */
#include "nativemd/nativemd.h"
bool oracle_parse_rom_writes(const char *text, nmd_rom_writes *out);
/* --region: jp (domestic, NTSC 60 Hz), us (overseas, NTSC), eu (overseas, PAL 50 Hz). */
bool oracle_parse_region(const char *text, nmd_video *video, bool *overseas);

/*
 * nmd-oracle's command line (oracle_cli.c) for a game: the original 68000 code, the game's
 * Z80 program (its z80_routines) and chips; NULL for none (nmd-oracle). A game's runner
 * links it to give the oracle's full runs the game's Z80 (e.g. the DAC in --wav).
 */
int nmd_oracle_main(int argc, char **argv, const nmd_game *game);

#endif
