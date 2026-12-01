/*
 * test_sound - the YM2612, the PSG and the Z80's clock, heard through host.push_audio.
 *
 * Each case is a tiny game: its reset routine (C) sets the chips up and waits; some have
 * a Z80 program (C) that drives the DAC with z80_delay or the YM2612's timer A. The
 * frequency of what comes out is measured from zero crossings.
 */
#define _USE_MATH_DEFINES
#include <math.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nativemd/nativemd.h"

static int failures;

#define CHECK(cond, ...) do { \
    if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
                   fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

/* ---- audio capture ------------------------------------------------------- */

#define RATE 48000u
static int16_t *audio;
static size_t   audio_len, audio_cap, pushes;

static void push_audio(void *user, const int16_t *s, size_t frames)
{
    (void)user;
    pushes++;
    if (audio_len + frames > audio_cap) {
        audio_cap = (audio_len + frames) * 2;
        audio = realloc(audio, audio_cap * 2 * sizeof *audio);
        if (!audio) exit(2);
    }
    memcpy(audio + audio_len * 2, s, frames * 2 * sizeof *s);
    audio_len += frames;
}

/* Left channel from sample `from`: crossings of its mean give the frequency. */
static double frequency(size_t from, double *rms)
{
    double mean = 0, sq = 0;
    size_t n = audio_len - from;
    for (size_t i = from; i < audio_len; i++) mean += audio[i * 2];
    mean /= (double)n;
    unsigned crossings = 0;
    size_t first = 0, last = 0;
    for (size_t i = from + 1; i < audio_len; i++) {
        double a = audio[(i - 1) * 2] - mean, b = audio[i * 2] - mean;
        sq += b * b;
        if (a < 0 && b >= 0) {                       /* rising crossings */
            if (!crossings) first = i;
            last = i;
            crossings++;
        }
    }
    if (rms) *rms = sqrt(sq / (double)n);
    if (crossings < 2) return 0;
    return (double)(crossings - 1) * RATE / (double)(last - first);
}

/* ---- the game ------------------------------------------------------------ */

static void (*scenario)(void);
static void game_main(void) { scenario(); for (;;) wait_vblank(); }

static void (*z80_program)(void);
static void z80_main(void) { z80_program(); }

static const nmd_routine routines[] = { { 0x000200, game_main, "Main" } };
static const nmd_z80_routine z80_routines[] = { { 0x0000, z80_main, "Z80Main" } };
static nmd_game game = { .name = "sound", .routines = routines, .routine_count = 1 };

static uint8_t rom[0x1000];

static void run(nmd_video video, void (*main68k)(void), void (*z80)(void), uint64_t frames)
{
    memset(rom, 0, sizeof rom);
    memcpy(rom + 0x100, "SEGA MEGA DRIVE ", 16);
    rom[0x004 + 2] = 0x02;                           /* reset PC $200 */
    scenario = main68k;
    z80_program = z80;
    game.z80_routines = z80 ? z80_routines : NULL;
    game.z80_routine_count = z80 ? 1 : 0;
    audio_len = pushes = 0;
    nmd_config cfg = { .video = video };
    cfg.host.push_audio = push_audio;
    cfg.host.audio_rate = RATE;
    if (!nmd_init(&cfg, &game, rom, sizeof rom)) { fprintf(stderr, "init failed\n"); exit(2); }
    nmd_run_frames(frames);
    nmd_shutdown();
}

/* 68000 side: YM2612 through Z80 space, with the bus held. */
static void ym68(unsigned part, uint8_t reg, uint8_t v)
{
    m68k_wr8(0xA04000 + part * 2, reg);
    m68k_wr8(0xA04001 + part * 2, v);
}

static void bus_take(void)    { m68k_wr16(HW_Z80_BUSREQ, 0x0100); }
static void bus_release(void) { m68k_wr16(HW_Z80_BUSREQ, 0x0000); }

/* Channel 1, algorithm 7, only operator 4 audible: a sine at fnum/block. */
static void fm_sine(uint16_t fnum, unsigned block)
{
    bus_take();
    ym68(0, 0x22, 0x00);                              /* LFO off */
    ym68(0, 0x27, 0x00);
    ym68(0, 0x2B, 0x00);                              /* DAC off */
    ym68(0, 0xB0, 0x07);                              /* algorithm 7, no feedback */
    ym68(0, 0xB4, 0xC0);                              /* both speakers */
    for (unsigned op = 0; op < 4; op++) {
        uint8_t o = (uint8_t)(op * 4);
        ym68(0, 0x30 + o, 0x01);                      /* MUL 1 */
        ym68(0, 0x40 + o, op == 3 ? 0x00 : 0x7F);     /* TL: operator 4 only */
        ym68(0, 0x50 + o, 0x1F);                      /* AR max */
        ym68(0, 0x60 + o, 0x00);
        ym68(0, 0x70 + o, 0x00);
        ym68(0, 0x80 + o, 0x0F);
        ym68(0, 0x90 + o, 0x00);
    }
    ym68(0, 0xA4, (uint8_t)(block << 3 | fnum >> 8));
    ym68(0, 0xA0, (uint8_t)fnum);
    ym68(0, 0x28, 0xF0);                              /* key on, channel 1 */
    bus_release();
}

/* ---- cases --------------------------------------------------------------- */

static void fm_440(void)  { fm_sine(1083, 4); }       /* 440 * 2^20 / 53267 / 2^3 */

static void test_fm(void)
{
    run(NMD_VIDEO_NTSC, fm_440, NULL, 60);
    CHECK(pushes == 60, "one push per frame (%zu)", pushes);
    CHECK(audio_len > 47900 && audio_len < 48100, "a second of samples at 48 kHz (%zu)", audio_len);
    double rms, f = frequency(RATE / 10, &rms);
    CHECK(fabs(f - 440.0) < 3, "FM sine at 440 Hz (%.2f)", f);
    CHECK(rms > 1500, "FM sine is loud (rms %.0f)", rms);
}

/* Key off then on in the same frame: two events, the note starts again (no silence). */
static void fm_retrigger(void)
{
    fm_sine(1083, 4);
    for (int i = 0; i < 30; i++) wait_vblank();
    bus_take();
    ym68(0, 0x28, 0x00);
    ym68(0, 0x28, 0xF0);
    bus_release();
}

static void test_fm_retrigger(void)
{
    run(NMD_VIDEO_NTSC, fm_retrigger, NULL, 60);
    double rms, f = frequency(RATE * 31 / 60, &rms);
    CHECK(fabs(f - 440.0) < 3 && rms > 1500, "retriggered note sounds (%.2f Hz, rms %.0f)", f, rms);
}

static void psg_440(void)
{
    /* period 254: 3579545 / (32 * 254) = 440.4 Hz */
    m68k_wr8(HW_PSG, 0x80 | (254 & 0x0F));
    m68k_wr8(HW_PSG, 254 >> 4);
    m68k_wr8(HW_PSG, 0x90);                           /* channel 0 at full volume */
}

static void test_psg(void)
{
    run(NMD_VIDEO_NTSC, psg_440, NULL, 30);
    double rms, f = frequency(RATE / 20, &rms);
    CHECK(fabs(f - 440.4) < 3, "PSG square at 440 Hz (%.2f)", f);
    CHECK(rms > 1100 && rms < 1300, "PSG at full volume (rms %.0f)", rms);
}

static void psg_noise(void)
{
    m68k_wr8(HW_PSG, 0xE4);                           /* white noise, clock / 512 */
    m68k_wr8(HW_PSG, 0xF0);
}

static void test_noise(void)
{
    run(NMD_VIDEO_NTSC, psg_noise, NULL, 30);
    double rms, f = frequency(RATE / 20, &rms);
    CHECK(rms > 900, "noise is heard (rms %.0f)", rms);
    CHECK(f > 1000, "noise crosses often (%.0f)", f);
}

static void silence(void) {}

static void test_silence(void)
{
    run(NMD_VIDEO_PAL, silence, NULL, 50);
    CHECK(audio_len > 48190 && audio_len < 48390, "50 PAL frames: 1.006 s (%zu)", audio_len);
    double rms;
    (void)frequency(RATE / 5, &rms);                 /* after the DC blocker settles */
    CHECK(rms < 5, "a reset machine is silent (rms %.0f)", rms);
}

/* Z80: the DAC as a 1 kHz square, timed by z80_delay (3579545 / 2000 = 1790 cycles). */
static void z80_start(void)
{
    bus_take();
    m68k_wr16(HW_Z80_RESET, 0x0000);
    m68k_wr16(HW_Z80_RESET, 0x0100);
    bus_release();
}

static void dac(uint8_t v)
{
    z80_wr(0x4000, 0x2A);
    z80_wr(0x4001, v);
}

static void z80_square(void)
{
    z80_wr(0x4000, 0x2B);
    z80_wr(0x4001, 0x80);                             /* DAC on */
    z80_wr(0x4000, 0xB6);
    z80_wr(0x4001, 0xC0);
    for (;;) {
        dac(0xE0); z80_delay(1790);
        dac(0x20); z80_delay(1790);
    }
}

static void test_z80_delay(void)
{
    run(NMD_VIDEO_NTSC, z80_start, z80_square, 60);
    double rms, f = frequency(RATE / 20, &rms);
    CHECK(fabs(f - 1000.0) < 3, "Z80 DAC square at 1 kHz (%.2f)", f);
    CHECK(rms > 1000, "DAC is loud (rms %.0f)", rms);
}

/* Z80: timer A every 53 samples; the DAC flips at each overflow: 53267 / 106 = 502.5 Hz. */
static bool timer_a(void *user) { (void)user; return (z80_rd(0x4000) & 1) != 0; }

static void z80_timer(void)
{
    z80_wr(0x4000, 0x2B); z80_wr(0x4001, 0x80);
    z80_wr(0x4000, 0xB6); z80_wr(0x4001, 0xC0);
    unsigned n = 1024 - 53;
    z80_wr(0x4000, 0x24); z80_wr(0x4001, (uint8_t)(n >> 2));
    z80_wr(0x4000, 0x25); z80_wr(0x4001, (uint8_t)(n & 3));
    z80_wr(0x4000, 0x27); z80_wr(0x4001, 0x15);       /* load A, flag A, reset A */
    bool high = false;
    for (;;) {
        z80_wait_until(timer_a, NULL);
        z80_wr(0x4000, 0x27); z80_wr(0x4001, 0x15);
        high = !high;
        dac(high ? 0xE0 : 0x20);
    }
}

static void test_z80_timer(void)
{
    run(NMD_VIDEO_NTSC, z80_start, z80_timer, 60);
    double rms, f = frequency(RATE / 20, &rms);
    CHECK(fabs(f - 502.5) < 6, "timer A paces the DAC at ~502 Hz (%.2f)", f);
}

/*
 * The 68000 rewrites channel 1's frequency every frame, holding the Z80's bus, while the Z80
 * streams the DAC: the two share the YM2612's address latch, so the Z80 must wait for the
 * 68000's writes (as BUSREQ makes it) or their data lands in each other's registers.
 */
static void fm_440_rewrite(void)
{
    z80_start();
    fm_sine(1083, 4);
    for (;;) {
        wait_vblank();
        bus_take();
        for (int i = 0; i < 40; i++) {
            ym68(0, 0xA4, 0x24);
            ym68(0, 0xA0, 0x3B);
        }
        bus_release();
    }
}

static void z80_dac_fast(void)
{
    z80_wr(0x4000, 0x2B); z80_wr(0x4001, 0x80);
    for (;;) { dac(0x90); z80_delay(100); dac(0x70); z80_delay(100); }
}

/* Magnitude at f (Hz) of the left channel from `from`, relative to the strongest bin. */
static double tone_level(size_t from, double f)
{
    size_t n = 16384;
    double re = 0, im = 0, total = 0;
    for (size_t i = 0; i < n; i++) {
        double x = audio[(from + i) * 2], w = 0.5 - 0.5 * cos(2 * M_PI * (double)i / (double)n);
        re += x * w * cos(2 * M_PI * f * (double)i / RATE);
        im += x * w * sin(2 * M_PI * f * (double)i / RATE);
        total += x * x;
    }
    return sqrt(re * re + im * im) / sqrt(total * (double)n);
}

static void test_shared_latch(void)
{
    game.z80_routines = z80_routines;
    run(NMD_VIDEO_NTSC, fm_440_rewrite, z80_dac_fast, 60);
    double fm = tone_level(RATE / 4, 440.0), off = tone_level(RATE / 4, 523.0);
    CHECK(fm > 0.3 && off < 0.05, "FM 440 Hz intact beside the DAC stream (%.3f at 440, %.3f at 523)", fm, off);
}

/* No Z80 C for 0000: the Z80 never runs, the game still does. */
static void test_no_z80(void)
{
    game.z80_routines = NULL;
    run(NMD_VIDEO_NTSC, z80_start, NULL, 10);
    CHECK(pushes == 10, "runs without a Z80 program (%zu)", pushes);
}

/* State files keep the PSG's registers; applying one rebuilds the chips. */
static void test_state(void)
{
    memset(rom, 0, sizeof rom);
    memcpy(rom + 0x100, "SEGA MEGA DRIVE ", 16);
    rom[0x004 + 2] = 0x02;
    scenario = psg_440;
    game.z80_routines = NULL; game.z80_routine_count = 0;
    nmd_config cfg = { .video = NMD_VIDEO_NTSC };
    cfg.host.push_audio = push_audio;
    cfg.host.audio_rate = RATE;
    nmd_init(&cfg, &game, rom, sizeof rom);
    nmd_run_frames(2);
    const char *path = "sound_state.nmds";
    CHECK(nmd_state_save(path), "save");
    nmd_state_image *s = malloc(sizeof *s);
    CHECK(nmd_state_read(path, s), "read");
    CHECK(s->psg_tone[0] == 254 && s->psg_vol[0] == 0 && s->psg_vol[1] == 15, "PSG registers saved");
    free(s);
    scenario = silence;
    nmd_init(&cfg, &game, rom, sizeof rom);
    CHECK(nmd_state_load(path), "load");
    audio_len = 0;
    nmd_run_frames(20);
    double rms, f = frequency(RATE / 20, &rms);
    CHECK(fabs(f - 440.4) < 3, "the loaded state sounds (%.2f)", f);
    nmd_shutdown();
    remove(path);
}

int main(void)
{
    test_fm();
    test_fm_retrigger();
    test_psg();
    test_noise();
    test_silence();
    test_z80_delay();
    test_z80_timer();
    test_shared_latch();
    test_no_z80();
    test_state();
    free(audio);
    if (failures) { fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    printf("sound: all passed\n");
    return 0;
}
