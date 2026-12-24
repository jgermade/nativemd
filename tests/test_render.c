/*
 * test_render.c - the VDP renderer (src/render.c) on hand-made VRAM, CRAM, VSRAM and
 * registers: the backdrop, plane B and A tiles with flips and palettes, priorities
 * between planes and sprites, horizontal scroll per line, the window, the sprite link
 * list and its per-line limit, the display-off backdrop; the wide picture; art packs.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nativemd/nativemd.h"

static int failures;
#define CHECK(cond, ...) do { \
    if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
                   fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static void idle(void) { for (;;) wait_vblank(); }
static const nmd_routine routines[] = { { 0x000200, idle, "Idle" } };
static const nmd_game game = { .name = "render", .routines = routines, .routine_count = 1 };
static uint8_t rom[0x1000];

#define RED   0xFFFF0000u
#define GREEN 0xFF00FF00u
#define BLUE  0xFF0000FFu
#define WHITE 0xFFFFFFFFu

static uint8_t *vram, *reg;
static uint16_t *cram, *vsram;

static unsigned setup_width;                           /* nmd_config.width (0: the hardware's) */

static void setup(void)
{
    memset(rom, 0, sizeof rom);
    memcpy(rom + 0x100, "SEGA MEGA DRIVE ", 16);
    rom[0x004 + 2] = 0x02;                              /* reset PC $200 */
    nmd_config cfg = { .video = NMD_VIDEO_NTSC, .width = setup_width };
    if (!nmd_init(&cfg, &game, rom, sizeof rom)) { fprintf(stderr, "init failed\n"); exit(2); }
    vram = nmd_vram(); reg = nmd_vdp_regs(); cram = nmd_cram(); vsram = nmd_vsram();
    reg[1] = 0x44;                                      /* display on, mode 5, 224 lines */
    reg[2] = 0x30;                                      /* plane A at $C000 */
    reg[4] = 0x07;                                      /* plane B at $E000 */
    reg[5] = 0x7C;                                      /* sprites at $F800 */
    reg[7] = 0x05;                                      /* backdrop: colour 5 */
    reg[12] = 0x81;                                     /* H40 */
    reg[13] = 0x3F;                                     /* H scroll at $FC00 */
    reg[16] = 0x01;                                     /* 64x32 planes */
    cram[5] = 0x0E00;                                   /* blue */
    cram[3] = 0x000E;                                   /* red */
    cram[4] = 0x00E0;                                   /* green */
    cram[16 + 2] = 0x0EEE;                              /* palette line 1, colour 2: white */
    /* Tile 1: top-left pixel colour 3; tile 2: all colour 4; tile 3: all colour 2. */
    vram[32 * 1] = 0x30;
    memset(vram + 32 * 2, 0x44, 32);
    memset(vram + 32 * 3, 0x22, 32);
    vram[0xF800 + 0] = 0; vram[0xF800 + 1] = 0;         /* sprite 0 off screen, end of list */
}

static void put16(unsigned a, uint16_t v) { vram[a] = (uint8_t)(v >> 8); vram[a + 1] = (uint8_t)v; }
static void sprite(unsigned i, unsigned y, unsigned size, unsigned link, uint16_t name, unsigned x)
{
    unsigned a = 0xF800 + i * 8;
    put16(a, (uint16_t)y); vram[a + 2] = (uint8_t)size; vram[a + 3] = (uint8_t)link;
    put16(a + 4, name); put16(a + 6, (uint16_t)x);
}
static uint32_t pixel(int x, int y)
{
    int w, h;
    const uint32_t *fb = nmd_framebuffer(&w, &h);
    return fb[y * NMD_FB_STRIDE + x];
}

/* A wide picture (nmd_config.width, a mod): more of the plane; sprites past X 383. */
static void test_wide(void)
{
    setup_width = 400;
    setup();
    put16(0xE000 + 41 * 2, 0x0002);                      /* plane B (41,0): view x 328-335, picture x 368-375 */
    put16(0xE000 + 63 * 2, 0x0002);                      /* plane B (63,0): view x -8..-1, picture x 32-39 */
    sprite(0, 128 + 40, 0, 1, 0x2003, 128 + 340);       /* view x 340: picture x 380 */
    sprite(1, 128 + 50, 0, 2, 0x2003, 128 - 30);        /* view x -30: picture x 10 */
    sprite(2, 128 + 60, 0, 0, 0x2003, 128 + 72);        /* an ordinary one: picture x 112 */
    nmd_run_frames(1);
    int w, h;
    nmd_framebuffer(&w, &h);
    CHECK(w == 400 && h == 224, "wide: %dx%d", w, h);
    CHECK(pixel(368, 0) == GREEN && pixel(367, 0) == BLUE && pixel(376, 0) == BLUE, "wide: plane right of the view");
    CHECK(pixel(32, 0) == GREEN && pixel(31, 0) == BLUE && pixel(40, 0) == BLUE, "wide: plane left of the view (wrapping): %08X %08X %08X", pixel(31, 0), pixel(32, 0), pixel(40, 0));
    CHECK(pixel(380, 40) == WHITE && pixel(387, 40) == WHITE && pixel(379, 40) == BLUE, "wide: sprite right of the view");
    CHECK(pixel(10, 50) == WHITE && pixel(9, 50) == BLUE, "wide: sprite left of the view");
    CHECK(pixel(112, 60) == WHITE && pixel(72, 60) == BLUE, "wide: ordinary sprite, shifted with the view");

    /* The ends blanked: plane A on line 8 at picture x 32-39, 40-47 (the view's first
     * cell) and 368-375. */
    put16(0xC000 + (64 + 63) * 2, 0x2003);
    put16(0xC000 + (64 + 0) * 2, 0x2003);
    put16(0xC000 + (64 + 41) * 2, 0x2003);
    nmd_run_frames(1);
    CHECK(pixel(32, 8) == WHITE && pixel(40, 8) == WHITE && pixel(368, 8) == WHITE, "wide: plane A at the ends");
    nmd_wide_blank(36, 8);
    nmd_run_frames(1);
    CHECK(pixel(32, 8) == 0xFF000000u && pixel(0, 100) == 0xFF000000u && pixel(36, 8) == WHITE &&
          pixel(368, 8) == WHITE && pixel(392, 100) == 0xFF000000u && pixel(391, 100) == BLUE, "wide: the ends blanked");
    nmd_wide_blank(100, 100);                           /* clamped to the sides: 40 */
    nmd_run_frames(1);
    CHECK(pixel(39, 8) == 0xFF000000u && pixel(40, 8) == WHITE && pixel(368, 8) == 0xFF000000u &&
          pixel(359, 100) == BLUE, "wide: blanked up to the view only");
    nmd_wide_extend(true);
    sprite(0, 128 + 8, 0, 0, 0x0002, 128 - 30);         /* view x -30: over the side */
    nmd_run_frames(1);
    CHECK(pixel(0, 8) == WHITE && pixel(39, 8) == WHITE && pixel(367, 8) == pixel(359, 8) && pixel(399, 8) == pixel(359, 8) &&
          pixel(0, 100) == BLUE, "wide: the ends as the view's edges");
    CHECK(pixel(10, 9) == WHITE || pixel(10, 9) == GREEN, "wide: a sprite over them: %08X", pixel(10, 9));
    nmd_wide_extend(false);
    sprite(0, 0, 0, 0, 0x0002, 0);
    /* The per-line limits in a wide picture: 21 sprites in the view on a line, the 21st
     * dropped as on the VDP; one wholly in the left side drawn without counting. */
    nmd_wide_blank(0, 0);
    for (unsigned i = 1; i <= 21; i++) sprite(i, 128 + 100, 0, i + 1, 0x2003, 128 + 8 * i);
    sprite(22, 128 + 100, 0, 0, 0x2003, 128 - 30);      /* view x -30: in the side */
    sprite(0, 0, 0, 1, 0x0002, 0);
    nmd_run_frames(1);
    CHECK(pixel(40 + 8 * 20, 100) == WHITE && pixel(40 + 8 * 21, 100) != WHITE,
          "wide: the view's 21st sprite on a line dropped: %08X", pixel(40 + 8 * 21, 100));
    CHECK(pixel(10, 100) == WHITE, "wide: a sprite in the side drawn without counting: %08X", pixel(10, 100));
    sprite(0, 0, 0, 0, 0x0002, 0);
    nmd_wide_blank(0, 0);

    /* The widest: the right side past X 511 with X's bit 9; the same 9 bits without it are
     * left of the picture; 512 is not X 0, the mask. */
    setup_width = 480;
    setup();
    put16(0xE000 + 49 * 2, 0x0002);                      /* plane B (49,0): view x 392-399, the last cell */
    sprite(0, 128 + 40, 0, 1, 0x2003, 128 + 72);
    sprite(1, 128 + 40, 0, 2, 0x2003, 512);             /* view x 384: picture x 464 */
    sprite(2, 128 + 40, 0, 3, 0x2003, 520);             /* 392: 472 */
    sprite(3, 128 + 40, 0, 4, 0x2003, 128 + 88);        /* not masked */
    sprite(4, 128 + 50, 0, 0, 0x2003, 8);               /* view x -120: out */
    nmd_run_frames(1);
    nmd_framebuffer(&w, &h);
    CHECK(w == 480 && h == 224, "widest: %dx%d", w, h);
    CHECK(pixel(472, 0) == GREEN && pixel(479, 0) == GREEN && pixel(471, 0) == BLUE, "widest: the plane's last cell");
    CHECK(pixel(464, 40) == WHITE && pixel(479, 40) == WHITE && pixel(463, 40) == BLUE, "widest: sprites past X 511");
    CHECK(pixel(168, 40) == WHITE, "widest: X 512 does not mask");
    CHECK(pixel(0, 50) == BLUE && pixel(472, 50) == BLUE, "widest: X 8 out of the picture");
    setup_width = 0;
}

/* Art packs (nmd_pack_*, a mod): an alpha for a tile's colours, an image replacing a tile
 * (flipped as the tile), an entry for one palette line, sprites blended over planes. */
static uint32_t mix(uint32_t over, uint32_t under, unsigned alpha)
{
    uint32_t r = 0xFF000000u;
    for (int sh = 0; sh < 24; sh += 8)
        r |= (uint32_t)((((over >> sh) & 0xFF) * alpha + ((under >> sh) & 0xFF) * (255 - alpha) + 127) / 255) << sh;
    return r;
}

/* Interlace mode 2: the even field, both, both side by side. */
static void test_interlace(void)
{
    uint8_t *r = nmd_vdp_regs(), was = r[12];
    int w, h, vw, vh;
    memset(nmd_vram(), 0, 65536);
    r[1] |= 0x40;
    nmd_cram()[1] = 0x00E;
    nmd_cram()[2] = 0x0E0;
    r[12] = 0x87;                                     /* H40, 448 lines */
    for (int y = 0; y < 16; y++) memset(nmd_vram() + 2 * 64 + y * 4, y & 1 ? 0x22 : 0x11, 4);
    put16(0xE000, 2);                                   /* plane B: a cell at the top left, */
    put16(0xE000 + 14 * 128 + 2, 2);                    /* one at line 224, column 1 */
    nmd_run_frames(1);
    const uint32_t *p = nmd_framebuffer(&w, &h);
    CHECK(w == 320 && h == 224, "one field: %d x %d", w, h);
    uint32_t even = p[0], odd;
    CHECK(p[nmd_framebuffer_stride()] == even, "one field: the even lines only");
    nmd_set_interlace(NMD_INTERLACE_FULL, 0);
    nmd_run_frames(1);
    p = nmd_framebuffer(&w, &h);
    nmd_framebuffer_view(&vw, &vh);
    unsigned st = nmd_framebuffer_stride();
    odd = p[st];
    CHECK(w == 320 && h == 448 && vw == 320 && vh == 224, "both fields: %d x %d for %d x %d", w, h, vw, vh);
    CHECK(p[0] == even && odd != even && p[2 * st] == even && p[15 * st] == odd && p[16 * st] == BLUE, "both fields: the lines in turns");
    CHECK(p[224 * st + 8] == even && p[225 * st + 8] == odd, "both fields: the lower half");
    nmd_set_interlace(NMD_INTERLACE_SIDES, 216);
    nmd_render_again();
    p = nmd_framebuffer(&w, &h);
    nmd_framebuffer_view(&vw, &vh);
    st = nmd_framebuffer_stride();
    CHECK(w == 648 && h == 216 && vw == 648 && vh == 216, "side by side: %d x %d for %d x %d", w, h, vw, vh);
    CHECK(p[0] == even && p[st] == odd && p[320] == 0xFF000000u && p[328] == BLUE && p[336] == even && p[st + 336] == odd, "side by side: the halves");
    r[12] = was;
    nmd_run_frames(1);
    nmd_framebuffer(&w, &h);
    CHECK(w == 320 && h == 224, "not interlaced: as usual, %d x %d", w, h);
    nmd_set_interlace(NMD_INTERLACE_FIELD, 0);
}

static void test_pack(void)
{
    setup();
    uint8_t green[32], one[32];
    memcpy(green, vram + 32 * 2, 32);                   /* tile 2: all colour 4 */
    memcpy(one, vram + 32 * 1, 32);                     /* tile 1: top-left pixel colour 3 */
    put16(0xC000, 0x0002);                              /* plane A (0,0): tile 2 */
    put16(0xC000 + 2, 0x2002);                          /* (1,0): tile 2, palette line 1 */
    nmd_run_frames(1);
    CHECK(pixel(0, 0) == GREEN && !nmd_pack_active(), "pack: none yet");

    nmd_pack_alpha(green, 0, 128);                      /* line 0 only */
    nmd_run_frames(1);
    CHECK(pixel(0, 0) == mix(GREEN, BLUE, 128), "pack: alpha over the backdrop: %08X", pixel(0, 0));
    CHECK(pixel(8, 0) == 0xFF000000u, "pack: another line untouched: %08X", pixel(8, 0));   /* line 1, colour 4: black */

    put16(0xE000, 0x2003);                              /* plane B below: tile 3, line 1 (white) */
    nmd_run_frames(1);
    CHECK(pixel(0, 0) == mix(GREEN, WHITE, 128), "pack: alpha over plane B: %08X", pixel(0, 0));

    sprite(0, 128 + 0, 0, 0, 0x0002, 128 + 0);          /* a sprite of tile 2 on top */
    nmd_run_frames(1);
    CHECK(pixel(0, 0) == mix(GREEN, mix(GREEN, WHITE, 128), 128), "pack: sprite over plane A over plane B: %08X", pixel(0, 0));
    sprite(0, 128 + 0, 0, 1, 0x0002, 128 + 0);          /* the translucent sprite first, */
    sprite(1, 128 + 0, 0, 0, 0x2003, 128 + 0);          /* an opaque one (white) behind it */
    nmd_run_frames(1);
    CHECK(pixel(0, 0) == mix(GREEN, WHITE, 128), "pack: the sprite behind a translucent one: %08X", pixel(0, 0));
    uint8_t dots[32] = { 0 };                           /* tile 4: a translucent tile, mostly index 0 */
    dots[0] = 0x40;
    memcpy(vram + 32 * 4, dots, 32);
    nmd_pack_alpha(dots, -1, 128);
    sprite(0, 128 + 0, 0, 1, 0x0004, 128 + 0);
    nmd_run_frames(1);
    CHECK(pixel(1, 0) == WHITE && pixel(0, 0) == mix(GREEN, WHITE, 128),
          "pack: through a translucent sprite's empty pixels, the sprite behind is opaque: %08X %08X", pixel(1, 0), pixel(0, 0));
    sprite(1, 128 + 0, 0, 0, 0x0002, 128 + 0);          /* translucent behind translucent: */
    nmd_run_frames(1);                                  /* the first only (no double blend) */
    CHECK(pixel(0, 0) == mix(GREEN, mix(GREEN, WHITE, 128), 128),   /* sprite 0, plane A, plane B */
          "pack: two translucent sprites not blended twice: %08X", pixel(0, 0));
    sprite(0, 0, 0, 0, 0x0002, 0);

    uint32_t img[64] = { 0 };
    img[7] = 0xFFFFFF00u;                               /* stored column 7 of row 0: yellow */
    nmd_pack_image(one, -1, img);
    put16(0xC000 + 4, 0x0001);                          /* (2,0): tile 1 */
    put16(0xC000 + 6, 0x0801);                          /* (3,0): tile 1, H flip */
    nmd_run_frames(1);
    CHECK(pixel(16, 0) == BLUE && pixel(23, 0) == 0xFFFFFF00u, "pack: image (its alpha 0 hides the tile's own pixel): %08X %08X", pixel(16, 0), pixel(23, 0));
    CHECK(pixel(24, 0) == 0xFFFFFF00u && pixel(31, 0) == BLUE, "pack: image flipped as the tile");

    uint8_t by_index[16];
    memset(by_index, 255, sizeof by_index);
    by_index[4] = 64;                                   /* colour 4 (green) at 64, the rest opaque */
    nmd_pack_alphas(green, 0, by_index);
    nmd_run_frames(1);
    CHECK(pixel(0, 0) == mix(GREEN, WHITE, 64), "pack: alpha by colour index: %08X", pixel(0, 0));

    /* hblend: plane A tile 5 with colour 4 (green) in even columns, empty in odd ones, over
     * plane B's white: the stripes merged. */
    uint8_t stripes[32];
    memset(stripes, 0x40, 32);
    memcpy(vram + 32 * 5, stripes, 32);
    /* A replacement pattern: tile 5's empty columns filled with colour 4, alpha 64 by index. */
    uint8_t full[32];
    memset(full, 0x44, 32);
    nmd_pack_clear();
    put16(0xC000 + 64 * 2 * 2, 0x0005);
    put16(0xE000 + 64 * 2 * 2, 0x2003);
    put16(0xE000 + 64 * 2 * 2 + 2, 0x2003);
    nmd_pack_pattern(stripes, -1, full);
    nmd_pack_alphas(stripes, -1, by_index);              /* colour 4 at 64 */
    nmd_run_frames(1);
    CHECK(pixel(2, 16) == mix(GREEN, WHITE, 64) && pixel(3, 16) == mix(GREEN, WHITE, 64),
          "pattern: the filled pixel drawn like the others: %08X %08X", pixel(2, 16), pixel(3, 16));

    nmd_pack_clear();
    put16(0xC000 + 64 * 2 * 2, 0x0005);                 /* plane A (0,2): tile 5, line 16 */
    put16(0xE000 + 64 * 2 * 2, 0x2003);                 /* plane B below: white */
    put16(0xE000 + 64 * 2 * 2 + 2, 0x2003);
    nmd_run_frames(1);
    CHECK(pixel(2, 16) == GREEN && pixel(3, 16) == WHITE, "hblend: sharp stripes before");
    nmd_pack_hblend(stripes, -1, NMD_PACK_PLANE_B);    /* another layer: nothing */
    nmd_run_frames(1);
    CHECK(pixel(2, 16) == GREEN && pixel(3, 16) == WHITE, "hblend: only in its layers");
    nmd_pack_hblend(stripes, -1, NMD_PACK_PLANE_A);
    nmd_run_frames(1);
    /* 1-2-1: green between whites and white between greens both give (128, 255, 128). */
    CHECK(pixel(2, 16) == 0xFF80FF80u && pixel(3, 16) == 0xFF80FF80u, "hblend: stripes merged: %08X %08X",
          pixel(2, 16), pixel(3, 16));
    CHECK(pixel(9, 16) == WHITE, "hblend: plane B beside the tile untouched: %08X", pixel(9, 16));
    /* A sprite in front: opaque, the stripes behind it do not blur it; translucent, they show
     * through it merged. */
    sprite(0, 128 + 16, 0, 0, 0x0002, 128 + 0);
    nmd_run_frames(1);
    CHECK(pixel(2, 16) == GREEN && pixel(3, 16) == GREEN, "hblend: behind an opaque sprite: %08X", pixel(3, 16));
    nmd_pack_alpha(green, 0, 128);
    nmd_run_frames(1);
    CHECK(pixel(2, 16) == 0xFF40FF40u && pixel(3, 16) == 0xFF40FF40u, "hblend: behind a translucent sprite: %08X %08X",
          pixel(2, 16), pixel(3, 16));
    nmd_pack_alpha(green, 0, 255);
    sprite(0, 0, 0, 0, 0x0002, 0);

    /* An entry for one flip: tile 1 H-flipped at (3,0) drawn with the image, unflipped at
     * (2,0) as the tile itself. */
    nmd_pack_clear();
    nmd_pack_select_flip(1);
    nmd_pack_image(one, -1, img);
    nmd_pack_select_flip(-1);
    nmd_run_frames(1);
    CHECK(pixel(16, 0) == RED && pixel(31, 0) == BLUE && pixel(24, 0) == 0xFFFFFF00u,
          "pack: an entry for the H flip only: %08X %08X", pixel(16, 0), pixel(24, 0));

    /* Variants: tile 2 across 16 cells of plane B's row 4; 4 replacements (colours 2, 3, 4, 5:
     * black, red, green, blue); the cells pick by place: more than one shows, and each
     * keeps its own on the next frame. */
    nmd_pack_clear();
    uint8_t var[4][32];
    for (int v = 0; v < 4; v++) memset(var[v], (2 + v) * 0x11, 32);
    for (unsigned c = 0; c < 16; c++) put16(0xE000 + (4 * 64 + c) * 2, 0x0002);
    nmd_pack_pattern_variants(green, -1, 4, (const uint8_t (*)[32])var);
    nmd_run_frames(1);
    uint32_t seen[16];
    int distinct = 0;
    for (unsigned c = 0; c < 16; c++) {
        seen[c] = pixel((int)c * 8, 32);
        bool dup = false;
        for (unsigned k = 0; k < c; k++) dup |= seen[k] == seen[c];
        distinct += !dup;
    }
    nmd_run_frames(1);
    bool same = true;
    for (unsigned c = 0; c < 16; c++) same &= pixel((int)c * 8, 32) == seen[c];
    CHECK(distinct > 1 && same, "pack: variants by place (%d distinct, stable %d)", distinct, same);
    /* By column: plane B's cells (0, 4) and (0, 5) with the tile draw the same variant. */
    put16(0xE000 + (5 * 64 + 0) * 2, 0x0002);
    nmd_pack_variants_by_column(green, -1, true);
    nmd_run_frames(1);
    CHECK(pixel(0, 32) == pixel(0, 40), "pack: variants by column: %08X %08X", pixel(0, 32), pixel(0, 40));

    /* A column signal: plane B's cells (0, 4) and (0, 5) with the tile; column 0's signal
     * colour 3 (red) at rows 32-39, 4 (green) at 40-47, the rest 2; an offset of 8 on
     * column 0 shifts it up by a cell. */
    static uint8_t sig[8][32];
    memset(sig, 2, sizeof sig);
    for (int r = 0; r < 8; r++) { sig[0][r] = 3; sig[0][8 + r] = 4; }   /* rows 32-39 = 0-7 mod 32 */
    nmd_pack_column_signal(green, -1, (const uint8_t (*)[32])sig);
    nmd_run_frames(1);
    CHECK(pixel(0, 32) == RED && pixel(0, 40) == GREEN && pixel(1, 32) == 0xFF000000u,
          "pack: column signal: %08X %08X %08X", pixel(0, 32), pixel(0, 40), pixel(1, 32));
    static uint8_t offs[512];
    offs[0] = 8;
    nmd_pack_column_offsets(1, offs);
    nmd_run_frames(1);
    CHECK(pixel(0, 32) == GREEN && pixel(1, 32) == 0xFF000000u, "pack: column offsets: %08X", pixel(0, 32));
    offs[0] = 0;
    nmd_pack_column_offsets(1, offs);
    nmd_pack_column_signal_mask(green, -1, 1u << 0);    /* only empty pixels: tile 2 has none */
    nmd_run_frames(1);
    uint32_t masked = pixel(0, 32);
    nmd_pack_column_signal(green, -1, NULL);
    nmd_run_frames(1);
    CHECK(masked == pixel(0, 32), "pack: column signal mask keeps the tile's colours: %08X %08X", masked, pixel(0, 32));

    /* Streaks: a drop in plane B's column 3, head at y 39 (opaque white), 4 long, tail
     * colour transparent: the head white, the pixel above blended, above the tail none. */
    static uint16_t heads[512];
    static uint8_t lens[512];
    heads[3] = 39; lens[3] = 4;
    nmd_pack_alpha(green, -1, 0);                       /* the tile's own pixels hidden (drops */
    nmd_pack_streaks(green, -1, 0xFFFFFFFFu, 0x00FFFFFFu);   /* are not drawn over opaque ones) */
    nmd_pack_streak_state(1, 1, heads, lens);
    nmd_run_frames(1);
    uint32_t above_tail = pixel(3, 35);
    CHECK(pixel(3, 39) == WHITE && pixel(3, 38) != WHITE && pixel(3, 38) != above_tail && pixel(4, 39) != WHITE,
          "pack: streak: %08X %08X %08X %08X", pixel(3, 39), pixel(3, 38), above_tail, pixel(4, 39));
    nmd_pack_streaks(green, -1, 0, 0);

    nmd_pack_clear();
    nmd_run_frames(1);
    CHECK(pixel(0, 0) == GREEN && pixel(16, 0) == RED && !nmd_pack_active(), "pack: cleared");
}

/* nmd_set_sprites_behind: a 32 x 32 sprite, lines 72-103, a wall in front on lines 80-95. */
static void test_behind(void)
{
    static const int first[1][2] = { { 0, 1 } }, second[1][2] = { { 1, 1 } };
    nmd_shutdown();
    setup();
    memset(vram + 32 * 3, 0x22, 32 * 16);               /* tiles 3-18: colour 2 */
    sprite(0, 128 + 72, 0x0F, 0, 0x2003, 128 + 64);
    for (unsigned r = 10; r < 12; r++) for (unsigned c = 5; c < 15; c++) put16(0xC000 + (r * 64 + c) * 2, 0x8002);
    nmd_run_frames(1);
    CHECK(pixel(80, 75) == WHITE && pixel(80, 85) == GREEN && pixel(80, 98) == WHITE, "out on both sides of the wall");
    nmd_set_sprites_behind(first, 1, 80, 78, 70, 90);
    nmd_run_frames(1);
    CHECK(pixel(80, 75) == WHITE && pixel(80, 85) == GREEN && pixel(80, 98) == BLUE, "not past the wall: %08X", pixel(80, 98));
    nmd_set_sprites_behind(second, 1, 80, 78, 70, 90);
    nmd_run_frames(1);
    CHECK(pixel(80, 98) == WHITE, "another sprite: as it was");
    nmd_set_sprites_behind(first, 1, 80, 78, 70, 100);
    nmd_run_frames(1);
    CHECK(pixel(80, 98) == WHITE, "the character comes out too: as it was");
    nmd_set_sprites_behind(first, 1, 80, 78, 70, 90);
    for (unsigned r = 10; r < 12; r++) for (unsigned c = 5; c < 15; c++) if (c < 9 || c > 10) put16(0xC000 + (r * 64 + c) * 2, 0);
    nmd_run_frames(1);
    CHECK(pixel(80, 85) == GREEN && pixel(80, 98) == WHITE, "a post, not a wall: as it was");
    nmd_set_sprites_behind(NULL, 0, 0, 0, 0, 0);
}

/* With the early display a state taken in the middle of a frame (no VBlank flag) still gives
 * its first VINT a set flag: handlers wait for it. */
static int vints, vints_in_vblank;
static void idle_unmasked(void) { M68K.sr = 0x2300; for (;;) wait_vblank(); }
static void on_vint(void) { vints++; vints_in_vblank += (m68k_rd16(0xC00004) & 8) != 0; }
static void test_early_vint(void)
{
    static const nmd_routine two[] = { { 0x000200, idle_unmasked, "Idle" }, { 0x000300, on_vint, "VInt" } };
    static const nmd_game g = { .name = "vint", .routines = two, .routine_count = 2 };
    nmd_shutdown();
    rom[0x078 + 2] = 0x03;                              /* the VINT's vector: $300 */
    nmd_config cfg = { .video = NMD_VIDEO_NTSC, .early_display = true };
    if (!nmd_init(&cfg, &g, rom, sizeof rom)) { fprintf(stderr, "init failed\n"); exit(2); }
    nmd_vdp_regs()[1] = 0x64;                           /* display and VINT on */
    nmd_run_frames(2);
    static nmd_state_image img;
    nmd_state_capture(&img);
    img.vdp_in_vblank = false;
    nmd_state_apply(&img);
    nmd_run_frames(1);
    CHECK(vints == 3 && vints_in_vblank == 3, "VINTs with the VBlank flag: %d of %d", vints_in_vblank, vints);
}

int main(void)
{
    setup();
    nmd_run_frames(1);
    int w, h;
    nmd_framebuffer(&w, &h);
    CHECK(w == 320 && h == 224, "H40, 224 lines: %dx%d", w, h);
    CHECK(pixel(0, 0) == BLUE && pixel(319, 223) == BLUE, "backdrop %08X", pixel(0, 0));

    put16(0xE000, 0x0001);                              /* plane B (0,0): tile 1 */
    put16(0xE002, 0x0801);                              /* (1,0): tile 1, H flip */
    put16(0xE000 + 128, 0x1001);                        /* (0,1): tile 1, V flip */
    nmd_run_frames(1);
    CHECK(pixel(0, 0) == RED && pixel(1, 0) == BLUE, "plane B tile pixel");
    CHECK(pixel(15, 0) == RED && pixel(8, 0) == BLUE, "H flip");
    CHECK(pixel(0, 15) == RED && pixel(0, 8) == BLUE, "V flip");

    put16(0xC000 + 4, 0x2003);                          /* plane A (2,0): tile 3, palette 1 */
    put16(0xE000 + 4, 0x8002);                          /* plane B (2,0): tile 2, high */
    nmd_run_frames(1);
    CHECK(pixel(16, 0) == GREEN, "high plane B over low plane A: %08X", pixel(16, 0));
    put16(0xC000 + 4, 0xA003);                          /* plane A high too */
    nmd_run_frames(1);
    CHECK(pixel(16, 0) == WHITE, "plane A over plane B at the same priority: %08X", pixel(16, 0));

    sprite(0, 128 + 0, 0, 0, 0x0002, 128 + 16);         /* low sprite on the high plane A */
    nmd_run_frames(1);
    CHECK(pixel(16, 0) == WHITE, "high plane A over a low sprite");
    sprite(0, 128 + 0, 0, 0, 0x8002, 128 + 16);
    nmd_run_frames(1);
    CHECK(pixel(16, 0) == GREEN && pixel(24, 0) == BLUE, "high sprite on top, 8 px wide");

    /* Sprite list: 21 one-cell sprites on line 40, 8 px apart: the 21st is not drawn. */
    for (unsigned i = 1; i <= 21; i++) sprite(i, 128 + 40, 0, i < 21 ? i + 1 : 0, 0x0002, 128 + 8 * i);
    sprite(0, 0, 0, 1, 0x0002, 0);                      /* sprite 0 off screen, links to 1 */
    nmd_run_frames(1);
    CHECK(pixel(8, 40) == GREEN && pixel(8 * 20, 40) == GREEN, "20 sprites on a line");
    CHECK(pixel(8 * 21, 40) == BLUE, "the 21st sprite on a line is dropped: %08X", pixel(8 * 21, 40));

    /* Horizontal scroll per line: plane B line 0 moved 3 px right. */
    reg[11] = 0x03;
    put16(0xFC00 + 0 * 4 + 2, 3);
    nmd_run_frames(1);
    CHECK(pixel(3, 0) == RED && pixel(0, 0) == BLUE && pixel(0, 1) == BLUE, "line scroll");
    reg[11] = 0;

    /* Window: the top 8 lines over plane A, from the window name table at $B000. */
    reg[3] = 0x2C; reg[18] = 0x01;                      /* window at $B000, lines 0-7 */
    put16(0xB000, 0x8002);
    nmd_run_frames(1);
    CHECK(pixel(0, 0) == GREEN && pixel(16, 0) != WHITE, "window replaces plane A: %08X", pixel(16, 0));
    reg[18] = 0;

    reg[1] = 0x04;                                      /* display off */
    nmd_run_frames(1);
    CHECK(pixel(16, 0) == BLUE && pixel(100, 100) == BLUE, "display off: backdrop");

    test_wide();
    test_pack();
    test_interlace();
    test_behind();
    test_early_vint();
    nmd_shutdown();
    if (failures) { fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    printf("test_render: ok\n");
    return 0;
}
