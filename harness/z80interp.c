/*
 * z80interp.c - a Z80 interpreter on the contract's Z80 side (z80interp.h).
 *
 * Documented instructions, the index registers' halves, SLL and the undocumented flag bits
 * of the common cases. Interrupts: mode 1 (the console has no other: mode 0 reads FF, the
 * same RST 38h; mode 2 is fatal). The interrupt line is held for one scanline from the
 * frame's start; a program that keeps it disabled longer misses it. IN / OUT reach nothing
 * on this console (IN reads FF).
 */
#include <string.h>

#include "z80interp.h"

enum { B, C, D, E_, H, L, F, A };
enum { SF = 0x80, ZF = 0x40, YF = 0x20, HF = 0x10, XF = 0x08, PF = 0x04, NF = 0x02, CF = 0x01 };

#define IRQ_CYCLES 228u                                 /* the line is held for a scanline */
#define ROM_CYCLES 3u                                   /* a read through the bank window: about 3.3 more */

static struct {
    uint8_t  r[8], alt[8];                              /* B C D E H L F A */
    uint16_t ix, iy, sp, pc;
    uint8_t  i, refresh, im;
    bool     iff1, iff2, halted, after_ei;
    unsigned cycles;                                    /* of this instruction */
    unsigned irq;                                       /* cycles the interrupt line stays held */
    uint16_t *hl;                                       /* DD / FD: ix or iy in HL's place */
} z;

static uint8_t covered[0x2000];

const uint8_t *nmd_z80_original_coverage(void) { return covered; }

/* ---- Memory ------------------------------------------------------------------------ */

static uint8_t rd(uint16_t a)
{
    if (a >= 0x8000) z.cycles += ROM_CYCLES;
    return z80_rd(a);
}

static void wr(uint16_t a, uint8_t v) { z80_wr(a, v); }

static uint8_t fetch(void)                              /* no data access: not traced */
{
    uint16_t a = z.pc++;
    if (a >= 0x4000) nmd_fatal("Z80 program running at %04X, outside its RAM", a);
    return nmd_z80_ram()[a & 0x1FFF];
}

static uint16_t fetch16(void) { uint8_t l = fetch(); return (uint16_t)(l | fetch() << 8); }
static uint16_t rd16(uint16_t a) { uint8_t l = rd(a); return (uint16_t)(l | rd((uint16_t)(a + 1)) << 8); }
static void wr16(uint16_t a, uint16_t v) { wr(a, (uint8_t)v); wr((uint16_t)(a + 1), (uint8_t)(v >> 8)); }

static void push(uint16_t v)
{
    wr(--z.sp, (uint8_t)(v >> 8));
    wr(--z.sp, (uint8_t)v);
}

static uint16_t pop(void) { uint16_t v = rd16(z.sp); z.sp += 2; return v; }

/* ---- Registers --------------------------------------------------------------------- */

static uint16_t pair(int hi) { return (uint16_t)(z.r[hi] << 8 | z.r[hi + 1]); }
static void set_pair(int hi, uint16_t v) { z.r[hi] = (uint8_t)(v >> 8); z.r[hi + 1] = (uint8_t)v; }
static uint16_t get_af(void) { return (uint16_t)(z.r[A] << 8 | z.r[F]); }
static void set_af(uint16_t v) { z.r[A] = (uint8_t)(v >> 8); z.r[F] = (uint8_t)v; }
static uint16_t get_hl(void) { return z.hl ? *z.hl : pair(H); }
static void set_hl(uint16_t v) { if (z.hl) *z.hl = v; else set_pair(H, v); }

static uint16_t get_rp(int p) { return p == 3 ? z.sp : p == 2 ? get_hl() : pair(p * 2); }
static void set_rp(int p, uint16_t v)
{
    if (p == 3) z.sp = v;
    else if (p == 2) set_hl(v);
    else set_pair(p * 2, v);
}

/* (hl), or (ix + d) with its displacement and time. */
static uint16_t operand_addr(void)
{
    if (!z.hl) return pair(H);
    int8_t d = (int8_t)fetch();
    z.cycles += 8;
    return (uint16_t)(*z.hl + d);
}

/* Register n of an instruction with no memory operand: ix's halves for H and L. */
static uint8_t get_r(int n)
{
    if (n == 7) return z.r[A];
    if (z.hl && n == 4) return (uint8_t)(*z.hl >> 8);
    if (z.hl && n == 5) return (uint8_t)*z.hl;
    return z.r[n];
}

static void set_r(int n, uint8_t v)
{
    if (n == 7) z.r[A] = v;
    else if (z.hl && n == 4) *z.hl = (uint16_t)((*z.hl & 0x00FF) | v << 8);
    else if (z.hl && n == 5) *z.hl = (uint16_t)((*z.hl & 0xFF00) | v);
    else z.r[n] = v;
}

/* ---- Arithmetic -------------------------------------------------------------------- */

static uint8_t szxy(uint8_t v) { return (uint8_t)((v & (SF | YF | XF)) | (v ? 0 : ZF)); }

static uint8_t parity(uint8_t v)
{
    v ^= (uint8_t)(v >> 4);
    v ^= (uint8_t)(v >> 2);
    v ^= (uint8_t)(v >> 1);
    return v & 1 ? 0 : PF;
}

static uint8_t add8(uint8_t a, uint8_t b, unsigned carry)
{
    unsigned r = (unsigned)a + b + carry;
    z.r[F] = (uint8_t)(szxy((uint8_t)r) | ((a ^ b ^ r) & HF) | ((~(a ^ b) & (a ^ r) & 0x80) ? PF : 0) | (r > 0xFF ? CF : 0));
    return (uint8_t)r;
}

static uint8_t sub8(uint8_t a, uint8_t b, unsigned carry)
{
    unsigned r = (unsigned)a - b - carry;
    z.r[F] = (uint8_t)(szxy((uint8_t)r) | ((a ^ b ^ r) & HF) | (((a ^ b) & (a ^ r) & 0x80) ? PF : 0) | NF | (r > 0xFF ? CF : 0));
    return (uint8_t)r;
}

static void alu(int op, uint8_t v)
{
    uint8_t a = z.r[A], c = z.r[F] & CF;
    switch (op) {
    case 0: a = add8(a, v, 0); break;
    case 1: a = add8(a, v, c); break;
    case 2: a = sub8(a, v, 0); break;
    case 3: a = sub8(a, v, c); break;
    case 4: a &= v; z.r[F] = (uint8_t)(szxy(a) | parity(a) | HF); break;
    case 5: a ^= v; z.r[F] = (uint8_t)(szxy(a) | parity(a)); break;
    case 6: a |= v; z.r[F] = (uint8_t)(szxy(a) | parity(a)); break;
    default: sub8(a, v, 0); z.r[F] = (uint8_t)((z.r[F] & ~(YF | XF)) | (v & (YF | XF))); break;   /* cp */
    }
    z.r[A] = a;
}

static uint8_t inc8(uint8_t v)
{
    v++;
    z.r[F] = (uint8_t)((z.r[F] & CF) | szxy(v) | ((v & 0x0F) == 0 ? HF : 0) | (v == 0x80 ? PF : 0));
    return v;
}

static uint8_t dec8(uint8_t v)
{
    v--;
    z.r[F] = (uint8_t)((z.r[F] & CF) | szxy(v) | ((v & 0x0F) == 0x0F ? HF : 0) | (v == 0x7F ? PF : 0) | NF);
    return v;
}

static void add_hl(uint16_t v)
{
    uint16_t a = get_hl();
    uint32_t r = (uint32_t)a + v;
    z.r[F] = (uint8_t)((z.r[F] & (SF | ZF | PF)) | ((r >> 8) & (YF | XF)) | (((a ^ v ^ r) >> 8) & HF) | (r > 0xFFFF ? CF : 0));
    set_hl((uint16_t)r);
}

static void adc_sbc_hl(uint16_t v, bool sub)
{
    uint16_t a = pair(H);
    unsigned c = z.r[F] & CF;
    uint32_t r = sub ? (uint32_t)a - v - c : (uint32_t)a + v + c;
    uint16_t over = sub ? (a ^ v) & (a ^ (uint16_t)r) : (uint16_t)(~(a ^ v) & (a ^ (uint16_t)r));
    z.r[F] = (uint8_t)(((r >> 8) & (SF | YF | XF)) | ((uint16_t)r ? 0 : ZF) | (((a ^ v ^ r) >> 8) & HF) |
                       (over & 0x8000 ? PF : 0) | (sub ? NF : 0) | (r > 0xFFFF ? CF : 0));
    set_pair(H, (uint16_t)r);
}

static void daa(void)
{
    uint8_t a = z.r[A], f = z.r[F], add = 0, c = f & CF;
    if ((f & HF) || (a & 0x0F) > 9) add = 6;
    if (c || a > 0x99) { add |= 0x60; c = CF; }
    uint8_t r = (uint8_t)(f & NF ? a - add : a + add);
    z.r[F] = (uint8_t)(szxy(r) | parity(r) | ((a ^ r) & HF) | (f & NF) | c);
    z.r[A] = r;
}

static uint8_t shift(int op, uint8_t v)                 /* CB 00-3F */
{
    unsigned c = z.r[F] & CF, out;
    switch (op) {
    case 0:  out = v >> 7; v = (uint8_t)(v << 1 | out); break;          /* rlc */
    case 1:  out = v & 1;  v = (uint8_t)(v >> 1 | out << 7); break;     /* rrc */
    case 2:  out = v >> 7; v = (uint8_t)(v << 1 | c); break;            /* rl */
    case 3:  out = v & 1;  v = (uint8_t)(v >> 1 | c << 7); break;       /* rr */
    case 4:  out = v >> 7; v = (uint8_t)(v << 1); break;                /* sla */
    case 5:  out = v & 1;  v = (uint8_t)(v >> 1 | (v & 0x80)); break;   /* sra */
    case 6:  out = v >> 7; v = (uint8_t)(v << 1 | 1); break;            /* sll */
    default: out = v & 1;  v = (uint8_t)(v >> 1); break;                /* srl */
    }
    z.r[F] = (uint8_t)(szxy(v) | parity(v) | out);
    return v;
}

/* ---- Instructions ------------------------------------------------------------------ */

static bool cond(int n)
{
    static const uint8_t bit[4] = { ZF, CF, PF, SF };
    return ((z.r[F] & bit[n >> 1]) != 0) == (n & 1);
}

static void op_cb(void)
{
    uint16_t addr = 0;
    if (z.hl) { addr = operand_addr(); z.cycles -= 4; } /* DD CB d op: 20 for bit, 23 for the rest */
    uint8_t op = fetch();
    int x = op >> 6, y = op >> 3 & 7, n = op & 7;
    bool mem = z.hl || n == 6;
    if (!z.hl && n == 6) addr = pair(H);
    uint8_t v = mem ? rd(addr) : z.r[n];
    if (x == 1) {                                       /* bit */
        uint8_t t = (uint8_t)(v & 1u << y);
        uint8_t from = mem ? (uint8_t)(addr >> 8) : v;
        z.r[F] = (uint8_t)((z.r[F] & CF) | HF | (t & SF) | (t ? 0 : ZF | PF) | (from & (YF | XF)));
        z.cycles += mem ? 12 : 8;
        return;
    }
    if (x == 0) v = shift(y, v);
    else if (x == 2) v &= (uint8_t)~(1u << y);
    else v |= (uint8_t)(1u << y);
    if (mem) wr(addr, v);
    if (!mem || (z.hl && n != 6)) z.r[n] = v;           /* DD CB: into a register too */
    z.cycles += mem ? 15 : 8;
}

/* ldi, cpi, ini, outi and the rest: y bit 0 = down, bit 1 = repeat */
static void op_block(int y, int kind)
{
    int step = y & 1 ? -1 : 1;
    bool repeat = false;
    uint16_t hl = pair(H), bc = pair(B);
    z.cycles += 16;
    if (kind == 0) {                                    /* ldi */
        uint8_t v = rd(hl);
        wr(pair(D), v);
        set_pair(D, (uint16_t)(pair(D) + step));
        set_pair(H, (uint16_t)(hl + step));
        set_pair(B, --bc);
        uint8_t n = (uint8_t)(v + z.r[A]);
        z.r[F] = (uint8_t)((z.r[F] & (SF | ZF | CF)) | (bc ? PF : 0) | (n & XF) | (n & 2 ? YF : 0));
        repeat = bc != 0;
    } else if (kind == 1) {                             /* cpi */
        uint8_t v = rd(hl), c = z.r[F] & CF, r = sub8(z.r[A], v, 0), h = z.r[F] & HF;
        set_pair(H, (uint16_t)(hl + step));
        set_pair(B, --bc);
        uint8_t n = (uint8_t)(r - (h ? 1 : 0));
        z.r[F] = (uint8_t)((r & SF) | (r ? 0 : ZF) | h | (bc ? PF : 0) | NF | c | (n & XF) | (n & 2 ? YF : 0));
        repeat = bc != 0 && r != 0;
    } else {                                            /* ini, outi: nothing on the ports */
        if (kind == 2) wr(hl, 0xFF); else rd(hl);
        set_pair(H, (uint16_t)(hl + step));
        z.r[B] = dec8(z.r[B]);
        repeat = z.r[B] != 0;
    }
    if (y & 2 && repeat) { z.pc -= 2; z.cycles += 5; }
}

static void op_ed(void)
{
    z.hl = NULL;                                        /* DD / FD before it do nothing */
    uint8_t op = fetch();
    int x = op >> 6, y = op >> 3 & 7, n = op & 7;
    if (x == 2 && y >= 4 && n < 4) { op_block(y - 4, n); return; }
    if (x != 1) { z.cycles += 8; return; }              /* two nops */
    switch (n) {
    case 0:                                             /* in r,(c) */
        z.r[F] = (uint8_t)((z.r[F] & CF) | szxy(0xFF) | parity(0xFF));
        if (y != 6) z.r[y] = 0xFF;
        z.cycles += 12;
        break;
    case 1: z.cycles += 12; break;                      /* out (c),r */
    case 2: adc_sbc_hl(get_rp(y >> 1), !(y & 1)); z.cycles += 15; break;
    case 3: {
        uint16_t a = fetch16();
        if (y & 1) set_rp(y >> 1, rd16(a)); else wr16(a, get_rp(y >> 1));
        z.cycles += 20;
        break;
    }
    case 4: z.r[A] = sub8(0, z.r[A], 0); z.cycles += 8; break;
    case 5: z.pc = pop(); z.iff1 = z.iff2; z.cycles += 14; break;
    case 6: { static const uint8_t mode[4] = { 0, 0, 1, 2 }; z.im = mode[y & 3]; z.cycles += 8; break; }
    default:
        z.cycles += 9;
        if (y == 0) z.i = z.r[A];
        else if (y == 1) z.refresh = z.r[A];
        else if (y < 4) {
            z.r[A] = y == 2 ? z.i : z.refresh;
            z.r[F] = (uint8_t)((z.r[F] & CF) | szxy(z.r[A]) | (z.iff2 ? PF : 0));
        } else if (y < 6) {                             /* rrd, rld */
            uint16_t hl = pair(H);
            uint8_t m = rd(hl), a = z.r[A];
            if (y == 4) { wr(hl, (uint8_t)(a << 4 | m >> 4)); a = (uint8_t)((a & 0xF0) | (m & 0x0F)); }
            else        { wr(hl, (uint8_t)(m << 4 | (a & 0x0F))); a = (uint8_t)((a & 0xF0) | m >> 4); }
            z.r[A] = a;
            z.r[F] = (uint8_t)((z.r[F] & CF) | szxy(a) | parity(a));
            z.cycles += 9;
        }
        break;
    }
}

static void jump_relative(bool taken)
{
    int8_t e = (int8_t)fetch();
    z.cycles += 7;
    if (taken) { z.pc = (uint16_t)(z.pc + e); z.cycles += 5; }
}

static void op_x0(int y, int n)
{
    int p = y >> 1, q = y & 1;
    switch (n) {
    case 0:
        if (y == 0) z.cycles += 4;
        else if (y == 1) {                              /* ex af,af' */
            for (int i = F; i <= A; i++) { uint8_t t = z.r[i]; z.r[i] = z.alt[i]; z.alt[i] = t; }
            z.cycles += 4;
        }
        else if (y == 2) { z.r[B]--; z.cycles += 1; jump_relative(z.r[B] != 0); }   /* djnz */
        else jump_relative(y == 3 || cond(y - 4));
        break;
    case 1:
        if (q) { add_hl(get_rp(p)); z.cycles += 11; }
        else { set_rp(p, fetch16()); z.cycles += 10; }
        break;
    case 2:
        if (p < 2) {
            if (q) z.r[A] = rd(pair(p * 2)); else wr(pair(p * 2), z.r[A]);
            z.cycles += 7;
        } else {
            uint16_t a = fetch16();
            if (p == 2) { if (q) set_hl(rd16(a)); else wr16(a, get_hl()); z.cycles += 16; }
            else        { if (q) z.r[A] = rd(a); else wr(a, z.r[A]); z.cycles += 13; }
        }
        break;
    case 3: set_rp(p, (uint16_t)(get_rp(p) + (q ? -1 : 1))); z.cycles += 6; break;
    case 4:
    case 5:
        if (y == 6) {
            uint16_t a = operand_addr();
            uint8_t v = rd(a);
            wr(a, n == 4 ? inc8(v) : dec8(v));
            z.cycles += 11;
        } else {
            set_r(y, n == 4 ? inc8(get_r(y)) : dec8(get_r(y)));
            z.cycles += 4;
        }
        break;
    case 6:
        if (y == 6) {
            uint16_t a = operand_addr();
            if (z.hl) z.cycles -= 3;                    /* the displacement's time overlaps */
            wr(a, fetch());
            z.cycles += 10;
        } else { set_r(y, fetch()); z.cycles += 7; }
        break;
    default: {
        uint8_t a = z.r[A], f = z.r[F];
        z.cycles += 4;
        if (y < 4) {                                    /* rlca, rrca, rla, rra */
            uint8_t keep = f & (SF | ZF | PF), v = shift(y, a);
            z.r[A] = v;
            z.r[F] = (uint8_t)(keep | (v & (YF | XF)) | (z.r[F] & CF));
        }
        else if (y == 4) daa();
        else if (y == 5) { z.r[A] = (uint8_t)~a; z.r[F] = (uint8_t)((f & (SF | ZF | PF | CF)) | HF | NF | (z.r[A] & (YF | XF))); }
        else if (y == 6) z.r[F] = (uint8_t)((f & (SF | ZF | PF)) | CF | (a & (YF | XF)));
        else z.r[F] = (uint8_t)((f & (SF | ZF | PF)) | (f & CF ? HF : CF) | (a & (YF | XF)));
        break;
    }
    }
}

static void op_x3(int y, int n)
{
    int p = y >> 1, q = y & 1;
    switch (n) {
    case 0:
        z.cycles += 5;
        if (cond(y)) { z.pc = pop(); z.cycles += 6; }
        break;
    case 1:
        if (!q) { uint16_t v = pop(); if (p == 3) set_af(v); else set_rp(p, v); z.cycles += 10; }
        else if (p == 0) { z.pc = pop(); z.cycles += 10; }
        else if (p == 1) {                              /* exx */
            for (int i = B; i <= L; i++) { uint8_t t = z.r[i]; z.r[i] = z.alt[i]; z.alt[i] = t; }
            z.cycles += 4;
        }
        else if (p == 2) { z.pc = get_hl(); z.cycles += 4; }
        else { z.sp = get_hl(); z.cycles += 6; }
        break;
    case 2: { uint16_t a = fetch16(); if (cond(y)) z.pc = a; z.cycles += 10; break; }
    case 3:
        if (y == 0) { z.pc = fetch16(); z.cycles += 10; }
        else if (y == 1) op_cb();
        else if (y < 4) { fetch(); if (y == 3) z.r[A] = 0xFF; z.cycles += 11; }   /* out, in */
        else if (y == 4) { uint16_t v = rd16(z.sp); wr16(z.sp, get_hl()); set_hl(v); z.cycles += 19; }
        else if (y == 5) { uint16_t v = pair(D); set_pair(D, pair(H)); set_pair(H, v); z.cycles += 4; }
        else { z.iff1 = z.iff2 = y == 7; z.after_ei = y == 7; z.cycles += 4; }
        break;
    case 4: { uint16_t a = fetch16(); z.cycles += 10; if (cond(y)) { push(z.pc); z.pc = a; z.cycles += 7; } break; }
    case 5:
        if (!q) { push(p == 3 ? get_af() : get_rp(p)); z.cycles += 11; }
        else { uint16_t a = fetch16(); push(z.pc); z.pc = a; z.cycles += 17; }   /* DD, ED, FD: in step */
        break;
    case 6: alu(y, fetch()); z.cycles += 7; break;
    default: push(z.pc); z.pc = (uint16_t)(y * 8); z.cycles += 11; break;
    }
}

static void step(void)
{
    covered[z.pc & 0x1FFF] = 1;
    z.after_ei = false;
    z.hl = NULL;
    uint8_t op = fetch();
    while (op == 0xDD || op == 0xFD) {
        z.hl = op == 0xDD ? &z.ix : &z.iy;
        z.cycles += 4;
        op = fetch();
    }
    if (op == 0xED) { op_ed(); return; }
    int x = op >> 6, y = op >> 3 & 7, n = op & 7;
    if (x == 0) op_x0(y, n);
    else if (x == 3) op_x3(y, n);
    else if (op == 0x76) { z.halted = true; z.cycles += 4; }
    else if (x == 1) {                                  /* ld r,r' */
        z.cycles += 4;
        if (n == 6) { uint8_t v = rd(operand_addr()); z.cycles += 3; if (y == 7) z.r[A] = v; else z.r[y] = v; }
        else if (y == 6) { uint8_t v = n == 7 ? z.r[A] : z.r[n]; wr(operand_addr(), v); z.cycles += 3; }
        else set_r(y, get_r(n));
    }
    else if (n == 6) { alu(y, rd(operand_addr())); z.cycles += 7; }
    else { alu(y, get_r(n)); z.cycles += 4; }
}

/* ---- The program ------------------------------------------------------------------- */

static void run(void)
{
    memset(&z, 0, sizeof z);
    memset(covered, 0, sizeof covered);
    z.sp = 0xFFFF;
    set_af(0xFFFF);
    for (;;) {
        unsigned before = z80_cycles();
        z.cycles = 0;
        if (z.irq && z.iff1 && !z.after_ei) {
            if (z.im == 2) nmd_fatal("Z80 interrupt mode 2 is not supported");
            z.irq = 0;
            z.halted = false;
            z.iff1 = z.iff2 = false;
            push(z.pc);
            z.pc = 0x0038;
            z.cycles = 13;
        }
        else if (z.halted) { z.cycles = 4; z.after_ei = false; }
        else step();
        z.irq = z.irq > z.cycles ? z.irq - z.cycles : 0;
        z80_delay(z.cycles);
        if (z80_cycles() < before) z.irq = IRQ_CYCLES;  /* another frame has begun */
    }
}

const nmd_z80_routine nmd_z80_original[1] = {
    { 0x0000, run, "the original Z80 program" },
};
