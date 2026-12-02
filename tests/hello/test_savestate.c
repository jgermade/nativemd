/*
 * test_savestate - savestates (nmd_savestate_save / _load) on the hello ROM.
 *
 * Usage: test_savestate HELLO.bin DIR
 *
 * Save at frame 4, run 6 frames; load, run 6 frames: the same machine state and picture.
 * The same from a fresh machine loading before its first frame. Refusals: before the game
 * runs, a file that is no savestate, another game, another ROM.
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

static uint16_t script[64];
static nmd_null_host host_state;

static bool start(const nmd_game *game, const uint8_t *rom, size_t size)
{
    memset(&host_state, 0, sizeof host_state);
    host_state.script[0] = script;
    host_state.script_len[0] = 64;
    nmd_config cfg = { .video = NMD_VIDEO_NTSC, .host = nmd_null_host_make(&host_state) };
    return nmd_init(&cfg, game, rom, size);
}

typedef struct { nmd_state_image st; uint32_t fb[NMD_FB_STRIDE * 240]; } snapshot;

static void snap(snapshot *s)
{
    nmd_state_capture(&s->st);
    int w, h;
    const uint32_t *fb = nmd_framebuffer(&w, &h);
    memcpy(s->fb, fb, sizeof s->fb);
}

static void same(const snapshot *a, const snapshot *b, const char *what)
{
    CHECK(!memcmp(&a->st.regs, &b->st.regs, sizeof a->st.regs), "%s: registers differ", what);
    CHECK(!memcmp(a->st.ram, b->st.ram, sizeof a->st.ram), "%s: RAM differs", what);
    CHECK(!memcmp(a->st.vram, b->st.vram, sizeof a->st.vram), "%s: VRAM differs", what);
    CHECK(!memcmp(a->st.cram, b->st.cram, sizeof a->st.cram), "%s: CRAM differs", what);
    CHECK(!memcmp(a->st.vdp_reg, b->st.vdp_reg, sizeof a->st.vdp_reg), "%s: VDP registers differ", what);
    CHECK(!memcmp(a->fb, b->fb, sizeof a->fb), "%s: pictures differ", what);
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: %s HELLO.bin DIR\n", argv[0]); return 2; }
    size_t rom_size;
    uint8_t *rom = read_file(argv[1], &rom_size);
    if (!rom) return 2;
    char path[1024], bad[1024], msg[128];
    snprintf(path, sizeof path, "%s/hello.nmsv", argv[2]);
    snprintf(bad, sizeof bad, "%s/hello-bad.nmsv", argv[2]);
    for (int i = 3; i < 64; i++) script[i] = NMD_PAD_START;
    static snapshot after, loaded, fresh;

    if (!start(&hello_game, rom, rom_size)) return 2;
    CHECK(!nmd_savestate_save(path, msg, sizeof msg), "saved before the game started");
    nmd_run_frames(4);
    CHECK(nmd_savestate_save(path, msg, sizeof msg), "save: %s", msg);
    nmd_run_frames(6);
    snap(&after);
    CHECK(nmd_savestate_load(path, msg, sizeof msg), "load: %s", msg);
    nmd_run_frames(6);
    snap(&loaded);
    same(&after, &loaded, "loaded in the same run");
    nmd_shutdown();

    if (!start(&hello_game, rom, rom_size)) return 2;
    CHECK(nmd_savestate_load(path, msg, sizeof msg), "load before the first frame: %s", msg);
    nmd_run_frames(6);
    snap(&fresh);
    same(&after, &fresh, "loaded by a fresh machine");
    uint8_t *r = nmd_ram();
    CHECK((r[0] << 8 | r[1]) == 10, "frame counter %u", r[0] << 8 | r[1]);

    /* Refusals. */
    size_t n;
    uint8_t *file = read_file(path, &n);
    FILE *f = fopen(bad, "wb");
    fwrite(file, 1, 20, f);                                     /* not even a header */
    fclose(f);
    CHECK(!nmd_savestate_load(bad, msg, sizeof msg) && !strcmp(msg, "not a savestate"), "header: %s", msg);
    f = fopen(bad, "wb");
    fwrite(file, 1, 100, f);                                    /* truncated */
    fclose(f);
    CHECK(!nmd_savestate_load(bad, msg, sizeof msg) && strstr(msg, "damaged"), "truncated: %s", msg);
    file[26] ^= 0x20;                                           /* "Hello" */
    f = fopen(bad, "wb"); fwrite(file, 1, n, f); fclose(f);
    CHECK(!nmd_savestate_load(bad, msg, sizeof msg) && strstr(msg, "another game"), "other game: %s", msg);
    CHECK(!nmd_savestate_load("/nonexistent/x.nmsv", msg, sizeof msg) && strstr(msg, "cannot read"), "missing: %s", msg);
    nmd_shutdown();
    rom[0xFFF] ^= 1;                                            /* another ROM */
    if (!start(&hello_game, rom, rom_size)) return 2;
    CHECK(!nmd_savestate_load(path, msg, sizeof msg) && strstr(msg, "another ROM"), "other ROM: %s", msg);
    nmd_game none = hello_game;
    none.resume = NULL;
    nmd_shutdown();
    if (!start(&none, rom, rom_size)) return 2;
    nmd_run_frames(2);
    CHECK(!nmd_savestate_save(bad, msg, sizeof msg) && strstr(msg, "no savestates"), "no resume: %s", msg);
    nmd_shutdown();
    free(file);
    free(rom);
    if (failures) { fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    printf("savestates: ok\n");
    return 0;
}
