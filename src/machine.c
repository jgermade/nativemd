/*
 * machine.c - Machine lifetime, frame scheduler, interrupts, fatal errors.
 *
 * Scheduling model (docs/contract.md, "Execution model"):
 *   - The game's reset routine runs in a coroutine on the single host thread.
 *   - It runs until it reaches a wait point (wait_vblank / wait_until).
 *   - The engine then runs the active display (line loop, HINT), raises
 *     VBlank, runs the VINT handler, services chips, runs the Z80 program for
 *     the frame, generates the frame's sound, services the host, and resumes
 *     the game. Interrupts are therefore only taken at wait points.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "internal.h"
#include "coro.h"

nmd_machine NMD;

static nmd_coro *game_coro;
static nmd_fatal_handler fatal_handler;

#define GAME_STACK_SIZE (512u * 1024u)

/* ------------------------------------------------------------------------ */
/* Fatal errors                                                              */
/* ------------------------------------------------------------------------ */

void nmd_set_fatal_handler(nmd_fatal_handler handler) { fatal_handler = handler; }

void nmd_fatal(const char *fmt, ...)
{
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (nmd_trace_enabled()) nmd_trace_comment("fatal %s", msg);
    if (fatal_handler) fatal_handler(msg);
    fprintf(stderr, "nativemd: fatal: %s (frame %llu)\n", msg, (unsigned long long)NMD.frame);
    abort();
}

/* ------------------------------------------------------------------------ */
/* Lifetime                                                                  */
/* ------------------------------------------------------------------------ */

bool nmd_init(const nmd_config *cfg, const nmd_game *game, const uint8_t *rom, size_t rom_size)
{
    nmd_shutdown();
    if (!nmd_cart_parse(rom, rom_size, &NMD.cart)) {
        fprintf(stderr, "nativemd: ROM image too small (%zu bytes)\n", rom_size);
        return false;
    }
    if (rom_size > 0x400000 && game->mapper == NMD_MAPPER_NONE) {
        fprintf(stderr, "nativemd: ROM larger than 4 MB needs a mapper\n");
        return false;
    }
    if (game->chip_count > NMD_MAX_CHIPS) {
        fprintf(stderr, "nativemd: too many chips (%zu > %d)\n", game->chip_count, NMD_MAX_CHIPS);
        return false;
    }
    NMD.rom = malloc(rom_size);
    if (!NMD.rom) return false;
    memcpy(NMD.rom, rom, rom_size);
    NMD.rom_size = rom_size;
    NMD.cfg = *cfg;
    nmd_rom_writes_clear();
    NMD.game = game;
    routines_index(game);
    for (size_t i = 0; i < game->chip_count; i++) NMD.chips[i] = game->chips[i];
    NMD.chip_count = game->chip_count;

    if (NMD.cart.checksum_header != NMD.cart.checksum_actual)
        fprintf(stderr, "nativemd: warning: header checksum %04X, computed %04X\n",
                NMD.cart.checksum_header, NMD.cart.checksum_actual);

    vdp_reset();
    io_reset();
    z80_reset_state();
    sound_reset();
    for (size_t i = 0; i < NMD.chip_count; i++)
        if (NMD.chips[i].reset) NMD.chips[i].reset(NMD.chips[i].user);
    return true;
}

/* nmd_set_entry: start there with the registers as they are (0: the reset vector). */
static uint32_t entry_pc;
/* A savestate's resume point (nmd_savestate_load): where the game continues when entry returns. */
static uint32_t then_pc, then_a7;
static bool     resume_pending;
static bool     line_wait;              /* the game yielded in wait_line (see run_one_frame) */

void nmd_shutdown(void)
{
    coro_destroy(game_coro);
    game_coro = NULL;
    entry_pc = then_pc = then_a7 = 0;
    resume_pending = false;
    line_wait = false;
    nmd_run_c_reset();
    z80_shutdown();
    sound_shutdown();
    free(NMD.rom);
    routines_index(NULL);
    memset(&NMD, 0, sizeof NMD);
    memset(&M68K, 0, sizeof M68K);
}

const nmd_cart_info *nmd_cart(void) { return &NMD.cart; }
uint64_t nmd_frame_count(void)      { return NMD.frame; }
bool nmd_game_finished(void)        { return NMD.finished; }

/* ------------------------------------------------------------------------ */
/* Interrupts                                                                */
/* ------------------------------------------------------------------------ */

/* Returns false if the interrupt is masked (it then stays pending). */
static bool take_interrupt(unsigned level, uint32_t vector)
{
    if (((M68K.sr & M68K_SR_IMASK) >> 8) >= level) return false;
    /* The acknowledge cycle clears the VDP's VINT flag before the handler runs. */
    if (level == 6) vdp_vint_ack();
    uint32_t handler = be32(NMD.rom + vector) & 0xFFFFFF;
    nmd_routine_fn fn = find_routine(handler);

    m68k_regs saved = M68K;
    M68K.sr = (uint16_t)((M68K.sr & ~M68K_SR_IMASK) | (level << 8) | M68K_SR_S);
    if (nmd_trace_enabled()) nmd_trace_comment("irq %u %06X", level, handler);
    if (fn) nmd_run_c(handler, fn);
    else if (!nmd_run_missing_routine(handler, true))
        nmd_fatal("interrupt level %u: no C for handler %06X (vector %03X)", level, handler, vector);
    if (nmd_trace_enabled()) nmd_trace_comment("rte %u", level);
    M68K = saved;
    return true;
}

static void hint_dispatch(void)
{
    vdp_set_in_hint(true);
    (void)take_interrupt(4, HW_VEC_HINT);
    vdp_set_in_hint(false);
}

/*
 * A masked VINT stays pending (status bit F stays set) and is taken at the next frame's
 * VBlank if unmasked then. The hardware would take it as soon as the mask is lowered;
 * that is timing the contract does not model.
 */
static void vblank_interrupt(void)
{
    if (vdp_vint_enabled()) (void)take_interrupt(6, HW_VEC_VINT);
    else vdp_vint_ack();
}
static void hint_masked(void) {}

/* ------------------------------------------------------------------------ */
/* Stalls (stall_cycles)                                                     */
/* ------------------------------------------------------------------------ */

void nmd_stall(uint64_t cycles)
{
    /* Rounded to the nearest frame: the C declares a loop's cycles, a harness a whole handler's
     * (the loop and a little more), and the two must give the same count. */
    uint64_t frame = sound_frame_clocks();
    uint64_t frames = (cycles * 7u + frame / 2) / frame;
    if (!frames) return;
    if (nmd_trace_enabled())
        nmd_trace_comment("stall %llu cycles: %llu frame(s)", (unsigned long long)cycles,
                          (unsigned long long)frames);
    NMD.stall_frames += frames;
}

void stall_cycles(uint32_t cycles)
{
    if (((M68K.sr & M68K_SR_IMASK) >> 8) < 6)
        nmd_fatal("stall_cycles(%u) with interrupts not masked (SR %04X): outside the contract",
                  cycles, M68K.sr);
    nmd_stall(cycles);
}

/* ------------------------------------------------------------------------ */
/* Scheduler                                                                 */
/* ------------------------------------------------------------------------ */

void nmd_set_entry(uint32_t pc)
{
    if (NMD.started) nmd_fatal("nmd_set_entry called after the game has started");
    entry_pc = pc & 0xFFFFFF;
}

uint32_t nmd_entry_pc(void)
{
    return entry_pc ? entry_pc : be32(NMD.rom + HW_VEC_RESET) & 0xFFFFFF;
}

/* Set while the game's main routine (the reset, an entry, a resume's continuation) is being
 * started without C: a missing-routine handler runs it as the main routine (no return
 * address pushed: it never returns, or returns to what the stack already holds). */
static bool main_starting;

bool nmd_take_main_start(void)
{
    bool was = main_starting;
    main_starting = false;
    return was;
}

static void run_main(uint32_t pc, const char *what)
{
    nmd_routine_fn fn = find_routine(pc);
    if (!fn && (fn = find_routine(follow_jumps(pc)))) pc = follow_jumps(pc);
    if (fn) nmd_run_c(pc, fn);
    else {
        main_starting = true;
        bool ran = nmd_run_missing_routine(pc, false);
        main_starting = false;
        if (!ran) nmd_fatal("%s: no C for %06X", what, pc);
    }
}

static void game_entry(void)
{
    run_main(nmd_entry_pc(), entry_pc ? "entry" : "reset");
    if (then_pc) {
        M68K.a[7] = then_a7;
        run_main(then_pc, "resume continuation");
    } else if (entry_pc) {
        /* An entry inside a routine: its rts goes on where the stack it was given says, down
         * to the stack's start. */
        uint32_t top = be32(NMD.rom + HW_VEC_SSP) & 0xFFFFFF;
        while ((M68K.a[7] & 0xFFFFFF) >= 0xE00000 && !(M68K.a[7] & 1) && (M68K.a[7] & 0xFFFFFF) < top) {
            uint16_t at = (uint16_t)M68K.a[7];
            uint32_t pc = 0;
            for (int i = 0; i < 4; i++) pc = pc << 8 | NMD.ram[(uint16_t)(at + i)];
            M68K.a[7] += 4;
            run_main(pc & 0xFFFFFF, "return address");
        }
    }
}

static void start_game(void)
{
    if (!entry_pc) {                    /* reset; an entry keeps the registers it was given */
        memset(&M68K, 0, sizeof M68K);
        M68K.a[7] = be32(NMD.rom + HW_VEC_SSP);
        M68K.sr = 0x2700;
    }
    game_coro = coro_create(game_entry, GAME_STACK_SIZE);
    if (!game_coro) nmd_fatal("out of memory creating the game coroutine");
    NMD.started = true;
}

void machine_resume(uint32_t entry, uint32_t then, uint32_t a7)
{
    entry_pc = entry & 0xFFFFFF;
    then_pc = then & 0xFFFFFF;
    then_a7 = a7;
    resume_pending = true;
    NMD.stall_frames = 0;
}

bool machine_resume_pending(void) { return resume_pending; }

/* The game's code started again at the resume point: its old coroutine (suspended at the
 * wait the state was saved at, or later) is dropped with the C's call stack in it. */
static void apply_resume(void)
{
    resume_pending = false;
    line_wait = false;
    coro_destroy(game_coro);
    game_coro = NULL;
    nmd_run_c_reset();
    nmd_trace_poll_end();
    start_game();
}

static void sample_pads(void)
{
    const nmd_host *h = &NMD.cfg.host;
    for (int p = 0; p < 2; p++)
        NMD.io.pad[p] = h->poll_pad ? h->poll_pad(h->user, p, NMD.frame) : 0;
}

/*
 * Line waits (wait_line): the game's code waits inside a frame for a display line to pass
 * (e.g. for the HINT in the middle of the screen). The active display then runs line by
 * line, the game resumed after each one, until it waits for the frame (wait_vblank) or the
 * active display ends; a line wait still pending then goes on into the next frame's lines
 * (the game is not resumed at that frame's start: it is still waiting).
 */

/* Resume the game's code; false if its main routine returned. */
static bool resume_game(void)
{
    line_wait = false;
    coro_resume(game_coro);
    if (coro_done(game_coro)) {
        NMD.finished = true;
        return false;
    }
    return true;
}

/* The active display in the contract's order, the game resumed after each line while it
 * waits for one. False if the game's main routine returned. */
static bool active_display_with_line_waits(void)
{
    unsigned lines = vdp_active_lines();
    vdp_begin_frame();
    for (unsigned line = 0; line < lines; line++) {
        if (vdp_line(line)) hint_dispatch();
        if (line_wait && !resume_game()) return false;
    }
    vdp_end_active();
    return true;
}

static void run_one_frame(void)
{
    if (NMD.stall_frames) {
        /* A frame of a stall: the machine runs on, the game (interrupts included) waits. */
        NMD.stall_frames--;
        vdp_frame(hint_masked);
    } else if (line_wait) {
        /* Still waiting for a line from the last frame: this frame's lines first. */
        if (!active_display_with_line_waits()) return;
        vblank_interrupt();
    } else {
        /* Game code until its next wait point. */
        if (!resume_game()) return;

        if (line_wait) {
            /* A wait for a line: the contract's order, line by line. */
            if (!active_display_with_line_waits()) return;
            vblank_interrupt();
        } else if (NMD.cfg.early_display) {
            /* This frame's VBlank first, then the active display: the picture shows what
             * the VBlank just sent to the VDP (the console shows it in the next scanout).
             * The game's code and VINTs alternate exactly as in the contract's order. */
            NMD.vdp.in_vblank = true;   /* as the last frame left it, but for a state taken in its middle */
            vblank_interrupt();
            vdp_frame(hint_dispatch);
        } else {
            /* Active display, then VBlank. */
            vdp_frame(hint_dispatch);
            vblank_interrupt();
        }
    }
    for (size_t i = 0; i < NMD.chip_count; i++)
        if (NMD.chips[i].frame) NMD.chips[i].frame(NMD.chips[i].user);
    z80_run_frame();
    sound_end_frame();

    nmd_render_finish();                                /* smoothing (render.c), if on */
    const nmd_host *h = &NMD.cfg.host;
    if (h->present_frame) {
        int width, lines;
        const uint32_t *fb = nmd_framebuffer(&width, &lines);
        h->present_frame(h->user, NMD.frame, fb, width, lines);
    }
    NMD.frame++;
    sample_pads();
}

uint64_t nmd_run_frames(uint64_t frames)
{
    if (!NMD.rom) nmd_fatal("nmd_run_frames called before nmd_init");
    if (!NMD.started) {
        resume_pending = false;         /* a load before the first frame: start there */
        start_game();
        sample_pads();
    }
    uint64_t target = NMD.frame + frames;
    while (NMD.frame < target && !NMD.finished) {
        if (resume_pending) apply_resume();
        run_one_frame();
    }
    return NMD.frame;
}

/* ------------------------------------------------------------------------ */
/* Waits (contract machine.h)                                                */
/* ------------------------------------------------------------------------ */

void wait_vblank(void)
{
    if (!game_coro) nmd_fatal("wait_vblank called outside the game coroutine");
    coro_yield(game_coro);
}

void wait_line(void)
{
    if (!game_coro) nmd_fatal("wait_line called outside the game coroutine");
    line_wait = true;
    coro_yield(game_coro);
}

void wait_line_until(bool (*cond)(void *user), void *user)
{
    nmd_trace_poll_begin();
    while (!cond(user)) {
        nmd_trace_poll_pause();
        wait_line();
        nmd_trace_poll_resume();
    }
    nmd_trace_poll_end();
}

void wait_until(bool (*cond)(void *user), void *user)
{
    /*
     * The condition's reads stand for the polling loop of the original;
     * repeated identical reads are collapsed in the trace, as the oracle
     * does for the declared idle loop.
     */
    nmd_trace_poll_begin();
    while (!cond(user)) {
        nmd_trace_poll_pause();
        wait_vblank();
        nmd_trace_poll_resume();
    }
    nmd_trace_poll_end();
}

/* ------------------------------------------------------------------------ */
/* Memory views                                                              */
/* ------------------------------------------------------------------------ */

uint8_t  *nmd_ram(void)       { return NMD.ram; }

const uint32_t *nmd_framebuffer(int *width, int *height)
{
    return render_picture(width, height, NULL);
}

unsigned nmd_framebuffer_stride(void)
{
    unsigned stride;
    render_picture(NULL, NULL, &stride);
    return stride;
}
uint8_t  *nmd_vram(void)      { return NMD.vdp.vram; }
uint16_t *nmd_cram(void)      { return NMD.vdp.cram; }
uint16_t *nmd_vsram(void)     { return NMD.vdp.vsram; }
uint8_t  *nmd_vdp_regs(void)  { return NMD.vdp.reg; }
uint8_t  *nmd_z80_ram(void)   { return NMD.z80.ram; }

const uint8_t *nmd_rom(size_t *size)
{
    if (size) *size = NMD.rom_size;
    return NMD.rom;
}
