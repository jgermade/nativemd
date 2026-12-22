/*
 * cart.h - Cartridge description and the chip/expansion connector.
 */
#ifndef NATIVEMD_CART_H
#define NATIVEMD_CART_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "machine.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum nmd_region {
    NMD_REGION_JAPAN  = 1 << 0, /* NTSC, domestic */
    NMD_REGION_USA    = 1 << 1, /* NTSC, overseas */
    NMD_REGION_EUROPE = 1 << 2, /* PAL, overseas  */
} nmd_region;

typedef enum nmd_mapper {
    NMD_MAPPER_NONE = 0,  /* plain ROM up to 4 MB                         */
    NMD_MAPPER_SSF2,      /* Sega mapper (A130F3-A130FF), not implemented  */
} nmd_mapper;

/* Information parsed from the ROM header ($100-$1FF). */
typedef struct nmd_cart_info {
    char     system[17];
    char     copyright[17];
    char     name_domestic[49];
    char     name_overseas[49];
    char     serial[15];
    uint16_t checksum_header;
    uint16_t checksum_actual;
    uint32_t rom_start, rom_end;
    bool     has_sram;
    uint8_t  sram_type;           /* byte at $1B2 */
    uint32_t sram_start, sram_end;
    unsigned regions;             /* nmd_region bit set */
} nmd_cart_info;

/*
 * Chip connector. A chip claims an address range on the 68000 bus and
 * handles accesses to it before the default memory map is consulted. This is
 * where SRAM, mappers, and later expansions (Sega CD, 32X) plug in.
 * Callbacks may be NULL: a NULL callback in a claimed range is fatal.
 */
typedef struct nmd_chip {
    const char *name;
    uint32_t    start, end;  /* inclusive 24-bit range */
    void       *user;
    uint8_t   (*rd8)(void *user, uint32_t addr);
    uint16_t  (*rd16)(void *user, uint32_t addr);
    void      (*wr8)(void *user, uint32_t addr, uint8_t v);
    void      (*wr16)(void *user, uint32_t addr, uint16_t v);
    void      (*reset)(void *user);
    void      (*frame)(void *user); /* called once per frame, after VINT */
} nmd_chip;

#define NMD_MAX_CHIPS 8

/* One entry of the game's routine table. */
typedef struct nmd_routine {
    uint32_t       addr;
    nmd_routine_fn fn;
    const char    *name;
} nmd_routine;

/* One entry of the game's Z80 routine table (z80.h): a Z80 address and its C. */
typedef struct nmd_z80_routine {
    uint16_t        addr;
    void          (*fn)(void);
    const char     *name;
} nmd_z80_routine;

/*
 * An option the player can change while playing (docs/mods.md, "Options"): a game's mods
 * (and anything else it lets the player choose), listed by the host's menu, which knows
 * nothing of what they do. Values are indices 0 .. count - 1 with a label each (NULL
 * values: "off" / "on", count 2). get / set run between frames (the game suspended at its
 * wait point): set applies the value at once, or arranges for the game to apply it at its
 * next frame. `note` (or NULL) says anything the player should know (e.g. what takes effect
 * at the next level), shown with the selected option.
 */
typedef struct nmd_option {
    const char         *name;       /* the command line's --mod NAME[=VALUE] */
    const char         *label;      /* in the menu */
    const char *const  *values;
    int                 count;
    int               (*get)(void);
    void              (*set)(int value);
    const char         *note;
    const char         *section;    /* the menu's heading; "Graphics": with the host's video
                                     * settings; NULL: "Game" */
} nmd_option;

/*
 * Savestates (docs/mods.md, "Savestates"): a slot holds the machine state at a frame's end,
 * the game's code suspended at its wait point. The C's own call stack is not machine state,
 * so loading a slot starts the game's code again at a routine that goes on from that wait
 * (in the original, the instruction after it), with the registers given here; if that
 * routine returns, the game goes on at `then` (its caller's code, e.g. a main loop).
 * nmd_game.resume is asked when the player saves (between frames): it fills *r and returns
 * NULL where the game can be resumed, else a short message for the player ("only in a
 * level"). The engine refuses on its own while a stall_cycles is running.
 */
typedef struct nmd_resume {
    m68k_regs regs;      /* given: the registers at the frame's end; set: those entry starts with */
    uint32_t  entry;     /* where the game goes on from the wait point: a routine of the
                            game's table, or (hosts with a missing-routine handler: hybrid,
                            play) original code, run as the game's main routine (no return
                            address pushed: it returns to what the stack holds) */
    uint32_t  then;      /* 0, or where the game goes on when entry returns */
    uint32_t  then_a7;   /* A7 for then (the other registers: as entry leaves them) */
} nmd_resume;

/*
 * What a game links in: its name, its routine table (which must contain the
 * reset PC and every interrupt handler it enables) and optional chips; its Z80
 * program's routine table (the entry at 0000 and, with interrupts, 0038), if any.
 * The ROM image itself is supplied by the user at run time (never shipped).
 */
typedef struct nmd_counter {
    uint32_t icon[16 * 24];
    int      w, h;
    int      value;
} nmd_counter;

/* A collision box the game reports (nmd_game.boxes), in the view's pixels as a sprite's
 * (0, 0: the 320 or 256 view's top left; a wide picture's sides are at x < 0 and x >= 320),
 * and what it is. */
enum { NMD_BOX_PLAYER, NMD_BOX_ENEMY, NMD_BOX_ITEM, NMD_BOX_HURT, NMD_BOX_SPECIAL };
typedef struct nmd_box {
    int x, y, w, h;
    int kind;                                    /* NMD_BOX_* */
} nmd_box;

typedef struct nmd_game {
    const char        *name;
    const nmd_routine *routines;
    size_t             routine_count;
    const nmd_chip    *chips;
    size_t             chip_count;
    nmd_mapper         mapper;
    const nmd_z80_routine *z80_routines;
    size_t             z80_routine_count;
    const nmd_option  *options;        /* the player's options (mods); may be none */
    size_t             option_count;
    const char      *(*resume)(nmd_resume *r);   /* savestates; NULL: none */
    /* Where the game is now, for a savestate slot's caption ("Green Hill Zone, act 1"),
     * written into out (at most size bytes); NULL: none. Reads only (nmd_ram). */
    void             (*place)(char *out, size_t size);
    /* The place drawn the game's own way (Sonic 1: its title card), for the host's menu:
     * 0xAARRGGBB pixels at the console's resolution, at most max_w x max_h, its size in *w,
     * *h, and the rows of its main text (*text_y, *text_h: the host sizes it by them);
     * false: none (the host writes the place). Reads only. */
    bool             (*place_image)(uint32_t *argb, int max_w, int max_h, int *w, int *h, int *text_y, int *text_h);
    /* Counters shown with a savestate slot (Sonic 1: lives, continues): up to max, each an
     * icon (0xAARRGGBB, at most 16 x 24, the console's pixels) and a value; returns how many.
     * Reads only; NULL: none. */
    int              (*counters)(struct nmd_counter *out, int max);
    /* The game's status as it draws it (Sonic 1: its lives counter), for the top right of
     * the host's menu; as place_image. */
    bool             (*status_image)(uint32_t *argb, int max_w, int max_h, int *w, int *h);
    /* Whether Start may open the host's menu now (Sonic 1: not on the SEGA logo, the title
     * screen nor a demo); while it may not, Start goes to the game (Esc and a controller's Back
     * open the menu all the same). Reads only; NULL: always. */
    bool             (*menu_allowed)(void);
    /* Whether two people play now (Sonic 2's two-player game): a host then shares the keyboard
     * between them. Reads only; NULL: never. */
    bool             (*two_players)(void);
    /* The collision boxes now (Sonic 1: Sonic's and those of the objects he can touch), for
     * a host's "Collision boxes" view: up to max into out; returns how many. Reads only;
     * NULL: none (the host offers no such view). */
    int              (*boxes)(nmd_box *out, int max);
} nmd_game;

/* Parse the header of a ROM image. Returns false if the image is too small. */
bool nmd_cart_parse(const uint8_t *rom, size_t size, nmd_cart_info *out);

/* Sum of big-endian words from $200 to the end (the header checksum rule). */
uint16_t nmd_cart_checksum(const uint8_t *rom, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* NATIVEMD_CART_H */
