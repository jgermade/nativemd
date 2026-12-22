/* internal.h - shared engine state (not part of the public contract). */
#ifndef NMD_INTERNAL_H
#define NMD_INTERNAL_H

#include "nativemd/nativemd.h"

typedef struct nmd_vdp {
    uint8_t  vram[0x10000];
    uint16_t cram[64];
    uint16_t vsram[40];
    uint8_t  reg[24];

    bool     cmd_pending;  /* first control word latched */
    uint8_t  code;         /* CD5-CD0 */
    uint16_t addr;
    bool     fill_pending; /* VRAM fill armed, waits for a data-port write */
    uint16_t read_buffer;

    bool     in_vblank;    /* scheduler phase, see contract "VDP timing" */
    bool     vint_pending;
    int      hint_counter;
} nmd_vdp;

typedef struct nmd_io {
    uint8_t  data[3];
    uint8_t  ctrl[3];
    uint16_t pad[2];       /* NMD_PAD_* sampled for this frame */
} nmd_io;

typedef struct nmd_z80 {
    uint8_t  ram[0x2000];
    bool     busreq;       /* 68000 holds the Z80 bus */
    bool     reset;        /* Z80 held in reset */
    uint32_t bank;         /* 68000 address of the 8000-FFFF window */
    unsigned bank_shift;
    uint8_t  ym_addr[2];
    uint8_t  ym_reg[2][256];
    uint8_t  psg_last;
    bool     restart;      /* reset asserted since the program last started */
    uint32_t clock;        /* the Z80's time in master clocks from the frame's start */
} nmd_z80;

/* sound.c / psg.c */
#define NMD_MASTER_NTSC 53693175u
#define NMD_MASTER_PAL  53203424u
#define NMD_PSG_MAX     1200       /* one PSG channel at full volume: a full FM sine is ~3.1x its RMS */

enum { SND_YM = 0, SND_PSG = 1 };
typedef struct snd_event {
    uint32_t when;                 /* master clocks from the start of the frame */
    uint8_t  dev, port, val;
} snd_event;

typedef struct nmd_psg {
    uint16_t tone[3];
    uint8_t  vol[4];               /* attenuation, 15 = off */
    uint8_t  noise;                /* FB, NF1, NF0 */
    uint8_t  latch;                /* channel * 2 + (1: volume) */
    uint16_t count[4];
    uint8_t  out[4];
    uint8_t  noise_ff;
    uint16_t lfsr;
    uint32_t phase;                /* master clocks not yet ticked */
    int32_t  last;
} nmd_psg;

typedef struct nmd_sound {
    nmd_psg    psg;
    snd_event *events;
    size_t     head, count, cap; /* events[head..count) are still to play */
    uint32_t   cpu_cursor;         /* time given to the next 68000 write */
#define SND_BUS_MAX 16
    uint32_t   bus_begin[SND_BUS_MAX], bus_end[SND_BUS_MAX];   /* BUSREQ held this frame */
    unsigned   bus_count;
    bool       bus_open;
    uint32_t   bus_start;
    uint32_t   next_sample;        /* time of the next YM sample in the coming frame */
    uint64_t   samples;            /* YM samples generated */
    int64_t    rs_pos;
    int32_t    rs_prev[2];
    int32_t    dc_x[2];           /* DC blocker */
    double     dc_y[2];
    int16_t   *out;                /* this frame's output, interleaved stereo */
    size_t     out_count, out_cap;
} nmd_sound;

typedef struct nmd_machine {
    nmd_config      cfg;
    const nmd_game *game;
    uint8_t        *rom;
    size_t          rom_size;
    nmd_cart_info   cart;
    uint8_t         ram[0x10000];
    nmd_vdp         vdp;
    nmd_io          io;
    nmd_z80         z80;
    nmd_sound       snd;
    nmd_chip        chips[NMD_MAX_CHIPS];
    size_t          chip_count;
    uint64_t        frame;
    uint64_t        stall_frames;  /* frames still to pass with the game frozen (stall_cycles) */
    bool            started;
    bool            finished;
    unsigned        wide_blank[2]; /* nmd_wide_blank: left, right (not state) */
} nmd_machine;

extern nmd_machine NMD;

/* bus.c */
/* Untraced bus access: used by DMA, the Z80 window and the oracle. */
uint8_t  nmd_bus_rd8_raw(uint32_t addr);
uint16_t nmd_bus_rd16_raw(uint32_t addr);
void     nmd_bus_wr8_raw(uint32_t addr, uint8_t v);
void     nmd_bus_wr16_raw(uint32_t addr, uint16_t v);

/*
 * Origin of an access, for reports and strict-mode errors. The oracle installs a
 * function that, while Musashi is making a memory access, gives its PC and registers
 * and returns true. Otherwise the origin is the innermost C routine, kept by
 * nmd_run_c (every engine and harness entry into C goes through it).
 */
typedef bool (*nmd_cpu_origin_fn)(uint32_t *pc, m68k_regs *regs);
void nmd_set_cpu_origin(nmd_cpu_origin_fn fn);
void nmd_run_c(uint32_t addr, nmd_routine_fn fn);
void nmd_run_c_reset(void);         /* the game's code started over: no C routine running */
/* Savestates (machine.c): the game's code starts again at entry when the next frame runs. */
void machine_resume(uint32_t entry, uint32_t then, uint32_t then_a7);
bool machine_resume_pending(void);

/* Ask the missing-routine handler (nativemd.h); false if none ran it. */
bool nmd_run_missing_routine(uint32_t addr, bool is_interrupt);
bool nmd_has_missing_routine_handler(void);
/* machine.c: true once when the call being handled starts the game's main routine (the
 * reset, an entry, a savestate's entry or continuation without C); clears it. */
bool nmd_take_main_start(void);

/* trace.c: reads made while polling a wait condition are collapsed. */
void nmd_trace_poll_begin(void);
void nmd_trace_poll_pause(void);  /* around interrupt handlers */
void nmd_trace_poll_resume(void);
void nmd_trace_poll_end(void);
/* The same per bus (the functions above are the 68000's). */
void nmd_trace_poll_begin_bus(nmd_trace_bus b);
void nmd_trace_poll_pause_bus(nmd_trace_bus b);
void nmd_trace_poll_resume_bus(nmd_trace_bus b);
void nmd_trace_poll_end_bus(nmd_trace_bus b);
bool nmd_trace_poll_active_bus(nmd_trace_bus b);

/* vdp.c */
typedef struct pack_entry pack_entry;   /* pack.c: art packs (nmd_pack_*) */
const pack_entry *pack_lookup(unsigned tile, unsigned palette, unsigned flip);
uint8_t  pack_entry_alpha(const pack_entry *e, unsigned index);   /* by colour index (an image: 0) */
bool     pack_entry_has_image(const pack_entry *e);
uint32_t pack_entry_streak(const pack_entry *e, unsigned place, int ax, int ay);
void     pack_set_plane_height(unsigned plane, unsigned pixels);
unsigned pack_entry_index(const pack_entry *e, unsigned p, unsigned row, unsigned col, unsigned place, int ax, int ay);
unsigned pack_entry_hblend(const pack_entry *e);   /* NMD_PACK_* layers */
uint32_t pack_entry_pixel(const pack_entry *e, unsigned row, unsigned col);

void     vdp_reset(void);
uint16_t vdp_rd16(uint32_t addr);
void     vdp_wr16(uint32_t addr, uint16_t v);
void     vdp_frame(void (*hint)(void)); /* active display: line loop + HINT */
/* Line-level steps (vdp_frame is built from these; the oracle uses them). */
unsigned vdp_active_lines(void);
void     vdp_set_in_hint(bool on);
bool     vdp_in_hint(void);
/* The picture as finished (render.c: smoothing): pixels, size, row stride. */
const uint32_t *render_picture(int *width, int *height, unsigned *stride);      /* machine.c: around an HINT handler (status HBlank) */
void     vdp_begin_frame(void);
bool     vdp_line(unsigned line);       /* true when a HINT should be raised */
void     vdp_end_active(void);          /* VBlank starts; VINT pending */
void     vdp_vint_ack(void);
/* render.c: the picture, one active line at a time (called by vdp_line). */
#define NMD_FB_WIDTH  NMD_FB_STRIDE
#define NMD_FB_HEIGHT 240
extern uint32_t nmd_fb[NMD_FB_WIDTH * NMD_FB_HEIGHT];
void     vdp_render_line(unsigned line);
unsigned vdp_width(void);
bool     vdp_vint_enabled(void);

/* io.c */
void    io_reset(void);
uint8_t io_rd8(uint32_t addr);
void    io_wr8(uint32_t addr, uint8_t v);

/* z80.c */
void     z80_reset_state(void);
void     routines_index(const nmd_game *g);     /* its table, for find_routine; NULL: none */
uint32_t follow_jumps(uint32_t addr);          /* the routine at the end of a jump (call_routine) */
void     z80_state_restored(void);       /* a state was loaded: the Z80 program starts over */
uint8_t  z80_area_rd8(uint32_t addr);
void     z80_area_wr8(uint32_t addr, uint8_t v);
uint16_t z80_ctrl_rd16(uint32_t addr);
void     z80_ctrl_wr16(uint32_t addr, uint16_t v);
void     psg_write(uint8_t v);
void     z80_run_frame(void);            /* after VINT: the Z80 program to the frame's end */
void     z80_shutdown(void);

/* sound.c: `when` < 0 for a 68000 write (no clock), else master clocks into the frame. */
void     sound_reset(void);
void     sound_shutdown(void);
void     sound_ym_write(unsigned port, uint8_t v, int32_t when);
void     sound_psg_write(uint8_t v, int32_t when);
void     sound_advance_to(uint32_t t);   /* generate up to master clock t of this frame */
void     sound_end_frame(void);          /* after VINT and the Z80: the frame's samples to the host */
void     sound_restore(void);            /* after a state is applied */
uint32_t sound_frame_clocks(void);
void     sound_bus_held(bool held);       /* the 68000's BUSREQ (the Z80 stops meanwhile) */
/* The Z80's time after running `run` master clocks from `from`, BUSREQ holds skipped. */
uint32_t sound_z80_advance(uint32_t from, uint32_t run);
/* For a harness that runs the 68000 with cycles (the oracle's full runs): the time of its
 * writes, master clocks from the start of the sound frame. NULL: the contract's spacing. */
typedef uint32_t (*nmd_sound_clock_fn)(void);
void     nmd_sound_set_cpu_clock(nmd_sound_clock_fn fn);

/* psg.c */
void     psg_reset(void);
void     psg_apply(uint8_t v);
int32_t  psg_run(uint32_t master_clocks);

/* ym2612.cpp (ymfm) */
void     ym2612_reset(void);
void     ym2612_write(unsigned port, uint8_t v);
uint8_t  ym2612_status(void);
void     ym2612_generate(int32_t *left, int32_t *right);

/* Big-endian helpers */
static inline uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static inline uint32_t be32(const uint8_t *p) { return (uint32_t)be16(p) << 16 | be16(p + 2); }

#endif
