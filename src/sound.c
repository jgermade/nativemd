/*
 * sound.c - YM2612 and PSG output, one frame at a time (docs/contract.md, "Sound").
 *
 * Writes to the two chips are queued with a time in master clocks from the start of the
 * frame. The 68000 has no elapsed time inside a frame (contract, "Execution model"), so
 * its writes are spread one YM sample (1008 master clocks) apart from the start of the
 * frame, in the order they were made: a key off followed by a key on still reaches the
 * chip as two events. The Z80, which has a clock, stamps its writes with it.
 *
 * The chips generate samples at the YM2612's rate (master / 1008: 53 267 Hz NTSC,
 * 52 781 Hz PAL), playing the queue in time order as they go: up to the Z80's clock
 * while the Z80 runs (sound_advance_to, so that it reads timer flags as they are), and
 * to the end of the frame after it (sound_end_frame). The PSG is averaged over each YM
 * sample; the mix goes through a DC blocker (a one-pole high-pass at ~5 Hz, as the
 * console's output capacitors: the YM2612's DAC has an offset) and is resampled (linear)
 * to the host's rate and given to host.push_audio.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "internal.h"

#define S (NMD.snd)

#define CLOCKS_PER_SAMPLE  1008u   /* master clocks per YM2612 sample */
#define CLOCKS_PER_LINE    3420u
#define DEFAULT_RATE       48000u

uint32_t sound_frame_clocks(void)
{
    return (NMD.cfg.video == NMD_VIDEO_PAL ? 313u : 262u) * CLOCKS_PER_LINE;
}

static unsigned out_rate(void)
{
    return NMD.cfg.host.audio_rate ? NMD.cfg.host.audio_rate : DEFAULT_RATE;
}

void sound_reset(void)
{
    sound_shutdown();
    memset(&S, 0, sizeof S);
    ym2612_reset();
    psg_reset();
}

void sound_shutdown(void)
{
    free(S.events);
    free(S.out);
    S.events = NULL;
    S.out = NULL;
}

static void push_event(uint32_t when, uint8_t dev, uint8_t port, uint8_t val)
{
    if (S.count == S.cap) {
        size_t cap = S.cap ? S.cap * 2 : 256;
        snd_event *e = realloc(S.events, cap * sizeof *e);
        if (!e) nmd_fatal("out of memory queueing sound writes");
        S.events = e;
        S.cap = cap;
    }
    /* Keep the queue in time order; equal times keep the order they were made in. */
    size_t i = S.count++;
    while (i > S.head && S.events[i - 1].when > when) { S.events[i] = S.events[i - 1]; i--; }
    S.events[i] = (snd_event){ when, dev, port, val };
}

static nmd_sound_clock_fn cpu_clock;

void nmd_sound_set_cpu_clock(nmd_sound_clock_fn fn) { cpu_clock = fn; }

static uint32_t cpu_time(void)
{
    if (cpu_clock) {                                  /* a harness that knows the 68000's time */
        uint32_t t = cpu_clock(), end = sound_frame_clocks() - 1;
        return t < end ? t : end;
    }
    uint32_t t = S.cpu_cursor;
    uint32_t end = sound_frame_clocks() - 1;
    S.cpu_cursor = t + CLOCKS_PER_SAMPLE < end ? t + CLOCKS_PER_SAMPLE : end;
    return t;
}

void sound_ym_write(unsigned port, uint8_t v, int32_t when)
{
    push_event(when < 0 ? cpu_time() : (uint32_t)when, SND_YM, (uint8_t)(port & 3), v);
}

/* The 68000's time now, without advancing the write cursor. */
static uint32_t cpu_now(void)
{
    uint32_t end = sound_frame_clocks() - 1, t = cpu_clock ? cpu_clock() : S.cpu_cursor;
    return t < end ? t : end;
}

/*
 * The 68000's BUSREQ, held and released: the Z80 is stopped meanwhile (and the 68000's
 * YM2612 writes, made then, cannot meet the Z80's at the chip's address latch). Kept as
 * intervals of this frame, at the 68000's time: its cycles in the oracle's full runs, the
 * write cursor in the engine (the writes made while held lie inside).
 */
void sound_bus_held(bool held)
{
    uint32_t t = cpu_now();
    if (held) {
        if (S.bus_open) return;
        S.bus_open = true;
        S.bus_start = t;
        return;
    }
    if (!S.bus_open) return;
    S.bus_open = false;
    if (S.bus_count == SND_BUS_MAX) {                 /* merge into the last */
        S.bus_end[SND_BUS_MAX - 1] = t;
        return;
    }
    S.bus_begin[S.bus_count] = S.bus_start;
    S.bus_end[S.bus_count] = t;
    S.bus_count++;
}

uint32_t sound_z80_advance(uint32_t from, uint32_t run)
{
    uint32_t t = from;
    for (unsigned i = 0; i < S.bus_count; i++) {
        uint32_t b = S.bus_begin[i], e = S.bus_end[i];
        if (e <= t) continue;
        if (t < b) {                                  /* running up to the hold */
            uint32_t gap = b - t;
            if (run <= gap) return t + run;
            t += gap;
            run -= gap;
        }
        t = e;                                        /* stopped through it */
    }
    return t + run;
}

void sound_psg_write(uint8_t v, int32_t when)
{
    push_event(when < 0 ? cpu_time() : (uint32_t)when, SND_PSG, 0, v);
}

static void apply(const snd_event *e)
{
    if (e->dev == SND_YM) ym2612_write(e->port, e->val);
    else psg_apply(e->val);
}

static void emit(int32_t l, int32_t r)
{
    if (S.out_count == S.out_cap) {
        size_t cap = S.out_cap ? S.out_cap * 2 : 2048;
        int16_t *o = realloc(S.out, cap * 2 * sizeof *o);
        if (!o) nmd_fatal("out of memory for audio output");
        S.out = o;
        S.out_cap = cap;
    }
    if (l > 32767) l = 32767; else if (l < -32768) l = -32768;
    if (r > 32767) r = 32767; else if (r < -32768) r = -32768;
    S.out[S.out_count * 2] = (int16_t)l;
    S.out[S.out_count * 2 + 1] = (int16_t)r;
    S.out_count++;
}

/*
 * One source sample (YM rate) into the resampler. Times are in master clocks scaled by the
 * output rate: a source interval is 1008 * rate, an output interval is master.
 */
static void resample(int32_t l, int32_t r)
{
    int64_t master = NMD.cfg.video == NMD_VIDEO_PAL ? NMD_MASTER_PAL : NMD_MASTER_NTSC;
    int64_t span = (int64_t)out_rate() * CLOCKS_PER_SAMPLE;
    while (S.rs_pos < span) {
        int64_t f = S.rs_pos;                        /* 0 .. span: from prev to this */
        emit((int32_t)(S.rs_prev[0] + (l - S.rs_prev[0]) * f / span),
             (int32_t)(S.rs_prev[1] + (r - S.rs_prev[1]) * f / span));
        S.rs_pos += master;
    }
    S.rs_pos -= span;
    S.rs_prev[0] = l;
    S.rs_prev[1] = r;
}

/* y[n] = x[n] - x[n-1] + R y[n-1], R = 0.99941 (fc = 5 Hz at 53 kHz). */
static int32_t dc_block(int c, int32_t x)
{
    double y = (double)(x - S.dc_x[c]) + 0.99941 * S.dc_y[c];
    S.dc_x[c] = x;
    S.dc_y[c] = y;
    return (int32_t)lrint(y);
}

void sound_advance_to(uint32_t t)
{
    while (S.next_sample < t) {
        while (S.head < S.count && S.events[S.head].when <= S.next_sample) apply(&S.events[S.head++]);
        int32_t l, r;
        ym2612_generate(&l, &r);
        int32_t p = psg_run(CLOCKS_PER_SAMPLE);
        l = dc_block(0, l + p);
        r = dc_block(1, r + p);
        S.samples++;
        resample(l, r);
        S.next_sample += CLOCKS_PER_SAMPLE;
    }
    /* Writes made up to t take effect now (a status read at t sees them). */
    while (S.head < S.count && S.events[S.head].when <= t) apply(&S.events[S.head++]);
}

void sound_end_frame(void)
{
    uint32_t frame = sound_frame_clocks();
    sound_advance_to(frame);
    while (S.head < S.count) apply(&S.events[S.head++]);
    S.next_sample -= frame;
    S.count = S.head = 0;
    S.cpu_cursor = 0;
    S.bus_count = 0;
    if (S.bus_open) S.bus_start = 0;                  /* still held: from the next frame's start */

    const nmd_host *h = &NMD.cfg.host;
    if (h->push_audio && S.out_count) h->push_audio(h->user, S.out, S.out_count);
    S.out_count = 0;
}

/* After a state is applied: the chips from the latched registers. */
void sound_restore(void)
{
    S.count = S.head = 0;
    S.cpu_cursor = 0;
    ym2612_reset();
    for (unsigned part = 0; part < 2; part++)
        for (unsigned reg = 0x21; reg < 0xB8; reg++) {
            if (reg == 0x28 || (reg >= 0x24 && reg <= 0x27 && part == 0) || (part == 1 && reg < 0x30))
                continue;                               /* key on and timers: not state */
            ym2612_write(part * 2, (uint8_t)reg);
            ym2612_write(part * 2 + 1, NMD.z80.ym_reg[part][reg]);
        }
    ym2612_write(0, NMD.z80.ym_addr[0]);
    ym2612_write(2, NMD.z80.ym_addr[1]);
    uint8_t latch = S.psg.latch;
    uint16_t tone[3] = { S.psg.tone[0], S.psg.tone[1], S.psg.tone[2] };
    uint8_t vol[4] = { S.psg.vol[0], S.psg.vol[1], S.psg.vol[2], S.psg.vol[3] };
    uint8_t noise = S.psg.noise;
    psg_reset();
    for (int ch = 0; ch < 3; ch++) S.psg.tone[ch] = tone[ch];
    for (int ch = 0; ch < 4; ch++) S.psg.vol[ch] = vol[ch];
    S.psg.noise = noise;
    S.psg.latch = latch;
}
