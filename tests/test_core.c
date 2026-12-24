/*
 * test_core - unit tests for the bus, VDP ports/DMA, I/O, traces and state
 * files. Accesses are made directly from the test (no game coroutine).
 */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nativemd/nativemd.h"

static int failures;
static jmp_buf fatal_jmp;
static char fatal_msg[512];

#define CHECK(cond, ...) do { \
    if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
                   fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static void on_fatal(const char *msg)
{
    snprintf(fatal_msg, sizeof fatal_msg, "%s", msg);
    longjmp(fatal_jmp, 1);
}

/* Evaluates stmt and reports whether it raised a fatal error. */
#define EXPECT_FATAL(stmt) do { \
    fatal_msg[0] = 0; \
    if (setjmp(fatal_jmp) == 0) { stmt; failures++; \
        fprintf(stderr, "FAIL %s:%d: expected fatal from %s\n", __FILE__, __LINE__, #stmt); } \
    } while (0)

static int dummy_calls;
static void dummy(void) { dummy_calls++; }
static void rom_writer(void) { m68k_wr8(0x000123, 0x5A); } /* test_rom_writes */
static void inner(void) { wait_vblank(); m68k_wr8(0xFF2000, 0x11); }                     /* test_entry */
static void outer(void) { m68k_wr8(0xFF2001, m68k_rd8(0xFF2000) + 1); for (;;) wait_vblank(); }
static const nmd_routine routines[] = { { 0x000200, dummy, "Dummy" }, { 0x000400, rom_writer, "RomWriter" },
                                        { 0x000420, inner, "Inner" }, { 0x000440, outer, "Outer" } };
static const nmd_game game = { .name = "core", .routines = routines, .routine_count = 4 };

static uint8_t rom[0x1000];

static void setup(void)
{
    memset(rom, 0, sizeof rom);
    memcpy(rom + 0x100, "SEGA MEGA DRIVE ", 16);
    rom[0x004 + 2] = 0x02; /* reset PC 0x200 */
    for (int i = 0; i < 16; i++) { rom[0x800 + 2 * i] = (uint8_t)(i >> 4); rom[0x801 + 2 * i] = (uint8_t)(i * 0x11); }
    nmd_config cfg = { .video = NMD_VIDEO_NTSC };
    if (!nmd_init(&cfg, &game, rom, sizeof rom)) { fprintf(stderr, "init failed\n"); exit(2); }
}

static void test_ram(void)
{
    setup();
    m68k_wr16(0xFF1000, 0x1234);
    CHECK(m68k_rd8(0xFF1000) == 0x12 && m68k_rd8(0xFF1001) == 0x34, "big-endian RAM");
    m68k_wr32(0xFF1004, 0xDEADBEEF);
    CHECK(m68k_rd32(0xFF1004) == 0xDEADBEEF, "rd32");
    CHECK(m68k_rd16(0xE01004) == 0xDEAD, "RAM mirror at E00000");
    m68k_wr32_predec(0xFF1008, 0x01020304);
    CHECK(m68k_rd32(0xFF1008) == 0x01020304, "wr32_predec value");
    m68k_clr16(0xFF1000);
    CHECK(m68k_rd16(0xFF1000) == 0, "clr16");
    m68k_wr8(0xFF1010, 0x05);
    CHECK(m68k_tas(0xFF1010) == 0x05 && m68k_rd8(0xFF1010) == 0x05, "TAS does not write back");
    M68K_RMW16(0xFF1012, v + 3);
    CHECK(m68k_rd16(0xFF1012) == 3, "RMW16");
    CHECK(m68k_rd16(0x000800) == 0x0000 && m68k_rd16(0x000802) == 0x0011, "ROM read");
}

static void test_fatal(void)
{
    setup();
    nmd_set_fatal_handler(on_fatal);
    EXPECT_FATAL(m68k_rd16(0xFF0001));
    CHECK(strstr(fatal_msg, "odd") != NULL, "odd-address message: %s", fatal_msg);
    EXPECT_FATAL(m68k_rd16(0x400000));
    EXPECT_FATAL(m68k_rd8(0x002000)); /* beyond the 4 KB test ROM */
    EXPECT_FATAL(m68k_wr8(0xA00000, 1)); /* Z80 RAM without BUSREQ */
    EXPECT_FATAL(call_routine(0x000300));
    CHECK(strstr(fatal_msg, "000300") != NULL, "missing routine message: %s", fatal_msg);
    EXPECT_FATAL(call_routine(0x000500)); /* a jump to an address without C */
    CHECK(strstr(fatal_msg, "000500") != NULL, "missing routine message: %s", fatal_msg);
    nmd_set_fatal_handler(NULL);
}

/* An address where the ROM has only a jump stands for the routine it jumps to. */
static void test_jump_islands(void)
{
    static const uint8_t code[] = {
        0x4E, 0xF9, 0x00, 0x00, 0x02, 0x00,             /* 600 jmp ($200).l */
        0x4E, 0xF8, 0x02, 0x00,                         /* 606 jmp ($200).w */
        0x60, 0x00, 0xFB, 0xF4,                         /* 60A bra.w $200 */
        0x60, 0x00, 0xFF, 0xF0,                         /* 60E bra.w $600 */
        0x60, 0x00, 0xFF, 0xFE,                         /* 612 bra.w itself */
        0x4E, 0x71, 0x4E, 0xF9, 0x00, 0x00, 0x02, 0x00, /* 616 nop; jmp ($200).l: code, not a jump */
        0x60, 0xE0,                                     /* 61E bra.s $600 */
    };
    setup();
    memcpy(rom + 0x600, code, sizeof code);
    nmd_config cfg = { .video = NMD_VIDEO_NTSC };
    if (!nmd_init(&cfg, &game, rom, sizeof rom)) exit(2);
    nmd_set_fatal_handler(on_fatal);
    dummy_calls = 0;
    call_routine(0x000600); call_routine(0x000606); call_routine(0x00060A); jump_routine(0x00060E); call_routine(0x00061E);
    CHECK(dummy_calls == 5, "jumps followed: %d", dummy_calls);
    EXPECT_FATAL(call_routine(0x000612));
    EXPECT_FATAL(call_routine(0x000616));
    CHECK(dummy_calls == 5, "nothing else followed: %d", dummy_calls);
    nmd_set_fatal_handler(NULL);
}

/* An entry inside a routine: when it returns, the game goes on at the address on its stack,
 * through a jump; with an empty stack it ends there. */
static void test_entry(void)
{
    for (int empty = 0; empty < 2; empty++) {
        setup();
        rom[1] = 0xFF; rom[2] = 0xFE;                       /* the initial SSP: FFFE00 */
        rom[0x480] = 0x60; rom[0x481] = 0xBE;               /* 480 bra.s $440 */
        nmd_config cfg = { .video = NMD_VIDEO_NTSC };
        if (!nmd_init(&cfg, &game, rom, sizeof rom)) exit(2);
        M68K.a[7] = empty ? 0xFFFFFE00u : 0xFFFFFDFCu;
        M68K.sr = 0x2700;
        m68k_wr32(0xFFFDFC, 0x480);
        nmd_set_entry(0x000420);
        uint64_t frames = nmd_run_frames(4);
        CHECK(m68k_rd8(0xFF2000) == 0x11, "the entry ran");
        CHECK(m68k_rd8(0xFF2001) == (empty ? 0 : 0x12), "its return address %s", empty ? "not run" : "run");
        CHECK(empty ? frames < 4 : frames == 4 && M68K.a[7] == 0xFFFFFE00u, "%llu frames", (unsigned long long)frames);
        nmd_shutdown();
    }
}

/* What was written to a temporary file, as text; closes it. */
static void read_back(FILE *f, char *buf, size_t size)
{
    rewind(f);
    buf[fread(buf, 1, size - 1, f)] = 0;
    fclose(f);
}

/* A temporary file with a recorded trace, ready to read. */
static FILE *recording(const char *rec)
{
    FILE *f = tmpfile();
    fputs(rec, f);
    rewind(f);
    return f;
}

/* ROM writes without a mapper: no effect, traced, counted; fatal in strict mode. */
static void test_rom_writes(void)
{
    setup();
    static char buf[4096];
    FILE *mem = tmpfile();
    CHECK(mem != NULL, "temporary file");
    nmd_trace_open(mem);
    m68k_wr16(0x000100, 0xBEEF);
    m68k_wr16(0x000100, 0x0001);
    call_routine(0x000400);
    nmd_trace_open(NULL);
    read_back(mem, buf, sizeof buf);
    CHECK(memcmp(nmd_rom(NULL) + 0x100, "SE", 2) == 0, "ROM unchanged by a write");
    CHECK(strstr(buf, "000100") && strstr(buf, "BEEF") && strstr(buf, "000123"),
          "ROM writes traced: %s", buf);
    const nmd_rom_write_site *sites;
    uint64_t other;
    size_t n = nmd_rom_write_sites(&sites, &other);
    CHECK(n == 2 && other == 0 && nmd_rom_write_total() == 3, "ROM write sites %zu, total %llu",
          n, (unsigned long long)nmd_rom_write_total());
    if (n == 2) {
        CHECK(sites[0].addr == 0x100 && sites[0].count == 2 && sites[0].first_bits == 16 &&
              sites[0].first_value == 0xBEEF && !sites[0].first_known, "first site");
        CHECK(sites[1].addr == 0x123 && sites[1].count == 1 && sites[1].first_from_c &&
              sites[1].first_known && sites[1].first_origin == 0x400, "site written by C");
    }
    setup();
    CHECK(nmd_rom_write_total() == 0, "nmd_init clears the ROM write table");

    nmd_config cfg = { .video = NMD_VIDEO_NTSC, .rom_writes = NMD_ROM_WRITES_FATAL };
    if (!nmd_init(&cfg, &game, rom, sizeof rom)) exit(2);
    nmd_set_fatal_handler(on_fatal);
    M68K.d[3] = 0x12345678;
    EXPECT_FATAL(call_routine(0x000400));
    CHECK(strstr(fatal_msg, "000123") && strstr(fatal_msg, "C routine 000400") && strstr(fatal_msg, "12345678"),
          "strict message: %s", fatal_msg);
    nmd_set_fatal_handler(NULL);
}

static void test_vdp(void)
{
    setup();
    /* Register write and CRAM write with autoincrement. */
    m68k_wr16(HW_VDP_CTRL, VDP_REG(15, 2));
    m68k_wr32(HW_VDP_CTRL, VDP_CRAM_WRITE(0x0002));
    m68k_wr16(HW_VDP_DATA, 0x0FFF);
    m68k_wr16(HW_VDP_DATA, 0x0246);
    CHECK(nmd_cram()[1] == 0x0EEE, "CRAM masks to 9 bits: %04X", nmd_cram()[1]);
    CHECK(nmd_cram()[2] == 0x0246, "CRAM autoinc: %04X", nmd_cram()[2]);

    /* VRAM write and read back. */
    m68k_wr32(HW_VDP_CTRL, VDP_VRAM_WRITE(0x1234 & ~1u));
    m68k_wr16(HW_VDP_DATA, 0xA55A);
    CHECK(nmd_vram()[0x1234] == 0xA5 && nmd_vram()[0x1235] == 0x5A, "VRAM write");
    m68k_wr32(HW_VDP_CTRL, VDP_CMD(VDP_CODE_VRAM_RD, 0x1234));
    CHECK(m68k_rd16(HW_VDP_DATA) == 0xA55A, "VRAM read");

    /* Address bits 14-15 come from the second word. */
    m68k_wr32(HW_VDP_CTRL, VDP_VRAM_WRITE(0xF000));
    m68k_wr16(HW_VDP_DATA, 0x1122);
    CHECK(nmd_vram()[0xF000] == 0x11, "VRAM high address");

    /* VSRAM. */
    m68k_wr32(HW_VDP_CTRL, VDP_VSRAM_WRITE(0x0000));
    m68k_wr16(HW_VDP_DATA, 0xFFFF);
    CHECK(nmd_vsram()[0] == 0x07FF, "VSRAM mask %04X", nmd_vsram()[0]);

    /* 68k -> VRAM DMA from ROM $800, 16 words. */
    m68k_wr16(HW_VDP_CTRL, VDP_REG(1, 0x14));
    m68k_wr16(HW_VDP_CTRL, VDP_REG(19, 16));
    m68k_wr16(HW_VDP_CTRL, VDP_REG(20, 0));
    m68k_wr16(HW_VDP_CTRL, VDP_REG(21, (0x800 >> 1) & 0xFF));
    m68k_wr16(HW_VDP_CTRL, VDP_REG(22, (0x800 >> 9) & 0xFF));
    m68k_wr16(HW_VDP_CTRL, VDP_REG(23, 0));
    m68k_wr32(HW_VDP_CTRL, VDP_CMD(VDP_CODE_VRAM_WR | VDP_CODE_DMA, 0x2000));
    CHECK(memcmp(nmd_vram() + 0x2000, rom + 0x800, 32) == 0, "68k->VRAM DMA");
    CHECK(nmd_vdp_regs()[19] == 0 && nmd_vdp_regs()[20] == 0, "DMA length cleared");

    /* VRAM fill: 0x20 bytes of 0x77 after the first word. */
    m68k_wr16(HW_VDP_CTRL, VDP_REG(15, 1));
    m68k_wr16(HW_VDP_CTRL, VDP_REG(19, 0x20));
    m68k_wr16(HW_VDP_CTRL, VDP_REG(20, 0));
    m68k_wr16(HW_VDP_CTRL, VDP_REG(23, 0x80));
    m68k_wr32(HW_VDP_CTRL, VDP_CMD(VDP_CODE_VRAM_WR | VDP_CODE_DMA, 0x3000));
    m68k_wr16(HW_VDP_DATA, 0x7700);
    int ok = 1;
    for (int i = 2; i < 0x20; i++) ok &= nmd_vram()[0x3000 + i] == 0x77;
    CHECK(ok, "VRAM fill");
    CHECK(nmd_vram()[0x3022] == 0x00, "VRAM fill stops at length");

    /* Status: FIFO empty, VBlank while display is disabled. */
    m68k_wr16(HW_VDP_CTRL, VDP_REG(1, 0x04));
    uint16_t st = m68k_rd16(HW_VDP_CTRL);
    CHECK((st & VDP_STATUS_EMPTY) && (st & VDP_STATUS_VBLANK), "status %04X", st);
}

static void test_io(void)
{
    setup();
    CHECK((m68k_rd8(HW_IO_VERSION) & 0xC0) == 0x00, "version: domestic NTSC");
    m68k_wr8(HW_IO_CTRL1, 0x40);
    m68k_wr8(HW_IO_DATA1, 0x40);
    CHECK((m68k_rd8(HW_IO_DATA1) & 0x7F) == 0x7F, "pad idle, TH high");
    m68k_wr8(HW_IO_DATA1, 0x00);
    CHECK((m68k_rd8(HW_IO_DATA1) & 0x7F) == 0x33, "pad idle, TH low");

    /* Z80 RAM with BUSREQ. */
    m68k_wr16(HW_Z80_BUSREQ, 0x0100);
    CHECK((m68k_rd16(HW_Z80_BUSREQ) & 0x0100) == 0, "bus granted");
    m68k_wr8(0xA01FFF, 0x42);
    CHECK(m68k_rd8(0xA03FFF) == 0x42, "Z80 RAM mirror");
    CHECK(z80_rd(0x1FFF) == 0x42, "z80_rd");
}

static void test_trace(void)
{
    setup();
    char buf[4096] = {0};
    FILE *f = tmpfile();
    nmd_trace_open(f);
    m68k_wr16(0xFF1234, 0x0A3C);
    (void)m68k_rd16(0xFF1234);
    m68k_wr8(0xFF0001, 0x7F);
    m68k_clr8(0xFF0001);
    nmd_trace_open(NULL);
    read_back(f, buf, sizeof buf);
    const char *want =
        "W16 FF1234 <- 0A3C\n"
        "R16 FF1234 -> 0A3C\n"
        "W8 FF0001 <- 7F\n"
        "R8 FF0001 -> 7F\n"
        "W8 FF0001 <- 00\n";
    CHECK(strcmp(buf, want) == 0, "trace text:\n%s", buf);

    nmd_trace_line l;
    CHECK(nmd_trace_parse("R16 FF1234 -> 0A3C", &l) == 1 && !l.write && l.bits == 16 &&
          l.addr == 0xFF1234 && l.value == 0x0A3C, "parse R16");
    CHECK(nmd_trace_parse("ZW8 4000 <- 2B\n", &l) == 1 && l.bus == NMD_TRACE_Z80 && l.write &&
          l.addr == 0x4000 && l.value == 0x2B, "parse ZW8");
    CHECK(l.time == 0 && nmd_trace_parse("ZW8 4000 <- 2B @59735\n", &l) == 1 && l.value == 0x2B && l.time == 59735, "Z80 time");
    CHECK(nmd_trace_parse("W8 FF1234 <- 2B @5", &l) == -1 && nmd_trace_parse("ZW8 4000 <- 2B @", &l) == -1, "no time");
    CHECK(nmd_trace_parse("# call 000200 Main", &l) == 0, "comment");
    CHECK(nmd_trace_parse("R16 FF1234 <- 0A3C", &l) == -1, "wrong arrow");
    CHECK(nmd_trace_parse("R16 FF123 -> 0A3C", &l) == -1, "short address");
    CHECK(nmd_trace_parse("R8 FF1234 -> 0A3C", &l) == -1, "wide 8-bit value");
}

static void test_state(void)
{
    setup();
    m68k_wr16(0xFF0010, 0xBEEF);
    nmd_cram()[5] = 0x0123;
    M68K.d[3] = 0x11223344;
    const char *path = "test_core_state.nmds";
    CHECK(nmd_state_save(path), "save");
    m68k_wr16(0xFF0010, 0);
    nmd_cram()[5] = 0;
    M68K.d[3] = 0;
    CHECK(nmd_state_load(path), "load");
    CHECK(m68k_rd16(0xFF0010) == 0xBEEF && nmd_cram()[5] == 0x0123 && M68K.d[3] == 0x11223344,
          "state round trip");
    remove(path);
}

static void test_replay(void)
{
    setup();
    /* A recorded trace: RAM accesses are ignored, device reads are replayed. */
    const char *rec =
        "R16 FF0000 -> 1234\n"
        "R16 C00004 -> BEEF\n"
        "W8 A10009 <- 40\n"
        "R8 A10003 -> 12\n";
    FILE *f = recording(rec);
    CHECK(nmd_replay_open(f), "replay open");
    fclose(f);
    CHECK(nmd_replay_remaining() == 2, "two device reads recorded");
    CHECK(m68k_rd16(0xFF0000) == 0, "RAM is not replayed");
    CHECK(m68k_rd16(HW_VDP_CTRL) == 0xBEEF, "VDP status replayed");
    CHECK(m68k_rd8(HW_IO_DATA1) == 0x12, "pad replayed");
    CHECK(nmd_replay_remaining() == 0, "replay consumed");
    nmd_set_fatal_handler(on_fatal);
    EXPECT_FATAL(m68k_rd16(HW_VDP_CTRL));                   /* nothing left */
    nmd_replay_close();

    f = recording(rec);
    nmd_replay_open(f);
    fclose(f);
    EXPECT_FATAL(m68k_rd8(HW_IO_DATA1));                    /* out of order */
    CHECK(strstr(fatal_msg, "recorded read16 C00004") != NULL, "mismatch message: %s", fatal_msg);
    nmd_replay_close();
    nmd_set_fatal_handler(NULL);
}

static void test_state_v2(void)
{
    setup();
    m68k_wr32(HW_VDP_CTRL, VDP_VRAM_WRITE(0x1234 & ~1u)); /* leaves addr/code latched */
    m68k_wr8(HW_IO_CTRL1, 0x40);
    m68k_wr16(HW_Z80_BUSREQ, 0x0100);
    const char *path = "test_core_v2.nmds";
    CHECK(nmd_state_save(path), "save");
    setup();
    CHECK(nmd_state_load(path), "load");
    m68k_wr16(HW_VDP_DATA, 0x5AA5);                         /* uses the restored latch */
    CHECK(nmd_vram()[0x1234] == 0x5A, "VDP address latch restored");
    CHECK(m68k_rd8(HW_IO_CTRL1) == 0x40, "I/O control restored");
    CHECK((m68k_rd16(HW_Z80_BUSREQ) & 0x0100) == 0, "Z80 bus request restored");
    remove(path);
}

static void test_state_delta(void)
{
    setup();
    m68k_wr16(0xFF1000, 0x1234);
    const char *base = "test_core_base.nmds", *delta = "test_core_delta.nmds";
    CHECK(nmd_state_save(base), "save the base");
    static nmd_state_image img, back;
    CHECK(nmd_state_read(base, &img), "read the base");
    img.ram[0x1000] = 0xAB;                                 /* a few changes */
    img.ram[0xFFFF] = 0xCD;
    img.regs.d[3] = 0xDEADBEEF;
    CHECK(nmd_state_write_delta(delta, base, &img), "write a delta");
    FILE *f = fopen(delta, "rb");
    long size = -1;
    if (f) { fseek(f, 0, SEEK_END); size = ftell(f); fclose(f); }
    CHECK(size > 0 && size < 1024, "the delta is small");
    CHECK(nmd_state_read(delta, &back), "read the delta");
    CHECK(memcmp(&img, &back, sizeof img) == 0, "delta round trip");
    CHECK(nmd_state_load(delta), "load the delta");
    CHECK(m68k_rd8(0xFF1000) == 0xAB && m68k_rd8(0xFF1001) == 0x34, "the delta applied");
    remove(delta);
    remove(base);
}

int main(void)
{
    test_ram();
    test_fatal();
    test_jump_islands();
    test_entry();
    test_rom_writes();
    test_vdp();
    test_io();
    test_trace();
    test_state();
    test_replay();
    test_state_v2();
    test_state_delta();
    nmd_shutdown();
    if (failures) { fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    printf("test_core: ok\n");
    return 0;
}
