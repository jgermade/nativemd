/*
 * test_linewait - wait_line / wait_line_until (machine.h, contract "Line waits") on the
 * hello ROM's hardware set-up, with a main routine of its own: HINT every 28 lines (8 a
 * frame of 224 lines, hello's HInt counting them), the main code waiting for each HINT in
 * turn. Checks: the main code resumes once after each HINT of the frame, then waits for the
 * frame; the per-line resumes cost no frames; a frame where the wait is still pending at
 * the end of the display goes on into the next frame's lines.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nativemd/nativemd.h"
#include "hello_layout.h"

extern const nmd_game hello_game;

static int failures;
#define CHECK(cond, ...) do { \
    if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
                   fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static uint16_t hints(void) { return (uint16_t)(nmd_ram()[4] << 8 | nmd_ram()[5]); }
static uint16_t seen;
static bool new_hint(void *u) { (void)u; return m68k_rd16(HELLO_RAM_HINTS) != seen; }

static unsigned resumes_in_frame[8], frame_log;
static uint16_t at_resume[64];
static unsigned nresumes;

static void test_main(void)
{
    m68k_wr16(HW_VDP_CTRL, 0x8014);     /* HINT on */
    m68k_wr16(HW_VDP_CTRL, 0x8A1B);     /* every 28 lines */
    m68k_wr16(HW_VDP_CTRL, 0x8164);     /* display on, VINT on */
    M68K.sr = 0x2000;
    wait_vblank();
    for (;;) {
        seen = m68k_rd16(HELLO_RAM_HINTS);
        wait_line_until(new_hint, NULL);               /* the next HINT */
        if (nresumes < 64) at_resume[nresumes++] = hints();
        uint64_t f = nmd_frame_count();
        if (f < 8) resumes_in_frame[f]++;
        frame_log = (unsigned)f;
        if (hints() % 16 == 8) wait_vblank();          /* in even frames: the frame after the 8th */
    }
}

static void test_vint(void) {}

static uint8_t *read_file(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return NULL; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc((size_t)n);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(buf); return NULL; }
    fclose(f);
    *size = (size_t)n;
    return buf;
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s HELLO.bin\n", argv[0]); return 2; }
    size_t size;
    uint8_t *rom = read_file(argv[1], &size);
    if (!rom) return 2;
    nmd_routine table[16];
    size_t n = 0;
    for (size_t i = 0; i < hello_game.routine_count && n < 16; i++) {
        table[n] = hello_game.routines[i];
        if (table[n].addr == HELLO_ADDR_MAIN) table[n].fn = test_main;
        if (table[n].addr == HELLO_ADDR_VINT) table[n].fn = test_vint;
        n++;
    }
    nmd_game game = hello_game;
    game.routines = table;
    game.routine_count = n;
    game.resume = NULL;
    nmd_null_host host = { 0 };
    nmd_config cfg = { .video = NMD_VIDEO_NTSC, .host = nmd_null_host_make(&host) };
    if (!nmd_init(&cfg, &game, rom, size)) return 2;
    nmd_run_frames(5);
    /* Frame 0's display (before its first frame wait) takes 8 HINTs. Frame 1: the main code
     * resumed after each of the next 8 (9..16), no frame wait after the 16th (16 % 16 != 8):
     * still waiting at the display's end, it goes on in frame 2's lines (17..24, then the
     * frame wait), frame 3 (25..32, still waiting) and so on: 8 resumes a frame, each after
     * the next HINT, the waits carried across frames. */
    CHECK(resumes_in_frame[1] == 8, "frame 1: %u resumes", resumes_in_frame[1]);
    CHECK(resumes_in_frame[2] == 8, "frame 2: %u resumes", resumes_in_frame[2]);
    CHECK(resumes_in_frame[3] == 8, "frame 3: %u resumes", resumes_in_frame[3]);
    for (unsigned i = 0; i < nresumes && i < 32; i++)
        CHECK(at_resume[i] == i + 9, "resume %u: after %u HINTs", i, at_resume[i]);
    CHECK(nmd_frame_count() == 5, "frames %llu", (unsigned long long)nmd_frame_count());
    nmd_shutdown();
    free(rom);
    if (failures) { fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    printf("line waits: ok (%u resumes)\n", nresumes);
    return 0;
}
