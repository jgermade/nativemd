/*
 * nativemd.h - Engine API: create the machine, load a ROM, run frames.
 */
#ifndef NATIVEMD_H
#define NATIVEMD_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>

#include "machine.h"
#include "z80.h"
#include "hw.h"
#include "cart.h"
#include "host.h"
#include "trace.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Contract version. 0.x is a draft; 1.0 will be frozen (backward compatible). */
#define NMD_CONTRACT_VERSION_MAJOR 0
#define NMD_CONTRACT_VERSION_MINOR 1

typedef enum nmd_video {
    NMD_VIDEO_NTSC = 0, /* 60 Hz, 262 lines */
    NMD_VIDEO_PAL  = 1, /* 50 Hz, 313 lines */
} nmd_video;

/*
 * 68000 writes to ROM that no cartridge chip claims (contract section 3). On hardware
 * without a mapper they have no effect (to verify). Either way they are traced as
 * ordinary accesses.
 */
typedef enum nmd_rom_writes {
    NMD_ROM_WRITES_IGNORE = 0, /* no effect; counted (nmd_rom_write_sites) */
    NMD_ROM_WRITES_FATAL  = 1, /* strict: fatal, with the origin and the registers */
} nmd_rom_writes;

typedef struct nmd_config {
    nmd_video      video;
    bool           overseas;   /* version register bit 7 */
    nmd_host       host;
    nmd_rom_writes rom_writes;
    bool           no_render;  /* headless runs: skip drawing (the framebuffer is not updated) */
    /*
     * Early display (for play; off for verification): each frame runs the game's code,
     * then VBlank (VINT), then the active display, instead of the contract's game code,
     * active display, VBlank. The picture then shows what the VBlank just sent to the VDP,
     * as the console's next scanout does, one frame sooner: a press is on screen a frame
     * earlier. The game sees the same events in the same order, the active display (and
     * its HINTs) placed after VINT rather than before; traces differ from the contract's.
     */
    bool           early_display;
    /*
     * A wide picture (a mod; docs/mods.md): in H40, the renderer draws this many pixels
     * (336-480, a multiple of 16) instead of 320; 0 = the hardware's width. The 320-pixel
     * view sits in the middle, with (width - 320) / 2 more on each side: more of the planes
     * (scrolled as the view) and sprites whose 9-bit X reaches there (X 128 - that much to
     * 447 + that much; past 448 pixels that is more than 9 bits hold, so there X's bit 9,
     * which the VDP ignores, counts too: 512-527 at 480). Nothing else changes: VRAM,
     * registers and timing are the same. The window plane stays in the 320 view; two-cell vertical
     * scroll extends its edge columns; the left-column blank is off; the per-line sprite
     * and dot limits scale with the width. The game decides what to draw there (its tile
     * streaming, object ranges, sprite culling: game mods).
     */
    unsigned       width;
} nmd_config;

/*
 * Initialise the (single, global) machine with a ROM image and a game.
 * The ROM buffer is copied. Returns false on error (message on stderr).
 */
bool nmd_init(const nmd_config *cfg, const nmd_game *game,
              const uint8_t *rom, size_t rom_size);
void nmd_shutdown(void);

const nmd_cart_info *nmd_cart(void);

/*
 * Run until `frames` more frames have completed (each completed frame ends
 * after VINT). The game's reset routine is started on the first call.
 * Returns the number of frames completed in total.
 */
uint64_t nmd_run_frames(uint64_t frames);
uint64_t nmd_frame_count(void);

/*
 * Start the game at `pc` instead of the reset vector, with the registers in
 * M68K as they are (normally from nmd_state_load) rather than reset ones.
 * Call before the first nmd_run_frames. The routine at `pc` is the game's
 * main routine. Used to resume a saved state at a point the game's code can be
 * entered from: a main loop, with A7 as that loop has it, or a point inside a
 * routine (a frame wait): when it returns, the game goes on at the address its
 * stack holds, and so on up to the stack's start (the initial SSP).
 */
void nmd_set_entry(uint32_t pc);
/* The address the game's main routine starts at: the reset PC or nmd_set_entry's. */
uint32_t nmd_entry_pc(void);

/*
 * stall_cycles (machine.h) without its interrupt-mask check: for harnesses that run
 * original interrupt handlers and know their cycles (the oracle's hybrid mode).
 */
void nmd_stall(uint64_t cycles);

/* True once the game's main routine has returned (normally never). */
bool nmd_game_finished(void);

/* Fatal errors. The default handler prints the message and calls abort(). */
typedef void (*nmd_fatal_handler)(const char *msg);
void nmd_set_fatal_handler(nmd_fatal_handler handler);
void nmd_fatal(const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

/* Direct views of machine memory (for the harness and headless dumps). */
uint8_t       *nmd_ram(void);        /* 64 KB  */
uint8_t       *nmd_vram(void);       /* 64 KB  */
uint16_t      *nmd_cram(void);       /* 64 words, 0000BBB0GGG0RRR0 */
uint16_t      *nmd_vsram(void);      /* 40 words */
uint8_t       *nmd_vdp_regs(void);   /* 24 bytes */
uint8_t       *nmd_z80_ram(void);    /* 8 KB   */
const uint8_t *nmd_rom(size_t *size);
/* The picture of the last frame (render.c): 0xFFRRGGBB pixels, rows NMD_FB_STRIDE pixels
 * apart; width 320 (H40) or 256 (H32), or nmd_config.width (a wide picture), height 224
 * or 240 (the active lines). */
#define NMD_FB_STRIDE 480
#define NMD_WIDTH_MAX 480   /* with a strip of 16-pixel blocks ahead on each side, a 512-pixel plane whole */
const uint32_t *nmd_framebuffer(int *width, int *height);
/* The picture's row stride in pixels: NMD_FB_STRIDE, or with a smoothing scale its width. */
unsigned nmd_framebuffer_stride(void);
/*
 * Smoothing (a picture option, not the VDP; render.c): 0 off (the VDP's picture), 1 soft
 * edges (each element's outline partly transparent over what is behind it), 2-4 the picture
 * at that scale, each element (plane B, plane A, the window, each sprite) scaled on its own
 * with EPX (Scale2x / 3x) so outlines never blend between elements; 5-7 the same at 2x-4x
 * with xBR (xBR-lv2: smoother curves, edges antialiased over what is behind); 8 soft edges
 * made from xBR's 3x instead of EPX's. Between frames; from the
 * next frame (or nmd_render_again). nmd_framebuffer then gives the scaled picture
 * (nmd_get_render_scale x the console's size). Not machine state.
 */
/*
 * Interlace mode 2 (Sonic 2's two-player screens) holds 448 lines in two fields, shown in
 * turns; the picture is the even one, 224 lines (NMD_INTERLACE_FIELD, the default). FULL:
 * both at once, 448 lines (rows NMD_INTERLACE_WIDTH pixels apart, as nmd_framebuffer_stride
 * says). SIDES: the same lines, the upper half of the screen at the left and the lower one at
 * its right, black between: a split screen's two views at their own proportions, 648 pixels
 * by `lines` (each half's first ones; 0: all, 224). No smoothing in either; a frame with no interlaced line is as usual. Not machine state.
 */
enum { NMD_INTERLACE_FIELD, NMD_INTERLACE_FULL, NMD_INTERLACE_SIDES };
#define NMD_INTERLACE_GAP 8
#define NMD_INTERLACE_WIDTH (640 + NMD_INTERLACE_GAP)
void     nmd_set_interlace(int mode, unsigned lines);
int      nmd_get_interlace(void);
/* The console pixels nmd_framebuffer's picture stands for, its proportions on the screen:
 * the picture's size but for a smoothing scale and the 448 lines (320 x 224). */
void     nmd_framebuffer_view(int *width, int *height);
/*
 * Overlay tiles: up to 8 inclusive ranges of VRAM tile numbers of a game's HUD (score,
 * lives), which a host can leave out of the picture behind its menu. nmd_overlay_mask: the last frame's pixels a
 * sprite of those tiles drew (one byte a console pixel, rows NMD_FB_STRIDE; 1 = HUD), or
 * NULL with no ranges. A picture option: not machine state.
 */
void     nmd_set_overlay_tiles(const uint16_t (*ranges)[2], int n);
const uint8_t *nmd_overlay_mask(void);
/* Hidden: the overlay tiles' sprites are not drawn (a host's menu: the picture behind it
 * without the HUD; nmd_render_again draws it so). */
void     nmd_set_overlay_hidden(bool hidden);
/* Status tiles: up to 8 inclusive ranges of the HUD's tiles that are the game's status
 * (Sonic 1: the lives counter), which a host's menu shows its own way (nmd_game.status_image).
 * Hidden: their sprites are not drawn, the rest of the HUD is (a host's bar over the game).
 * A picture option: not machine state. */
void     nmd_set_status_tiles(const uint16_t (*ranges)[2], int n);
void     nmd_set_status_hidden(bool hidden);
void     nmd_set_smoothing(int mode);
int      nmd_get_smoothing(void);
unsigned nmd_get_render_scale(void);
void     nmd_render_finish(void);   /* the engine calls it after each frame's display */
/*
 * A wide picture's ends (a mod; docs/mods.md): the picture's first `left` and last `right`
 * pixels are black, for the parts of the sides past a level's ends, where the planes hold
 * nothing the game meant to show (the console never showed past them). Each clamped to the
 * side ((width - 320) / 2): the 320 view is never touched; no effect without a wide picture.
 * Kept until changed (0, 0 at nmd_init); not machine state (not in state files: the game
 * sets it again as it runs).
 */
void nmd_wide_blank(unsigned left, unsigned right);
/*
 * A picture option: a character's sprites, and those of an effect around it (a shield), stay behind
 * the wall the character is behind: ranges[i] = { first, count }, entries of the sprite table (at
 * most NMD_BEHIND_RANGES). x, y: the character's centre in the 320
 * view; top, bottom: the character's own extent. In each column, where plane A in front (its
 * priority bit, opaque) is NMD_BEHIND_MIN lines thick or more and goes past the character's end, those
 * sprites are not drawn past it: they came out on its other side, as a loose piece. A thinner
 * front (grass, a rail), a narrower one than NMD_BEHIND_WIDE columns (a flower, a post), or one
 * the character comes out of too (past top or bottom), changes nothing. n 0: off.
 */
#define NMD_BEHIND_RANGES 4
#define NMD_BEHIND_MIN 12
#define NMD_BEHIND_WIDE 24
void nmd_set_sprites_behind(const int (*ranges)[2], int n, int x, int y, int top, int bottom);

/* Those pixels as the planes are at the 320 view's edge, line by line, instead of black, the sprites
 * over them (a screen of plain colours and lines across: a logo). */
void nmd_wide_extend(bool on);

/* Between frames (e.g. from a host's menu): nmd_config.width (0 or 336-480; the picture's
 * width from the next frame) and early_display (the frame order from the next frame; each
 * frame keeps one VBlank either way). */
void     nmd_set_width(unsigned width);
unsigned nmd_get_width(void);
void     nmd_set_early_display(bool on);
bool     nmd_get_early_display(void);
/* Between frames: the picture drawn again from the VDP's state as it is now (a host's menu
 * showing an option's effect while the game holds). Every line with the same registers,
 * CRAM and scroll: a frame's mid-screen changes (an HINT's palette) are not redone. */
void     nmd_render_again(void);
/* The picture width that would fill the host's window or screen (224 lines scaled to its
 * height: 320, or 336-416 in steps of 16), set by the host as the window changes; a game's
 * "auto" widescreen follows it. 0: no host has said (keep the game's own choice). */
void     nmd_set_fit_width(unsigned width);
unsigned nmd_get_fit_width(void);

/*
 * Art packs (a mod; docs/mods.md, "Art overrides", kind A): the renderer draws some 8x8
 * tiles differently. An entry is keyed by a tile's pattern (its 32 bytes in VRAM, 4 bits a
 * pixel, as the VDP stores them) and a palette line (0-3, or -1: any line; an entry for the
 * line wins over one for any line). nmd_pack_alpha: the tile's own colours at `alpha`
 * (0 = invisible .. 255 = opaque), blended over what is behind it (the layers below in the
 * VDP's priority order, then the backdrop). nmd_pack_image: an 8x8 replacement,
 * 0xAARRGGBB, row-major as the tile is stored (flips apply to it as to the tile); its alpha
 * blends the same way (0: nothing drawn there, even where the tile had a colour).
 * Registering a key again replaces its entry. Not machine state: VRAM, CRAM and the game
 * are untouched; with no entry the picture is the VDP's.
 */
void nmd_pack_alpha(const uint8_t pattern[32], int palette, uint8_t alpha);
/* The tile drawn with another pattern (same format, colours from its palette line as the
 * VDP's): e.g. dithering's empty pixels filled, the alphas (by index) then apply to it. */
void nmd_pack_pattern(const uint8_t pattern[32], int palette, const uint8_t replacement[32]);
/* Up to 4 replacement patterns: each place the tile is drawn at in a plane (its cell in the
 * plane's name table) picks one by a fixed hash of that cell, so a tile repeated across a
 * plane does not repeat its look (e.g. noise): the same cell keeps its variant (no flicker,
 * nothing changes while scrolling); a period of the plane's size. Sprites use the first. */
void nmd_pack_pattern_variants(const uint8_t pattern[32], int palette, int n, const uint8_t replacements[][32]);
/* The variants picked by the cell's column only: every cell of a column of the plane draws the
 * same one (e.g. something that runs down the column across tiles: one variant all along). */
void nmd_pack_variants_by_column(const uint8_t pattern[32], int palette, bool on);
/*
 * A column signal (NULL: none): where the tile is in a plane, its pixel at the plane's
 * (x, y) takes the colour index signal[x mod 8][(y + offset[x]) mod 32], offset being the
 * plane's per-column offsets (nmd_pack_column_offsets; 0 until set). The tile's own pixels
 * are not used: something that runs down columns across tiles with no seam (it is read at
 * the plane's height), each column moved on its own by its offset (e.g. streams falling at
 * their own speeds: the game changes the offsets each frame). Alphas by index apply.
 */
void nmd_pack_column_signal(const uint8_t pattern[32], int palette, const uint8_t signal[8][32]);
/*
 * Streaks (0, 0: none): drops drawn over the tile where it is in a plane, each a head
 * (head_argb) and a tail running up from it, its colour and alpha going linearly to
 * tail_argb at its end, blended over the tile as drawn (its pattern, alphas). The drops
 * are the plane's: nmd_pack_streak_state gives, for each of its 512 pixel columns,
 * per_column (up to 16) heads (the plane's y, wrapping at its height) and lengths (0: none);
 * the game moves them each frame (e.g. rain or a waterfall's drops at their own speeds).
 */
void nmd_pack_streaks(const uint8_t pattern[32], int palette, uint32_t head_argb, uint32_t tail_argb);
void nmd_pack_streak_state(int plane, int per_column, const uint16_t *head, const uint8_t *length);
/* The tile's colour indices (bit i: index i, bit 0: its empty pixels) the column signal
 * replaces; the others keep the tile's own (e.g. grass at a waterfall's foot). All by default. */
void nmd_pack_column_signal_mask(const uint8_t pattern[32], int palette, uint16_t mask);
/* Plane 0 (A) or 1 (B): an offset (rows) for each of its 512 pixel columns. */
void nmd_pack_column_offsets(int plane, const uint8_t offsets[512]);
/* nmd_pack_alpha with one alpha per colour index 0-15 (e.g. highlights opaque, the rest see-through). */
void nmd_pack_alphas(const uint8_t pattern[32], int palette, const uint8_t alpha[16]);
/* argb NULL: the entry's image dropped (its pattern and alphas apply again). */
void nmd_pack_image(const uint8_t pattern[32], int palette, const uint32_t argb[64]);
/*
 * Where the tile is (its empty pixels included) and nothing opaque of another tile is in
 * front, the finished picture is blended across columns, 1-2-1: what a composite video
 * signal did to the 1-pixel stripes games dithered for it (a waterfall's water every other
 * column, the background between), the stripes merged into a see-through mix. `layers`:
 * where the tile counts (NMD_PACK_*; 0 = off), e.g. the same art in plane A only.
 */
enum { NMD_PACK_PLANE_A = 1, NMD_PACK_PLANE_B = 2, NMD_PACK_SPRITES = 4, NMD_PACK_WINDOW = 8, NMD_PACK_ALL = 15 };
void nmd_pack_hblend(const uint8_t pattern[32], int palette, unsigned layers);
void nmd_pack_clear(void);
/* The flip (bit 0 H, bit 1 V, as the name table / sprite draws the tile; -1: any, the
 * default) that the entries registered next are for: the same tile can then look different
 * flipped (e.g. a sprite's mirrored halves). An entry for the exact flip wins over one for
 * any flip; each entry is complete (alphas, pattern... set for it). */
void nmd_pack_select_flip(int flip);
bool nmd_pack_active(void);

/*
 * Machine state snapshot (docs/harness.md, "State files"): CPU registers,
 * RAM, VRAM, CRAM, VSRAM, VDP registers, Z80 RAM, the VDP / I/O / Z80
 * latches and the PSG's registers. Used to capture the inputs of a routine on the oracle and replay
 * them on the candidate.
 */
typedef struct nmd_state_image {
    m68k_regs regs;
    uint8_t   ram[0x10000];
    uint8_t   vram[0x10000];
    uint16_t  cram[64];
    uint16_t  vsram[40];
    uint8_t   vdp_reg[24];
    uint8_t   z80_ram[0x2000];
    /* latches (state version 2) */
    uint8_t   vdp_code;
    bool      vdp_cmd_pending, vdp_fill_pending, vdp_in_vblank, vdp_vint_pending;
    uint16_t  vdp_addr, vdp_read_buffer;
    int16_t   vdp_hint_counter;
    uint8_t   io_data[3], io_ctrl[3];
    uint16_t  io_pad[2];
    bool      z80_busreq, z80_reset;
    uint8_t   psg_last;
    uint32_t  z80_bank;
    uint8_t   ym_addr[2];
    uint8_t   ym_reg[2][256];
    /* PSG registers (state version 3) */
    uint16_t  psg_tone[3];
    uint8_t   psg_vol[4];      /* attenuation, 15 = off */
    uint8_t   psg_noise;
    uint8_t   psg_latch;       /* channel * 2 + (1: volume) */
} nmd_state_image;

bool nmd_state_save(const char *path);   /* capture + write */
bool nmd_state_load(const char *path);   /* read + apply    */
void nmd_state_capture(nmd_state_image *out);
void nmd_state_apply(const nmd_state_image *in);
bool nmd_state_write(const char *path, const nmd_state_image *in);
bool nmd_state_read(const char *path, nmd_state_image *out); /* versions 1 and 2 */
/* A delta file (NMDD) against the NMDS file base: only the bytes that differ. */
bool nmd_state_write_delta(const char *path, const char *base, const nmd_state_image *in);

/*
 * Savestates (docs/mods.md, "Savestates"; nmd_resume in cart.h). Between frames, the game
 * started: save writes the machine state with the game's resume point (nmd_game.resume),
 * load reads one (made with this ROM and game) and applies it; the game's code starts again
 * at the resume point when the next frame runs (or when the first frame runs: a load before
 * the first nmd_run_frames starts the game there instead of at reset). On failure they
 * return false and write why in msg (for the player; file errors included); nothing changes.
 * File format: docs/harness.md, "State files".
 */
bool nmd_savestate_save(const char *path, char *msg, size_t msg_size);
bool nmd_savestate_load(const char *path, char *msg, size_t msg_size);

/*
 * Routines without C. When call_routine / jump_routine, an interrupt or the
 * reset vector reaches an address with no C, the handler is asked first; it
 * returns true if it ran the routine (the harness uses this for hybrid
 * execution on the oracle CPU). Without a handler, or if it returns false,
 * the miss is fatal. The engine itself never emulates a CPU.
 */
typedef bool (*nmd_missing_routine_handler)(uint32_t addr, bool is_interrupt);
void nmd_set_missing_routine_handler(nmd_missing_routine_handler handler);

/*
 * Side-effect read replay (docs/harness.md). While active, every read the C
 * makes from a device (Z80 space, I/O, system control, VDP: $A00000-$DFFFFF)
 * must match the next device read of the recorded trace in size and address;
 * the device is still read (for its side effects) but the recorded value is
 * returned. A mismatch or running out of records is fatal.
 */
bool   nmd_replay_open(FILE *recorded_trace);
void   nmd_replay_close(void);
size_t nmd_replay_remaining(void);

/*
 * Ignored ROM writes (NMD_ROM_WRITES_IGNORE), one site per address, in order of first
 * write. The origin of the first write is the 68000 PC of the instruction when the
 * oracle CPU made it, or the innermost C routine's address when C made it. Cleared by
 * nmd_init() and nmd_rom_writes_clear(). Addresses beyond NMD_MAX_ROM_WRITE_SITES are
 * counted together in *other (never dropped).
 */
#define NMD_MAX_ROM_WRITE_SITES 256

typedef struct nmd_rom_write_site {
    uint32_t addr;
    uint64_t count;
    unsigned first_bits;    /* 8 or 16 */
    uint16_t first_value;
    bool     first_from_c;  /* origin: C routine address, else 68000 PC */
    bool     first_known;   /* false: neither (e.g. a write outside any routine) */
    uint32_t first_origin;
} nmd_rom_write_site;

size_t   nmd_rom_write_sites(const nmd_rom_write_site **sites, uint64_t *other);
uint64_t nmd_rom_write_total(void);
void     nmd_rom_writes_clear(void);
/* Prints "who: N ignored ROM write(s) at M address(es)" and one line per site; nothing
 * when there were none. */
void     nmd_rom_writes_report(FILE *f, const char *who);

#ifdef __cplusplus
}
#endif

#endif /* NATIVEMD_H */
