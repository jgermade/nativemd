/*
 * z80.h - Z80 side of the nativemd contract.
 *
 * The sound driver (usually a blob copied into Z80 RAM by the 68000) is
 * decompiled to C against this header, the same way the 68000 program is
 * written against machine.h. Draft: contract 0.x, not frozen.
 *
 * Z80 memory map as seen by z80_rd / z80_wr:
 *   0000-1FFF  Z80 RAM (8 KB), mirrored at 2000-3FFF
 *   4000-4003  YM2612 (address/data, part I and II)
 *   6000       bank register (serial, 9 writes of bit 0)
 *   7F11       SN76489 PSG
 *   8000-FFFF  window into the 68000 bus (32 KB, selected by the bank)
 */
#ifndef NATIVEMD_Z80_H
#define NATIVEMD_Z80_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct z80_regs {
    uint8_t  a, f, b, c, d, e, h, l;
    uint8_t  a_, f_, b_, c_, d_, e_, h_, l_; /* shadow set */
    uint16_t ix, iy, sp;
    uint8_t  i, r;
    bool     iff1, iff2;
    uint8_t  im;
} z80_regs;

extern z80_regs Z80;

uint8_t z80_rd(uint16_t addr);
void    z80_wr(uint16_t addr, uint8_t value);

/*
 * Time. The Z80 program runs in its own coroutine with its own clock (Z80 cycles,
 * master clock / 15), started at the routine for 0000 when the 68000 releases the
 * Z80's reset. Its code takes no time except what it declares:
 *   z80_delay(n)       n Z80 cycles pass (what the original's instructions take,
 *                      where timing matters: a sample loop's period);
 *   z80_wait_until     cond(user) is polled, time passing, until it is true;
 *   z80_wait_vblank    until the next frame's start (the Z80 interrupt, raised at
 *                      VBlank; its handler at 0038 runs first if IFF1 is set and
 *                      the interrupt mode is 1).
 * The interrupt is taken inside these calls, as soon as IFF1 is set: its line is held
 * for a scanline (228 cycles), so a program that disables it for less only delays it.
 * The handler returns with the registers of Z80 as they were (EI; RETI); what it means
 * to change in the interrupted program goes in the game's own variables.
 * The Z80's writes to the YM2612 and the PSG reach the chips at its clock. The
 * 68000's code has no elapsed time: the Z80 sees its writes to Z80 RAM as made at
 * the start of the frame (docs/contract.md, "Z80").
 */
void z80_delay(unsigned cycles);
void z80_wait_until(bool (*cond)(void *user), void *user);
void z80_wait_vblank(void);
/* Z80 cycles since the start of the current frame. */
unsigned z80_cycles(void);

/*
 * True when the program was started at 0000 by a restored state (nmd_state_load) and not
 * by a reset: its RAM is as the state had it, and a program that keeps its data there can
 * go on from it instead of starting over (its registers and its place are not saved). This
 * frame's interrupt is due: a program that enables it at once misses none.
 */
bool z80_restored(void);

/* Routines reached by address inside Z80 space (jump tables, RST vectors). */
typedef void (*z80_routine_fn)(void);
void z80_call_routine(uint16_t addr);
void z80_jump_routine(uint16_t addr); /* caller must return right after */

#ifdef __cplusplus
}
#endif

#endif /* NATIVEMD_Z80_H */
