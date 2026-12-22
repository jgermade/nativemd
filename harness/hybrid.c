/*
 * hybrid.c - run a ROM on the engine in hybrid mode (hybrid.h): routines
 * with C run as C, every other routine as original code on the oracle CPU,
 * scheduled by the engine's frame loop.
 *
 * Usage: PROGRAM ROM --frames N --idle START:END [--sym FILE] [--input FILE]
 *                   [--trace FILE] [--state-out FILE] [--max-cycles N] [--native]
 *                   [--state FILE --pc ADDR]
 *
 *   --idle        the game's VBlank wait loop (required: it is where the
 *                 engine runs the rest of the frame)
 *   --line-wait START:END  a loop where the original code waits inside the frame (e.g. for
 *                 a mid-screen HINT): each pass yields a display line (wait_line)
 *   --input       pad script, one line per frame: "P1 [P2]" in hex (NMD_PAD_*)
 *   --coverage FILE  the addresses of the instructions that ran as original code, as
 *                 nmd-oracle's: what is left without C on this run's path
 *   --max-cycles  limit between two waits before giving up (default 50000000)
 *   --native      no oracle: the engine alone, an address without C is fatal
 *   --rom-writes  ignore (default; traced and reported at the end) or fatal
 *   --screenshot  N:FILE.png: the picture after N frames (repeatable)
 *   --smoothing N  the picture's smoothing (nmd_set_smoothing: 1 soft edges, 2-4 EPX, 5-7 xBR 2x-4x, 8 soft edges from xBR)
 *   --redrawn N:FILE  after frame N's --set options, the picture drawn again from the VDP's
 *                 state (nmd_render_again) as the play host's menu shows a change, to FILE
 *   --set NAME=VALUE@N: the game's option NAME (nmd_game.options) set to the value labelled
 *                 VALUE (or its index) after frame N, as the play host's menu would: between
 *                 frames (repeatable)
 *   --frame-hashes FILE: one line per presented frame, "FRAME HASH" (FNV-1a of the picture),
 *                 to find the first frame two runs differ in (e.g. an input's response)
 *   --region      jp (default; Japan, NTSC), us (overseas, NTSC), eu (overseas, PAL 50 Hz)
 *   --savestate-out N:FILE  a savestate (nmd_savestate_save) at the end of frame N
 *                 (repeatable); a refusal is reported and the run fails
 *   --savestate-in N:FILE   load a savestate at the end of frame N, as the play host's menu
 *                 does (0: before the first frame; repeatable); frames keep counting on
 *   --state, --pc start from a saved state instead of power-on: the machine and the
 *                 registers come from the state and the game's main routine starts at
 *                 ADDR (label or hex; nmd_set_entry): a point the game can be entered
 *                 from with the state's registers, e.g. its main loop with A7 set to
 *                 that loop's stack. Both or neither.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hybrid.h"
#include "oracle/oracle.h"
#include "png.h"
#include "pack_load.h"
#include "z80interp.h"

/* --screenshot N:FILE: the picture presented at the end of frame N (1-based). */
#define MAX_SHOTS 64
static struct { uint64_t frame; const char *path; } shots[MAX_SHOTS];
static int nshots;
static FILE *frame_hashes;
static void (*null_present)(void *, uint64_t, const uint32_t *, int, int);
#define MAX_SETS 32
static struct { uint64_t frame; const nmd_option *opt; int value; } sets[MAX_SETS];
static int nsets;
static struct { uint64_t frame; const char *path; } redrawn[MAX_SHOTS];
static int nredrawn;
#define MAX_SAVESTATES 32
static struct { uint64_t frame; const char *path; bool load; } savestates[MAX_SAVESTATES];
static int nsavestates, savestate_failures;

static bool parse_savestate(const char *v, bool load)
{
    char *colon = strchr(v, ':');
    if (!colon || colon == v || nsavestates == MAX_SAVESTATES) return false;
    savestates[nsavestates].frame = strtoull(v, NULL, 10);
    savestates[nsavestates].path = colon + 1;
    savestates[nsavestates].load = load;
    nsavestates++;
    return true;
}

static void do_savestates(uint64_t frame)
{
    for (int i = 0; i < nsavestates; i++) {
        if (savestates[i].frame != frame) continue;
        char msg[160];
        bool ok = savestates[i].load ? nmd_savestate_load(savestates[i].path, msg, sizeof msg)
                                     : nmd_savestate_save(savestates[i].path, msg, sizeof msg);
        if (!ok) {
            fprintf(stderr, "nmd-hybrid: frame %llu: savestate %s: %s\n", (unsigned long long)frame,
                    savestates[i].load ? "load" : "save", msg);
            savestate_failures++;
        }
    }
}

/* --set NAME=VALUE@N: the option and the value's index (a label or a number). */
static bool parse_set(const nmd_game *game, const char *v)
{
    char name[64], value[64];
    unsigned long long frame;
    if (nsets == MAX_SETS || sscanf(v, "%63[^=]=%63[^@]@%llu", name, value, &frame) != 3) return false;
    for (size_t i = 0; i < game->option_count; i++) {
        const nmd_option *o = &game->options[i];
        if (strcmp(o->name, name)) continue;
        int count = o->count > 0 ? o->count : 2, idx = -1;
        static const char *const off_on[] = { "off", "on" };
        const char *const *vals = o->values ? o->values : off_on;
        for (int k = 0; k < count; k++) if (!strcmp(vals[k], value)) idx = k;
        if (idx < 0) { char *end; long n = strtol(value, &end, 10); if (!*end && n >= 0 && n < count) idx = (int)n; }
        if (idx < 0) return false;
        sets[nsets].frame = frame; sets[nsets].opt = o; sets[nsets].value = idx; nsets++;
        return true;
    }
    return false;
}

static void present(void *user, uint64_t frame, const uint32_t *argb, int width, int height)
{
    if (null_present) null_present(user, frame, argb, width, height);
    if (frame_hashes) {
        uint64_t h = 1469598103934665603ull;
        for (int i = 0; i < width * height; i++) { h ^= argb[i]; h *= 1099511628211ull; }
        fprintf(frame_hashes, "%llu %016llx\n", (unsigned long long)frame + 1, (unsigned long long)h);
    }
    for (int i = 0; i < nshots; i++)
        if (shots[i].frame == frame + 1 && !nmd_png_write(shots[i].path, argb, width, height, (int)nmd_framebuffer_stride()))
            fprintf(stderr, "nmd-hybrid: cannot write %s\n", shots[i].path);
    for (int i = 0; i < nsets; i++)
        if (sets[i].frame == frame + 1 && sets[i].opt->set) sets[i].opt->set(sets[i].value);
    for (int i = 0; i < nredrawn; i++)                  /* --redrawn: as the menu shows a change */
        if (redrawn[i].frame == frame + 1) {
            nmd_render_again();
            int w, h;
            const uint32_t *fb = nmd_framebuffer(&w, &h);
            if (!nmd_png_write(redrawn[i].path, fb, w, h, (int)nmd_framebuffer_stride()))
                fprintf(stderr, "nmd-hybrid: cannot write %s\n", redrawn[i].path);
        }
    do_savestates(frame + 1);
}

static void fatal_handler(const char *msg)
{
    fprintf(stderr, "hybrid: fatal: %s (frame %llu)\n", msg, (unsigned long long)nmd_frame_count());
    nmd_rom_writes_report(stderr, "nmd-hybrid");
    exit(3);
}

int nmd_hybrid_main(int argc, char **argv, const nmd_game *game)
{
    const char *rom_path = NULL, *idle = NULL, *input = NULL, *trace_path = NULL, *state_out = NULL, *cov_path = NULL, *wav_path = NULL, *pack_dir = NULL;
    const char *state_in = NULL, *entry = NULL, *line_wait = NULL;
    int smoothing = 0;
    const char *syms[4];
    int nsyms = 0;
    uint64_t frames = 0, max_cycles = 0;
    bool native = false;                                /* --native: no oracle, missing C is fatal */
    bool no_c = false;                                  /* --no-c: no 68000 C (Z80 program and chips stay) */
    bool z80_original = false;                          /* --z80-original: no Z80 C either, its program interpreted */
    bool z80_reset = false;                             /* --z80-reset: with --state, its program from a reset */
    bool early = false;                                 /* --early-display (nativemd.h) */
    unsigned width = 0;                                 /* --width: a wide picture (nmd_config.width) */
    nmd_rom_writes rom_writes = NMD_ROM_WRITES_IGNORE;
    nmd_video video = NMD_VIDEO_NTSC;
    bool overseas = false;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if      (!strcmp(a, "--frames") && v)     { frames = strtoull(v, NULL, 10); i++; }
        else if (!strcmp(a, "--idle") && v)       { idle = v; i++; }
        else if (!strcmp(a, "--line-wait") && v)  { line_wait = v; i++; }
        else if (!strcmp(a, "--smoothing") && v)  { smoothing = atoi(v); i++; }   /* nmd_set_smoothing */
        else if (!strcmp(a, "--sym") && v)        {
            if (nsyms == 4) { fprintf(stderr, "more than 4 --sym\n"); return 2; }
            syms[nsyms++] = v; i++;
        }
        else if (!strcmp(a, "--input") && v)      { input = v; i++; }
        else if (!strcmp(a, "--trace") && v)      { trace_path = v; i++; }
        else if (!strcmp(a, "--state-out") && v)  { state_out = v; i++; }
        else if (!strcmp(a, "--coverage") && v)   { cov_path = v; i++; }
        else if (!strcmp(a, "--state") && v)      { state_in = v; i++; }
        else if (!strcmp(a, "--pc") && v)         { entry = v; i++; }
        else if (!strcmp(a, "--max-cycles") && v) { max_cycles = strtoull(v, NULL, 10); i++; }
        else if (!strcmp(a, "--native"))         native = true;
        else if (!strcmp(a, "--early-display"))  early = true;
        else if (!strcmp(a, "--width") && v)      { width = (unsigned)atoi(v); i++; }
        else if (!strcmp(a, "--no-c"))           no_c = true;
        else if (!strcmp(a, "--z80-original"))   z80_original = true;
        else if (!strcmp(a, "--z80-reset"))      z80_reset = true;
        else if (!strcmp(a, "--trace-z80-chips")) nmd_trace_z80_chips(true);
        else if (!strcmp(a, "--wav") && v)        { wav_path = v; i++; }
        else if (!strcmp(a, "--frame-hashes") && v) {
            if (!(frame_hashes = fopen(v, "w"))) { perror(v); return 2; }
            i++;
        }
        else if (!strcmp(a, "--set") && v) {
            if (!parse_set(game, v)) { fprintf(stderr, "nmd-hybrid: bad --set '%s' (NAME=VALUE@FRAME, an option of the game)\n", v); return 2; }
            i++;
        }
        else if ((!strcmp(a, "--savestate-out") || !strcmp(a, "--savestate-in")) && v) {
            if (!parse_savestate(v, !strcmp(a, "--savestate-in"))) {
                fprintf(stderr, "nmd-hybrid: bad %s '%s' (N:FILE)\n", a, v);
                return 2;
            }
            i++;
        }
        else if (!strcmp(a, "--redrawn") && v) {
            char *colon = strchr(v, ':');
            if (!colon || nredrawn == MAX_SHOTS) { fprintf(stderr, "nmd-hybrid: bad --redrawn '%s' (N:FILE)\n", v); return 2; }
            redrawn[nredrawn].frame = strtoull(v, NULL, 10);
            redrawn[nredrawn].path = colon + 1;
            nredrawn++;
            i++;
        }
        else if (!strcmp(a, "--screenshot") && v) {
            char *colon = strchr(v, ':');
            if (!colon || nshots == MAX_SHOTS) { fprintf(stderr, "nmd-hybrid: bad --screenshot '%s' (N:FILE)\n", v); return 2; }
            shots[nshots].frame = strtoull(v, NULL, 10);
            shots[nshots].path = colon + 1;
            nshots++;
            i++;
        }
        else if (!strcmp(a, "--region") && v) {
            if (!oracle_parse_region(v, &video, &overseas)) { fprintf(stderr, "nmd-hybrid: bad --region '%s' (jp|us|eu)\n", v); return 2; }
            i++;
        }
        else if (!strcmp(a, "--rom-writes") && v) {
            if (!oracle_parse_rom_writes(v, &rom_writes)) { fprintf(stderr, "nmd-hybrid: bad --rom-writes '%s' (ignore|fatal)\n", v); return 2; }
            i++;
        }
        else if (!strcmp(a, "--mod") && v)        i++;      /* a game mod's switch: the game reads it */
        else if (!strcmp(a, "--pack") && v)       { pack_dir = v; i++; }   /* an art pack (mod) */
        else if (a[0] != '-' && !rom_path)        rom_path = a;
        else { fprintf(stderr, "nmd-hybrid: bad argument '%s' (see hybrid_main.c)\n", a); return 2; }
    }
    if (!rom_path || !frames || !idle || !state_in != !entry) {
        fprintf(stderr, "usage: nmd-hybrid ROM --frames N --idle START:END [--sym FILE] [--input FILE] "
                        "[--trace FILE] [--state-out FILE] [--max-cycles N] [--rom-writes ignore|fatal] "
                        "[--screenshot N:FILE.png]... [--region jp|us|eu] [--native] [--state FILE --pc ADDR] "
                        "[--wav FILE] [--no-c] [--z80-original] [--z80-reset] [--trace-z80-chips] [--frame-hashes FILE] [--savestate-out N:FILE] [--savestate-in N:FILE] [--early-display] [--width N] [--mod NAME[=VALUE]]... [--pack DIR]\n");
        return 2;
    }

    FILE *f = fopen(rom_path, "rb");
    if (!f) { perror(rom_path); return 2; }
    fseek(f, 0, SEEK_END);
    size_t rom_size = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *rom = malloc(rom_size);
    if (!rom || fread(rom, 1, rom_size, f) != rom_size) { perror(rom_path); return 2; }
    fclose(f);

    /* Pad script: per-port arrays for the null host. */
    uint16_t *pads[2] = { NULL, NULL };
    size_t npads = 0;
    if (input) {
        FILE *in = fopen(input, "r");
        if (!in) { perror(input); return 2; }
        char line[128];
        while (fgets(line, sizeof line, in)) {
            unsigned p1 = 0, p2 = 0;
            if (line[0] == '#' || sscanf(line, "%x %x", &p1, &p2) < 1) continue;
            for (int p = 0; p < 2; p++) pads[p] = realloc(pads[p], (npads + 1) * sizeof **pads);
            pads[0][npads] = (uint16_t)p1;
            pads[1][npads] = (uint16_t)p2;
            npads++;
        }
        fclose(in);
    }
    nmd_null_host host = { .script = { pads[0], pads[1] }, .script_len = { npads, npads } };
    nmd_config cfg = { .video = video, .overseas = overseas, .host = nmd_null_host_make(&host), .rom_writes = rom_writes,
                       .early_display = early, .width = width,
                       .no_render = nshots == 0 && nredrawn == 0 && !frame_hashes };   /* draw only for pictures */
    if (wav_path && !nmd_null_host_wav_open(&host, &cfg.host, wav_path)) { perror(wav_path); return 2; }
    null_present = cfg.host.present_frame;
    cfg.host.present_frame = present;
    nmd_game without_c = *game;                         /* --no-c, --z80-original: the reference runs for the C */
    if (no_c) {
        without_c.routines = NULL;
        without_c.routine_count = 0;
    }
    if (z80_original) {
        without_c.z80_routines = nmd_z80_original;
        without_c.z80_routine_count = 1;
    }
    game = &without_c;
    if (no_c && native) { fprintf(stderr, "nmd-hybrid: --no-c and --native exclude each other\n"); return 2; }
    if (!nmd_init(&cfg, game, rom, rom_size)) return 2;
    if (pack_dir && !nmd_pack_load(pack_dir)) return 2;
    nmd_set_smoothing(smoothing);
    nmd_set_fatal_handler(fatal_handler);

    oracle_setup();
    for (int i = 0; i < nsyms; i++)
        if (!oracle_load_syms(syms[i])) { perror(syms[i]); return 2; }
    char lo[64], hi[64] = "";
    uint32_t start, end;
    if (sscanf(idle, "%63[^:]:%63s", lo, hi) != 2 || !oracle_resolve(lo, &start, NULL, NULL) ||
        !oracle_resolve(hi, &end, NULL, NULL)) {
        fprintf(stderr, "nmd-hybrid: bad --idle '%s' (START:END, labels or hex)\n", idle);
        return 2;
    }
    oracle_set_idle(start, end);
    if (line_wait) {                                    /* --line-wait START:END */
        char llo[64], lhi[64] = "";
        uint32_t ls, le;
        if (sscanf(line_wait, "%63[^:]:%63s", llo, lhi) != 2 || !oracle_resolve(llo, &ls, NULL, NULL) ||
            !oracle_resolve(lhi, &le, NULL, NULL)) {
            fprintf(stderr, "bad --line-wait '%s' (START:END, labels or hex)\n", line_wait);
            return 2;
        }
        oracle_set_line_wait(ls, le);
    }
    if (state_in) {
        uint32_t pc;
        if (!oracle_resolve(entry, &pc, NULL, NULL)) { fprintf(stderr, "nmd-hybrid: bad --pc '%s'\n", entry); return 2; }
        if (!nmd_state_load(state_in)) { perror(state_in); return 2; }
        nmd_set_entry(pc);
        if (z80_reset) { m68k_wr16(0xA11200, 0); m68k_wr16(0xA11200, 0x0100); }
    }
    if (!native) oracle_install_hybrid(max_cycles);   /* --native: the engine alone */
    if (cov_path) oracle_enable_coverage();
    do_savestates(0);                                   /* --savestate-in 0:FILE */

    FILE *trace = NULL;
    if (trace_path && !(trace = fopen(trace_path, "w"))) { perror(trace_path); return 2; }
    nmd_trace_open(trace);
    nmd_trace_set_c_stack((uint32_t)rom[0] << 24 | (uint32_t)rom[1] << 16 | (uint32_t)rom[2] << 8 | rom[3]);   /* the initial SSP: the oracle's stack filter, for the C */
    uint64_t done = nmd_run_frames(frames);
    nmd_trace_open(NULL);
    if (trace) fclose(trace);
    if (state_out && !nmd_state_save(state_out)) { perror(state_out); return 2; }
    if (cov_path && !oracle_write_coverage(cov_path)) { perror(cov_path); return 2; }
    printf("%s: %llu frames, %zu routine(s) in C\n", game->name, (unsigned long long)done, game->routine_count);
    nmd_rom_writes_report(stdout, "nmd-hybrid");
    nmd_shutdown();
    if (frame_hashes) fclose(frame_hashes);
    if (!nmd_null_host_wav_close(&host)) { perror(wav_path); return 2; }
    free(rom);
    free(pads[0]);
    free(pads[1]);
    return done == frames && !savestate_failures ? 0 : 1;
}
