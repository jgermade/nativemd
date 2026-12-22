/*
 * test_z80.c - the Z80 side beyond its sound (test_sound.c): the held interrupt line, a
 * program told of a restored state, and the interpreter of original programs (z80interp.c).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nativemd/nativemd.h"
#include "z80interp.h"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static const uint8_t *program;
static size_t program_size;

static void game_main(void)
{
    m68k_wr16(HW_Z80_BUSREQ, 0x0100);
    for (size_t i = 0; i < program_size; i++) m68k_wr8(0xA00000 + (uint32_t)i, program[i]);
    m68k_wr16(HW_Z80_RESET, 0x0000);
    m68k_wr16(HW_Z80_RESET, 0x0100);
    m68k_wr16(HW_Z80_BUSREQ, 0x0000);
    for (;;) wait_vblank();
}

static void (*z80_program)(void);
static void z80_main(void) { z80_program(); }

static unsigned taken, taken_at;
static void z80_int(void) { taken++; taken_at = z80_cycles(); }

static const nmd_routine routines[] = { { 0x000200, game_main, "Main" } };
static const nmd_z80_routine z80_routines[] = { { 0x0000, z80_main, "Z80Main" }, { 0x0038, z80_int, "Z80Int" } };
static nmd_game game = { .name = "z80", .routines = routines, .routine_count = 1 };
static uint8_t rom[0x1000];

static void init(const nmd_z80_routine *z80, size_t n)
{
    memset(rom, 0, sizeof rom);
    memcpy(rom + 0x100, "SEGA MEGA DRIVE ", 16);
    rom[0x004 + 2] = 0x02;                              /* reset PC $200 */
    game.z80_routines = z80;
    game.z80_routine_count = n;
    nmd_config cfg = { .video = NMD_VIDEO_NTSC };
    if (!nmd_init(&cfg, &game, rom, sizeof rom)) { fprintf(stderr, "init failed\n"); exit(2); }
}

/* ---- The interrupt line: held for 228 cycles from the frame's start ------------------- */

static unsigned masked;                                 /* cycles the program keeps it disabled */

static void masked_start(void)
{
    Z80.im = 1;
    z80_wait_vblank();
    z80_delay(masked);
    Z80.iff1 = true;
    z80_delay(4);
    Z80.iff1 = false;
    for (;;) z80_wait_vblank();
}

static void test_held_interrupt(void)
{
    static const struct { unsigned masked, taken; } cases[] = { { 1, 1 }, { 40, 1 }, { 220, 1 }, { 228, 0 }, { 500, 0 } };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        taken = 0;
        masked = cases[i].masked;
        z80_program = masked_start;
        init(z80_routines, 2);
        nmd_run_frames(5);
        CHECK(taken == cases[i].taken, "disabled for %u cycles: taken %u times", masked, taken);
        if (cases[i].taken) CHECK(taken_at == masked + 4, "disabled for %u: taken at %u", masked, taken_at);
        nmd_shutdown();
    }
}

/* ---- A restored state ----------------------------------------------------------------- */

static int starts[4];                                   /* at each start: 1 reset, 2 restored */
static unsigned at_once[4];                             /* interrupts taken in its first cycles */
static int start_count;

static void note_start(void)
{
    Z80.im = 1;
    Z80.iff1 = true;
    taken = 0;
    z80_delay(4);
    if (start_count < 4) {
        at_once[start_count] = taken;
        starts[start_count++] = z80_restored() ? 2 : 1;
    }
    for (;;) z80_wait_vblank();
}

static void test_restored(void)
{
    const char *path = "z80_state.nmds";
    start_count = 0;
    z80_program = note_start;
    init(z80_routines, 2);
    nmd_run_frames(3);
    CHECK(start_count == 1 && starts[0] == 1, "from a reset (%d: %d)", start_count, starts[0]);
    CHECK(nmd_state_save(path), "save");
    CHECK(nmd_state_load(path), "load");
    nmd_run_frames(3);                                  /* the 68000 only waits: no reset of its own */
    CHECK(start_count == 2 && starts[1] == 2, "from a state (%d: %d)", start_count, starts[1]);
    CHECK(at_once[0] == 0 && at_once[1] == 1, "the frame's interrupt (%u, %u)", at_once[0], at_once[1]);
    m68k_wr16(HW_Z80_RESET, 0x0000);
    m68k_wr16(HW_Z80_RESET, 0x0100);
    nmd_run_frames(3);
    CHECK(start_count == 3 && starts[2] == 1, "from a reset after it (%d: %d)", start_count, starts[2]);
    nmd_shutdown();
    remove(path);
}

/* ---- An original program, interpreted --------------------------------------------------- */

static const uint8_t original[] = {
    0xF3,                                               /* 0000 di */
    0x31, 0x00, 0x20,                                   /*      ld sp,2000 */
    0xED, 0x56,                                         /*      im 1 */
    0xC3, 0x40, 0x00,                                   /*      jp 0040 */
    [0x38] =
    0x22, 0x00, 0x10,                                   /* 0038 ld (1000),hl: turns in the frame */
    0x21, 0x00, 0x00,                                   /*      ld hl,0 */
    0xFB,                                               /*      ei */
    0xC9,                                               /*      ret */
    0x3E, 0x15, 0xC6, 0x27, 0x27, 0x32, 0x10, 0x10,     /* 0040 ld a,15; add a,27; daa; ld (1010),a: 42 */
    0x3E, 0x7F, 0xC6, 0x01, 0xF5, 0xC1, 0x79,           /*      ld a,7F; add a,1; push af; pop bc; ld a,c */
    0x32, 0x11, 0x10,                                   /*      ld (1011),a: S H V = 94 */
    0xDD, 0x21, 0x20, 0x10,                             /*      ld ix,1020 */
    0xDD, 0x36, 0x02, 0x5A,                             /*      ld (ix+2),5A */
    0xDD, 0xCB, 0x02, 0xC6,                             /*      set 0,(ix+2): 5B */
    0x21, 0x00, 0x00, 0x11, 0x30, 0x10,                 /*      ld hl,0; ld de,1030 */
    0x01, 0x06, 0x00, 0xED, 0xB0,                       /*      ld bc,6; ldir: the first six bytes */
    0x21, 0x34, 0x12, 0x11, 0x35, 0x12, 0xB7,           /*      ld hl,1234; ld de,1235; or a */
    0xED, 0x52, 0x22, 0x12, 0x10,                       /*      sbc hl,de; ld (1012),hl: FFFF */
    0x3E, 0x01, 0xED, 0x44, 0x1F, 0x32, 0x14, 0x10,     /*      ld a,1; neg (FF, C); rra: FF; ld (1014),a */
    0x06, 0x05, 0xAF, 0x3C, 0x10, 0xFD,                 /*      ld b,5; xor a; inc a; djnz: 5 */
    0x32, 0x15, 0x10,                                   /*      ld (1015),a */
    0x21, 0x00, 0x00, 0xFB,                             /*      ld hl,0; ei */
    0x23,                                               /*      inc hl            6 */
    0xDD, 0xCB, 0x02, 0x7E,                             /*      bit 7,(ix+2)     20 */
    0xDD, 0x34, 0x03,                                   /*      inc (ix+3)       23 */
    0x18, 0xF6,                                         /*      jr to inc hl     12 */
};

static void test_interpreter(void)
{
    program = original;
    program_size = sizeof original;
    init(nmd_z80_original, 1);
    nmd_run_frames(6);
    const uint8_t *r = nmd_z80_ram();
    CHECK(r[0x1010] == 0x42, "daa: %02X", r[0x1010]);
    CHECK(r[0x1011] == 0x94, "flags of 7F + 1: %02X", r[0x1011]);
    CHECK(r[0x1022] == 0x5B, "set 0,(ix+2): %02X", r[0x1022]);
    CHECK(!memcmp(r + 0x1030, original, 6), "ldir");
    CHECK(r[0x1012] == 0xFF && r[0x1013] == 0xFF, "sbc hl,de: %02X%02X", r[0x1013], r[0x1012]);
    CHECK(r[0x1014] == 0xFF, "neg, rra: %02X", r[0x1014]);
    CHECK(r[0x1015] == 5, "djnz: %02X", r[0x1015]);
    /* 59736 cycles in a frame, 53 of the interrupt, 61 a turn */
    unsigned turns = r[0x1000] | r[0x1001] << 8;
    CHECK(turns == 978 || turns == 979, "turns in a frame: %u", turns);
    CHECK(nmd_z80_original_coverage()[0x0038] == 1 && nmd_z80_original_coverage()[0x0010] == 0, "coverage");
    nmd_shutdown();
    program_size = 0;
}

int main(void)
{
    test_held_interrupt();
    test_restored();
    test_interpreter();
    if (failures) { fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    printf("z80: all passed\n");
    return 0;
}
