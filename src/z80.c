/*
 * z80.c - Z80 memory, bus arbitration and the 68000 window.
 *
 * Z80 RAM, BUSREQ/RESET, the bank register, z80_rd/z80_wr, the YM2612 and PSG ports
 * (latched for state files, passed on to sound.c), and the Z80 program's coroutine:
 *
 * The Z80 runs once per frame, after the 68000's frame and VINT, from its clock's
 * position to the end of the frame, generating sound up to its clock as it goes. It
 * does not run in a frame that ends with the 68000 holding its bus or its reset; a
 * reset asserted at any point restarts it at 0000 when it runs next.
 */
#include <stdio.h>
#include <string.h>

#include "internal.h"
#include "coro.h"

#define Z (NMD.z80)

z80_regs Z80;

static nmd_coro *z80_coro;
static bool      in_z80;       /* the Z80 coroutine is running */

#define Z80_STACK_SIZE (256u * 1024u)
#define Z80_POLL_CYCLES 64u     /* time a z80_wait_until poll takes */
#define Z80_IRQ_CYCLES  228u    /* the interrupt line is held for a scanline */

static unsigned  irq_left;     /* cycles the interrupt line stays held; 0: not raised */
static bool      restored;     /* started by a restored state, not by a reset */

void z80_reset_state(void)
{
    coro_destroy(z80_coro);
    z80_coro = NULL;
    memset(&Z, 0, sizeof Z);
    memset(&Z80, 0, sizeof Z80);
    Z.reset = true;  /* the Z80 starts held in reset */
    Z.restart = true;
    irq_left = 0;
    restored = false;
}

void z80_state_restored(void)
{
    Z.restart = true;                             /* its program starts over at 0000 */
    restored = true;
}

bool z80_restored(void) { return restored; }

/* Master clocks into the frame for a Z80 access; -1 (no clock) for the 68000's. */
static int32_t z80_now(void)
{
    return in_z80 ? (int32_t)Z.clock : -1;
}

/* ------------------------------------------------------------------------ */
/* Shared devices                                                            */
/* ------------------------------------------------------------------------ */

/* Status: timer flags as of the last generated sample; busy always reads 0. */
static uint8_t ym_read(void)
{
    if (in_z80) sound_advance_to(Z.clock);
    return ym2612_status();
}

static void ym_write(unsigned port, uint8_t v, int32_t when)
{
    unsigned part = (port >> 1) & 1;
    if (port & 1) Z.ym_reg[part][Z.ym_addr[part]] = v;
    else          Z.ym_addr[part] = v;
    sound_ym_write(port, v, when);
}

static void psg_write_at(uint8_t v, int32_t when)
{
    Z.psg_last = v;
    sound_psg_write(v, when);
}

void psg_write(uint8_t v)
{
    psg_write_at(v, -1);
}

static void bank_write(uint8_t v)
{
    /* Serial: each write shifts bit 0 into A15..A23 (LSB first). */
    Z.bank = (Z.bank >> 1) | ((uint32_t)(v & 1) << 23);
    Z.bank &= 0xFF8000;
}

/* ------------------------------------------------------------------------ */
/* 68000 side                                                                */
/* ------------------------------------------------------------------------ */

static void require_bus(uint32_t addr, const char *what)
{
    /* Policy: the 68000 must hold BUSREQ. (Access while only in reset: to verify.) */
    if (!Z.busreq)
        nmd_fatal("68k %s Z80 space %06X without holding the Z80 bus", what, addr);
}

uint8_t z80_area_rd8(uint32_t addr)
{
    require_bus(addr, "read8 from");
    uint16_t a = (uint16_t)(addr & 0x7FFF);
    if (a < 0x4000) return Z.ram[a & 0x1FFF];
    if (a < 0x6000) return ym_read();
    nmd_fatal("68k read8 from unsupported Z80-space address %06X", addr);
    return 0;
}

void z80_area_wr8(uint32_t addr, uint8_t v)
{
    require_bus(addr, "write8 to");
    uint16_t a = (uint16_t)(addr & 0x7FFF);
    if (a < 0x4000)        { Z.ram[a & 0x1FFF] = v; return; }
    if (a < 0x6000)        { ym_write(a & 3, v, -1); return; }
    if (a < 0x6100)        { bank_write(v); return; }
    if (a == 0x7F11)       { psg_write(v); return; }
    nmd_fatal("68k write8 to unsupported Z80-space address %06X <- %02X", addr, v);
}

uint16_t z80_ctrl_rd16(uint32_t addr)
{
    if (addr == HW_Z80_BUSREQ) {
        /* Bit 0 (bit 8 of the word) reads 0 when the bus is granted. Grant is immediate. */
        return Z.busreq ? 0x0000 : 0x0100;
    }
    return 0x0000; /* reset register reads are undefined; return 0 */
}

void z80_ctrl_wr16(uint32_t addr, uint16_t v)
{
    bool bit = (v & 0x0100) != 0;
    if (addr == HW_Z80_BUSREQ) {
        Z.busreq = bit;
        sound_bus_held(bit);
    }
    else {
        Z.reset = !bit;                         /* write 0 = assert reset */
        if (Z.reset) { Z.restart = true; restored = false; }
    }
}

/* ------------------------------------------------------------------------ */
/* Z80 side (contract z80.h)                                                 */
/* ------------------------------------------------------------------------ */

uint8_t z80_rd(uint16_t addr)
{
    uint8_t v;
    if (addr < 0x4000)        v = Z.ram[addr & 0x1FFF];
    else if (addr < 0x6000)   v = ym_read();
    else if (addr >= 0x8000) {
        if (Z.busreq) nmd_fatal("Z80 read from 68k window while the 68k holds the Z80 bus");
        uint32_t a = Z.bank | (addr & 0x7FFF);
        if (a >= 0xA00000 && a <= 0xA0FFFF) nmd_fatal("Z80 window access to Z80 space %06X", a);
        uint16_t w = nmd_bus_rd16_raw(a & ~1u);
        v = (addr & 1) ? (uint8_t)w : (uint8_t)(w >> 8);
    } else {
        nmd_fatal("Z80 read from unsupported address %04X", addr);
        v = 0;
    }
    nmd_trace_access(NMD_TRACE_Z80, false, 8, addr, v);
    return v;
}

void z80_wr(uint16_t addr, uint8_t v)
{
    nmd_trace_access(NMD_TRACE_Z80, true, 8, addr, v);
    if (addr < 0x4000)        { Z.ram[addr & 0x1FFF] = v; return; }
    if (addr < 0x6000)        { ym_write(addr & 3, v, z80_now()); return; }
    if (addr < 0x6100)        { bank_write(v); return; }
    if (addr == 0x7F11)       { psg_write_at(v, z80_now()); return; }
    if (addr >= 0x8000)
        nmd_fatal("Z80 write to 68k window (%04X <- %02X) is not supported yet", addr, v);
    nmd_fatal("Z80 write to unsupported address %04X <- %02X", addr, v);
}

/* ------------------------------------------------------------------------ */
/* Scheduling                                                                */
/* ------------------------------------------------------------------------ */

static z80_routine_fn find_z80_routine(uint16_t addr)
{
    const nmd_game *g = NMD.game;
    for (size_t i = 0; g && i < g->z80_routine_count; i++)
        if (g->z80_routines[i].addr == addr) return g->z80_routines[i].fn;
    return NULL;
}

static const char *z80_routine_name(uint16_t addr)
{
    const nmd_game *g = NMD.game;
    for (size_t i = 0; g && i < g->z80_routine_count; i++)
        if (g->z80_routines[i].addr == addr && g->z80_routines[i].name) return g->z80_routines[i].name;
    return "?";
}

static void z80_entry(void)
{
    z80_call_routine(0x0000);
    /* A Z80 program never returns; if its C does, the Z80 idles (HALT) until reset. */
    for (;;) z80_wait_vblank();
}

/*
 * The interrupt raised at the frame's start, once the program has it enabled: the line is
 * held for a scanline, so a short stretch with it disabled (a sample's write) only delays it.
 */
static void take_interrupt(void)
{
    while (irq_left && Z80.iff1 && Z80.im == 1) {
        irq_left = 0;
        z80_regs saved = Z80;
        Z80.iff1 = Z80.iff2 = false;
        bool polling = nmd_trace_poll_active_bus(NMD_TRACE_Z80);
        if (polling) nmd_trace_poll_pause_bus(NMD_TRACE_Z80);   /* the handler's reads are not polls */
        if (nmd_trace_enabled()) nmd_trace_comment("z80 irq");
        z80_call_routine(0x0038);
        if (polling) nmd_trace_poll_resume_bus(NMD_TRACE_Z80);
        Z80 = saved;                              /* EI; RETI */
    }
}

/* Back to the scheduler until the next frame, resuming at `clock`, the interrupt raised. */
static void yield_frame(uint32_t clock)
{
    Z.clock = sound_frame_clocks();               /* the rest of this frame has passed */
    in_z80 = false;
    coro_yield(z80_coro);
    in_z80 = true;
    Z.clock = sound_z80_advance(0, clock);            /* the 68000's holds of this frame */
    irq_left = Z80_IRQ_CYCLES;
}

void z80_delay(unsigned cycles)
{
    if (!in_z80) nmd_fatal("z80_delay called outside the Z80 program");
    uint32_t frame = sound_frame_clocks();
    irq_left = irq_left > cycles ? irq_left - cycles : 0;
    Z.clock = sound_z80_advance(Z.clock, cycles * 15u);
    while (Z.clock >= frame) yield_frame(Z.clock - frame);
    take_interrupt();
}

unsigned z80_cycles(void) { return Z.clock / 15u; }

void z80_wait_until(bool (*cond)(void *user), void *user)
{
    if (!in_z80) nmd_fatal("z80_wait_until called outside the Z80 program");
    nmd_trace_poll_begin_bus(NMD_TRACE_Z80);
    while (!cond(user)) z80_delay(Z80_POLL_CYCLES);   /* the Z80 takes no interrupt in between */
    nmd_trace_poll_end_bus(NMD_TRACE_Z80);
}

void z80_wait_vblank(void)
{
    if (!in_z80) nmd_fatal("z80_wait_vblank called outside the Z80 program");
    yield_frame(0);
    take_interrupt();
}

void z80_call_routine(uint16_t addr)
{
    z80_routine_fn fn = find_z80_routine(addr);
    if (!fn) nmd_fatal("z80_call_routine: no C for Z80 address %04X", addr);
    if (nmd_trace_enabled()) nmd_trace_comment("z80 call %04X %s", addr, z80_routine_name(addr));
    fn();
    if (nmd_trace_enabled()) nmd_trace_comment("z80 ret %04X", addr);
}

void z80_jump_routine(uint16_t addr)
{
    z80_routine_fn fn = find_z80_routine(addr);
    if (!fn) nmd_fatal("z80_jump_routine: no C for Z80 address %04X", addr);
    if (nmd_trace_enabled()) nmd_trace_comment("z80 jump %04X %s", addr, z80_routine_name(addr));
    fn();
}

/*
 * The Z80's part of a frame (machine.c, after VINT). A game without a Z80 routine for
 * 0000 has a Z80 that never runs: its program stays in Z80 RAM, silent.
 */
void z80_run_frame(void)
{
    if (Z.reset || !find_z80_routine(0x0000)) {
        Z.clock = 0;
        return;
    }
    if (Z.restart) {
        coro_destroy(z80_coro);
        memset(&Z80, 0, sizeof Z80);
        z80_coro = coro_create(z80_entry, Z80_STACK_SIZE);
        if (!z80_coro) nmd_fatal("out of memory creating the Z80 coroutine");
        Z.restart = false;
        Z.clock = 0;
        irq_left = restored ? Z80_IRQ_CYCLES : 0;     /* a state is of a frame's start, its interrupt due */
    }
    if (Z.busreq) return;                         /* held for the whole frame */
    Z.clock = sound_z80_advance(Z.clock, 0);
    in_z80 = true;
    coro_resume(z80_coro);
    in_z80 = false;
}

void z80_shutdown(void)
{
    coro_destroy(z80_coro);
    z80_coro = NULL;
    in_z80 = false;
}
