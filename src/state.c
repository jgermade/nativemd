/*
 * state.c - machine state files (docs/harness.md, "State files").
 *
 * Format version 3, all multi-byte fields big-endian:
 *   "NMDS", u16 version (3), u16 reserved
 *   u32 d[8], u32 a[8], u16 sr, u16 pad
 *   u8 ram[65536], u8 vram[65536], u16 cram[64], u16 vsram[40], u8 vdp_reg[24],
 *   u8 z80_ram[8192]                                   (end of version 1)
 *   VDP latches:  u8 code, u8 cmd_pending, u8 fill_pending, u8 in_vblank,
 *                 u8 vint_pending, u8 pad[3], u16 addr, u16 read_buffer,
 *                 u16 hint_counter (two's complement), u16 pad
 *   I/O:          u8 data[3], u8 ctrl[3], u16 pad_buttons[2]
 *   Z80 control:  u8 busreq, u8 reset, u8 psg_last, u8 pad, u32 bank,
 *                 u8 ym_addr[2], u8 ym_reg[2][256]       (end of version 2)
 *   PSG:          u16 tone[3], u8 vol[4], u8 noise, u8 latch, u16 pad
 * Version 1 files load with the latches at their reset values, version 1 and 2 files
 * with the PSG silent (every volume 15) and its other registers 0.
 * The YM2612 and the PSG are rebuilt from these registers when a state is applied: what
 * they hold besides (envelope phases, counters, a key held on) is not state.
 *
 * Delta files ("NMDD", for the many states a fuzzer derives from one base): the
 * bytes of a state file given as its base's bytes with patches:
 *   "NMDD", u16 version (1), u16 base path length, the base path (absolute; an NMDS
 *   file), u32 patch count, then per patch: u32 offset, u16 length, the bytes.
 * nmd_state_read reads both kinds; nmd_state_write_delta writes one.
 *
 * Savestate files ("NMSV", nmd_savestate_*): a state file with where the game resumes:
 *   "NMSV", u16 version (1), u16 reserved, u32 ROM hash (FNV-1a of the image),
 *   u32 entry, u32 then, u32 then_a7, u16 game name length, the name,
 *   then a version 3 state file (its registers: those the entry starts with).
 */
#ifndef _WIN32
#define _XOPEN_SOURCE 700   /* realpath */
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "internal.h"

#define STATE_VERSION 3

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

/* Paths are UTF-8, as everywhere; Windows' own fopen takes them in the system's code page. */
static FILE *nmd_fopen(const char *path, const char *mode)
{
    wchar_t wide[4096], wmode[8];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, 4096)) return NULL;
    if (!MultiByteToWideChar(CP_UTF8, 0, mode, -1, wmode, 8)) return NULL;
    return _wfopen(wide, wmode);
}
#else
#define nmd_fopen fopen
#endif

/* ---- encoding -------------------------------------------------------------- */

static void put8(FILE *f, unsigned v)   { fputc((int)(v & 0xFF), f); }
static void put16(FILE *f, unsigned v)  { put8(f, v >> 8); put8(f, v); }
static void put32(FILE *f, uint32_t v)  { put16(f, v >> 16); put16(f, v & 0xFFFF); }
static void putn(FILE *f, const void *p, size_t n) { fwrite(p, 1, n, f); }

/* The absolute path of an existing file, in out[4096]. */
static bool full_path(const char *path, char *out)
{
#ifdef _WIN32
    return _fullpath(out, path, 4096) != NULL;
#else
    return realpath(path, out) != NULL;
#endif
}

typedef struct reader { const uint8_t *p; size_t left; bool ok; } reader;

static unsigned get8(reader *r)
{
    if (!r->left) { r->ok = false; return 0; }
    r->left--;
    return *r->p++;
}
static unsigned get16(reader *r) { unsigned hi = get8(r); return hi << 8 | get8(r); }
static uint32_t get32(reader *r) { uint32_t hi = get16(r); return hi << 16 | get16(r); }
static void getn(reader *r, void *p, size_t n)
{
    if (r->left < n) { r->ok = false; r->left = 0; return; }
    memcpy(p, r->p, n);
    r->p += n;
    r->left -= n;
}

static bool write_to(FILE *f, const nmd_state_image *s)
{
    putn(f, "NMDS", 4);
    put16(f, STATE_VERSION);
    put16(f, 0);
    for (int i = 0; i < 8; i++) put32(f, s->regs.d[i]);
    for (int i = 0; i < 8; i++) put32(f, s->regs.a[i]);
    put16(f, s->regs.sr);
    put16(f, 0);
    putn(f, s->ram, sizeof s->ram);
    putn(f, s->vram, sizeof s->vram);
    for (int i = 0; i < 64; i++) put16(f, s->cram[i]);
    for (int i = 0; i < 40; i++) put16(f, s->vsram[i]);
    putn(f, s->vdp_reg, sizeof s->vdp_reg);
    putn(f, s->z80_ram, sizeof s->z80_ram);

    put8(f, s->vdp_code); put8(f, s->vdp_cmd_pending); put8(f, s->vdp_fill_pending);
    put8(f, s->vdp_in_vblank); put8(f, s->vdp_vint_pending); put8(f, 0); put8(f, 0); put8(f, 0);
    put16(f, s->vdp_addr); put16(f, s->vdp_read_buffer); put16(f, (uint16_t)s->vdp_hint_counter); put16(f, 0);

    putn(f, s->io_data, 3); putn(f, s->io_ctrl, 3);
    put16(f, s->io_pad[0]); put16(f, s->io_pad[1]);

    put8(f, s->z80_busreq); put8(f, s->z80_reset); put8(f, s->psg_last); put8(f, 0);
    put32(f, s->z80_bank);
    putn(f, s->ym_addr, 2);
    putn(f, s->ym_reg, sizeof s->ym_reg);

    for (int i = 0; i < 3; i++) put16(f, s->psg_tone[i]);
    putn(f, s->psg_vol, 4); put8(f, s->psg_noise); put8(f, s->psg_latch); put16(f, 0);
    return !ferror(f);
}

bool nmd_state_write(const char *path, const nmd_state_image *s)
{
    FILE *f = nmd_fopen(path, "wb");
    if (!f) return false;
    bool ok = write_to(f, s);
    return fclose(f) == 0 && ok;
}

/* The whole file at path, malloc'd; NULL if it cannot be read. */
static uint8_t *slurp(const char *path, size_t *len)
{
    FILE *f = nmd_fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 1 << 18, n = 0;
    uint8_t *b = malloc(cap);
    while (b) {
        n += fread(b + n, 1, cap - n, f);
        if (n < cap) break;
        uint8_t *nb = realloc(b, cap *= 2);
        if (!nb) { free(b); b = NULL; }
        else b = nb;
    }
    bool err = ferror(f);
    fclose(f);
    if (err) { free(b); return NULL; }
    *len = n;
    return b;
}


/* A delta file's bytes into the state file's bytes (malloc'd), or NULL. */
static uint8_t *resolve_delta(const uint8_t *d, size_t dlen, size_t *len)
{
    if (dlen < 8 || be16(d + 4) != 1) return NULL;
    size_t plen = be16(d + 6);
    if (8 + plen + 4 > dlen || plen >= 4096) return NULL;
    char base[4096];
    memcpy(base, d + 8, plen);
    base[plen] = 0;
    uint8_t *b = slurp(base, len);
    if (!b || *len < 4 || memcmp(b, "NMDS", 4) != 0) { free(b); return NULL; }
    size_t pos = 8 + plen;
    uint32_t count = be32(d + pos);
    pos += 4;
    for (uint32_t i = 0; i < count; i++) {
        if (pos + 6 > dlen) { free(b); return NULL; }
        uint32_t off = be32(d + pos);
        size_t n = be16(d + pos + 4);
        pos += 6;
        if (pos + n > dlen || off + n > *len) { free(b); return NULL; }
        memcpy(b + off, d + pos, n);
        pos += n;
    }
    return b;
}

bool nmd_state_write_delta(const char *path, const char *base, const nmd_state_image *s)
{
    char abs[4096];
    if (!full_path(base, abs)) return false;
    size_t blen, nlen = 0;
    uint8_t *b = slurp(abs, &blen);
    if (!b || blen < 4 || memcmp(b, "NMDS", 4) != 0) { free(b); return nmd_state_write(path, s); }   /* no plain base */
    /* The whole state first: its bytes, and what stays if it is no delta of the base. */
    uint8_t *n = nmd_state_write(path, s) ? slurp(path, &nlen) : NULL;
    if (!n || nlen != blen) { bool whole = n != NULL; free(b); free(n); return whole; }
    FILE *f = nmd_fopen(path, "wb");
    if (!f) { free(b); free(n); return false; }
    size_t plen = strlen(abs);
    putn(f, "NMDD", 4); put16(f, 1); put16(f, (unsigned)plen); putn(f, abs, plen);
    long count_at = ftell(f);
    put32(f, 0);
    uint32_t count = 0;
    for (size_t i = 0; i < nlen;) {
        if (n[i] == b[i]) { i++; continue; }
        size_t j = i, last = i;                         /* a run, through gaps of under 8 equal bytes */
        while (j < nlen && j - i < 0xFFFF && j - last <= 8) {
            if (n[j] != b[j]) last = j;
            j++;
        }
        size_t end = last + 1;
        put32(f, (uint32_t)i); put16(f, (unsigned)(end - i)); putn(f, n + i, end - i);
        count++;
        i = end;
    }
    fseek(f, count_at, SEEK_SET);
    put32(f, count);
    bool ok = !ferror(f);
    free(b); free(n);
    return fclose(f) == 0 && ok;
}

static void reset_latches(nmd_state_image *s)
{
    s->vdp_code = 0; s->vdp_cmd_pending = s->vdp_fill_pending = false;
    s->vdp_in_vblank = s->vdp_vint_pending = false;
    s->vdp_addr = s->vdp_read_buffer = 0; s->vdp_hint_counter = 0;
    memset(s->io_data, 0x7F, 3); memset(s->io_ctrl, 0, 3); s->io_pad[0] = s->io_pad[1] = 0;
    s->z80_busreq = false; s->z80_reset = true; s->psg_last = 0; s->z80_bank = 0;
    memset(s->ym_addr, 0, 2); memset(s->ym_reg, 0, sizeof s->ym_reg);
    memset(s->psg_tone, 0, sizeof s->psg_tone); memset(s->psg_vol, 0x0F, 4);
    s->psg_noise = 0; s->psg_latch = 0;
}

/* An NMDS file's bytes into *s. */
static bool parse_state(const uint8_t *buf, size_t len, nmd_state_image *s)
{
    reader r = { buf, len, true };
    char magic[4];
    getn(&r, magic, 4);
    unsigned version = get16(&r);
    (void)get16(&r);
    if (!r.ok || memcmp(magic, "NMDS", 4) != 0 || version < 1 || version > STATE_VERSION)
        return false;
    for (int i = 0; i < 8; i++) s->regs.d[i] = get32(&r);
    for (int i = 0; i < 8; i++) s->regs.a[i] = get32(&r);
    s->regs.sr = (uint16_t)get16(&r);
    (void)get16(&r);
    getn(&r, s->ram, sizeof s->ram);
    getn(&r, s->vram, sizeof s->vram);
    for (int i = 0; i < 64; i++) s->cram[i] = (uint16_t)get16(&r);
    for (int i = 0; i < 40; i++) s->vsram[i] = (uint16_t)get16(&r);
    getn(&r, s->vdp_reg, sizeof s->vdp_reg);
    getn(&r, s->z80_ram, sizeof s->z80_ram);

    reset_latches(s);
    if (version >= 2) {
        s->vdp_code = (uint8_t)get8(&r); s->vdp_cmd_pending = get8(&r); s->vdp_fill_pending = get8(&r);
        s->vdp_in_vblank = get8(&r); s->vdp_vint_pending = get8(&r); get8(&r); get8(&r); get8(&r);
        s->vdp_addr = (uint16_t)get16(&r); s->vdp_read_buffer = (uint16_t)get16(&r);
        s->vdp_hint_counter = (int16_t)(uint16_t)get16(&r); (void)get16(&r);
        getn(&r, s->io_data, 3); getn(&r, s->io_ctrl, 3);
        s->io_pad[0] = (uint16_t)get16(&r); s->io_pad[1] = (uint16_t)get16(&r);
        s->z80_busreq = get8(&r); s->z80_reset = get8(&r); s->psg_last = (uint8_t)get8(&r); get8(&r);
        s->z80_bank = get32(&r);
        getn(&r, s->ym_addr, 2);
        getn(&r, s->ym_reg, sizeof s->ym_reg);
    }
    if (version >= 3) {
        for (int i = 0; i < 3; i++) s->psg_tone[i] = (uint16_t)get16(&r);
        getn(&r, s->psg_vol, 4); s->psg_noise = (uint8_t)get8(&r); s->psg_latch = (uint8_t)get8(&r);
        (void)get16(&r);
    }
    return r.ok;
}

bool nmd_state_read(const char *path, nmd_state_image *s)
{
    size_t len;
    uint8_t *buf = slurp(path, &len);
    if (!buf) return false;
    if (len >= 4 && memcmp(buf, "NMDD", 4) == 0) {
        size_t rlen;
        uint8_t *r2 = resolve_delta(buf, len, &rlen);
        free(buf);
        if (!r2) return false;
        buf = r2;
        len = rlen;
    }
    bool ok = parse_state(buf, len, s);
    free(buf);
    return ok;
}

/* ---- machine <-> image ------------------------------------------------------ */

void nmd_state_capture(nmd_state_image *s)
{
    s->regs = M68K;
    memcpy(s->ram, NMD.ram, sizeof s->ram);
    memcpy(s->vram, NMD.vdp.vram, sizeof s->vram);
    memcpy(s->cram, NMD.vdp.cram, sizeof s->cram);
    memcpy(s->vsram, NMD.vdp.vsram, sizeof s->vsram);
    memcpy(s->vdp_reg, NMD.vdp.reg, sizeof s->vdp_reg);
    memcpy(s->z80_ram, NMD.z80.ram, sizeof s->z80_ram);
    s->vdp_code = NMD.vdp.code;
    s->vdp_cmd_pending = NMD.vdp.cmd_pending;
    s->vdp_fill_pending = NMD.vdp.fill_pending;
    s->vdp_in_vblank = NMD.vdp.in_vblank;
    s->vdp_vint_pending = NMD.vdp.vint_pending;
    s->vdp_addr = NMD.vdp.addr;
    s->vdp_read_buffer = NMD.vdp.read_buffer;
    s->vdp_hint_counter = (int16_t)NMD.vdp.hint_counter;
    memcpy(s->io_data, NMD.io.data, 3);
    memcpy(s->io_ctrl, NMD.io.ctrl, 3);
    s->io_pad[0] = NMD.io.pad[0];
    s->io_pad[1] = NMD.io.pad[1];
    s->z80_busreq = NMD.z80.busreq;
    s->z80_reset = NMD.z80.reset;
    s->psg_last = NMD.z80.psg_last;
    s->z80_bank = NMD.z80.bank;
    memcpy(s->ym_addr, NMD.z80.ym_addr, 2);
    memcpy(s->ym_reg, NMD.z80.ym_reg, sizeof s->ym_reg);
    memcpy(s->psg_tone, NMD.snd.psg.tone, sizeof s->psg_tone);
    memcpy(s->psg_vol, NMD.snd.psg.vol, 4);
    s->psg_noise = NMD.snd.psg.noise;
    s->psg_latch = NMD.snd.psg.latch;
}

void nmd_state_apply(const nmd_state_image *s)
{
    M68K = s->regs;
    memcpy(NMD.ram, s->ram, sizeof s->ram);
    memcpy(NMD.vdp.vram, s->vram, sizeof s->vram);
    memcpy(NMD.vdp.cram, s->cram, sizeof s->cram);
    memcpy(NMD.vdp.vsram, s->vsram, sizeof s->vsram);
    memcpy(NMD.vdp.reg, s->vdp_reg, sizeof s->vdp_reg);
    memcpy(NMD.z80.ram, s->z80_ram, sizeof s->z80_ram);
    NMD.vdp.code = s->vdp_code;
    NMD.vdp.cmd_pending = s->vdp_cmd_pending;
    NMD.vdp.fill_pending = s->vdp_fill_pending;
    NMD.vdp.in_vblank = s->vdp_in_vblank;
    NMD.vdp.vint_pending = s->vdp_vint_pending;
    NMD.vdp.addr = s->vdp_addr;
    NMD.vdp.read_buffer = s->vdp_read_buffer;
    NMD.vdp.hint_counter = s->vdp_hint_counter;
    memcpy(NMD.io.data, s->io_data, 3);
    memcpy(NMD.io.ctrl, s->io_ctrl, 3);
    NMD.io.pad[0] = s->io_pad[0];
    NMD.io.pad[1] = s->io_pad[1];
    NMD.z80.busreq = s->z80_busreq;
    NMD.z80.reset = s->z80_reset;
    NMD.z80.psg_last = s->psg_last;
    NMD.z80.bank = s->z80_bank;
    memcpy(NMD.z80.ym_addr, s->ym_addr, 2);
    memcpy(NMD.z80.ym_reg, s->ym_reg, sizeof s->ym_reg);
    z80_state_restored();                       /* the Z80 program starts over at 0000 */
    memcpy(NMD.snd.psg.tone, s->psg_tone, sizeof s->psg_tone);
    memcpy(NMD.snd.psg.vol, s->psg_vol, 4);
    NMD.snd.psg.noise = s->psg_noise;
    NMD.snd.psg.latch = s->psg_latch;
    sound_restore();
}

bool nmd_state_save(const char *path)
{
    nmd_state_image *s = malloc(sizeof *s);
    if (!s) return false;
    nmd_state_capture(s);
    bool ok = nmd_state_write(path, s);
    free(s);
    return ok;
}

bool nmd_state_load(const char *path)
{
    nmd_state_image *s = malloc(sizeof *s);
    if (!s) return false;
    bool ok = nmd_state_read(path, s);
    if (ok) nmd_state_apply(s);
    free(s);
    return ok;
}

/* ---- savestates --------------------------------------------------------------- */

#define SAVESTATE_VERSION 1

static uint32_t rom_hash(void)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < NMD.rom_size; i++) h = (h ^ NMD.rom[i]) * 16777619u;
    return h;
}

static bool say(char *msg, size_t size, const char *text)
{
    if (msg && size) snprintf(msg, size, "%s", text);
    return false;
}

bool nmd_savestate_save(const char *path, char *msg, size_t msg_size)
{
    const nmd_game *g = NMD.game;
    if (!NMD.rom || !NMD.started || NMD.finished) return say(msg, msg_size, "the game is not running");
    if (!g->resume) return say(msg, msg_size, "this game has no savestates");
    if (NMD.stall_frames) return say(msg, msg_size, "not now (the game is busy)");
    if (machine_resume_pending()) return say(msg, msg_size, "not now (a state is being loaded)");
    nmd_resume r = { .regs = M68K };
    const char *why = g->resume(&r);
    if (why) return say(msg, msg_size, why);
    /* An entry without C: original code, run by the missing-routine handler (hybrid hosts). */
    if (!find_routine(r.entry) && !nmd_has_missing_routine_handler())
        return say(msg, msg_size, "the game's resume point has no C");
    nmd_state_image *st = malloc(sizeof *st);
    if (!st) return say(msg, msg_size, "out of memory");
    nmd_state_capture(st);
    st->regs = r.regs;
    FILE *f = nmd_fopen(path, "wb");
    if (!f) { free(st); if (msg) snprintf(msg, msg_size, "cannot write %s", path); return false; }
    size_t nlen = strlen(g->name);
    putn(f, "NMSV", 4); put16(f, SAVESTATE_VERSION); put16(f, 0);
    put32(f, rom_hash());
    put32(f, r.entry & 0xFFFFFF); put32(f, r.then & 0xFFFFFF); put32(f, r.then_a7);
    put16(f, (unsigned)nlen); putn(f, g->name, nlen);
    bool ok = write_to(f, st);
    ok = fclose(f) == 0 && ok;
    free(st);
    if (!ok) { remove(path); if (msg) snprintf(msg, msg_size, "cannot write %s", path); }
    return ok;
}

bool nmd_savestate_load(const char *path, char *msg, size_t msg_size)
{
    const nmd_game *g = NMD.game;
    if (!NMD.rom || NMD.finished) return say(msg, msg_size, "the game is not running");
    if (!g->resume) return say(msg, msg_size, "this game has no savestates");
    size_t len;
    uint8_t *b = slurp(path, &len);
    if (!b) { if (msg) snprintf(msg, msg_size, "cannot read %s", path); return false; }
    size_t nlen = len >= 26 ? be16(b + 24) : 0;
    if (len < 26 + nlen || memcmp(b, "NMSV", 4) != 0) {
        free(b);
        return say(msg, msg_size, "not a savestate");
    }
    if (be16(b + 4) != SAVESTATE_VERSION) { free(b); return say(msg, msg_size, "a savestate of another version"); }
    if (nlen != strlen(g->name) || memcmp(b + 26, g->name, nlen) != 0) {
        free(b);
        return say(msg, msg_size, "a savestate of another game");
    }
    if (be32(b + 8) != rom_hash()) { free(b); return say(msg, msg_size, "a savestate of another ROM"); }
    uint32_t entry = be32(b + 12), then = be32(b + 16), then_a7 = be32(b + 20);
    if (!find_routine(entry) && !nmd_has_missing_routine_handler()) {
        free(b);
        return say(msg, msg_size, "the savestate's resume point has no C");
    }
    nmd_state_image *st = malloc(sizeof *st);
    if (!st) { free(b); return say(msg, msg_size, "out of memory"); }
    bool ok = parse_state(b + 26 + nlen, len - 26 - nlen, st);
    free(b);
    if (!ok) { free(st); return say(msg, msg_size, "a damaged savestate"); }
    nmd_state_apply(st);
    free(st);
    machine_resume(entry, then, then_a7);
    return true;
}
