/* trace.c - bus trace writer and parser (docs/trace-format.md). */
#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "internal.h"

static FILE *trace_file;

/*
 * Poll collapsing (docs/trace-format.md, "Poll reads"), one state per bus: the 68000's and
 * the Z80's waits interleave frame by frame and must not reset each other's.
 */
static bool           poll_active[2], poll_have_last[2];
static nmd_trace_line poll_last[2];

void nmd_trace_poll_begin_bus(nmd_trace_bus b)  { poll_active[b] = true; poll_have_last[b] = false; }
void nmd_trace_poll_pause_bus(nmd_trace_bus b)  { poll_active[b] = false; }
void nmd_trace_poll_resume_bus(nmd_trace_bus b) { poll_active[b] = true; }
void nmd_trace_poll_end_bus(nmd_trace_bus b)    { poll_active[b] = false; poll_have_last[b] = false; }
bool nmd_trace_poll_active_bus(nmd_trace_bus b)  { return poll_active[b]; }
void nmd_trace_poll_begin(void)  { nmd_trace_poll_begin_bus(NMD_TRACE_M68K); }
void nmd_trace_poll_pause(void)  { nmd_trace_poll_pause_bus(NMD_TRACE_M68K); }
void nmd_trace_poll_resume(void) { nmd_trace_poll_resume_bus(NMD_TRACE_M68K); }
void nmd_trace_poll_end(void)    { nmd_trace_poll_end_bus(NMD_TRACE_M68K); }

void nmd_trace_open(FILE *f) { trace_file = f; }
bool nmd_trace_enabled(void) { return trace_file != NULL; }

static bool z80_chips;
void nmd_trace_z80_chips(bool on) { z80_chips = on; }

static uint32_t c_stack_top;
void     nmd_trace_set_c_stack(uint32_t top) { c_stack_top = top & 0xFFFFFF; }
uint32_t nmd_trace_c_stack(void) { return c_stack_top; }

void nmd_trace_access(nmd_trace_bus bus, bool write, unsigned bits, uint32_t addr, uint32_t value)
{
    if (!trace_file) return;
    if (z80_chips && bus == NMD_TRACE_Z80 && (addr < 0x4000 || (addr >= 0x8000 && !write))) return;
    unsigned b = bus == NMD_TRACE_Z80 ? 1u : 0u;
    if (poll_active[b] && !write) {
        nmd_trace_line *l = &poll_last[b];
        if (poll_have_last[b] && l->bits == bits && l->addr == addr && l->value == value) return;
        l->bus = bus;
        l->bits = bits;
        l->addr = addr;
        l->value = value;
        poll_have_last[b] = true;
    }
    const char *prefix = bus == NMD_TRACE_Z80 ? "Z" : "";
    const char *arrow  = write ? "<-" : "->";
    if (bus == NMD_TRACE_Z80) {
        fprintf(trace_file, "%s%c%u %04X %s %02X", prefix, write ? 'W' : 'R', bits,
                addr & 0xFFFF, arrow, value & 0xFF);
        if (z80_chips) fprintf(trace_file, " @%u", z80_cycles());
        fputc('\n', trace_file);
    }
    else if (bits == 8)
        fprintf(trace_file, "%c8 %06X %s %02X\n", write ? 'W' : 'R', addr & 0xFFFFFF, arrow, value & 0xFF);
    else
        fprintf(trace_file, "%c16 %06X %s %04X\n", write ? 'W' : 'R', addr & 0xFFFFFF, arrow, value & 0xFFFF);
}

void nmd_trace_comment(const char *fmt, ...)
{
    if (!trace_file) return;
    va_list ap;
    va_start(ap, fmt);
    fputs("# ", trace_file);
    vfprintf(trace_file, fmt, ap);
    fputc('\n', trace_file);
    va_end(ap);
}

static int parse_hex(const char **p, unsigned digits, uint32_t *out)
{
    uint32_t v = 0;
    for (unsigned i = 0; i < digits; i++) {
        char c = (*p)[i];
        if (!isxdigit((unsigned char)c)) return -1;
        v = v << 4 | (uint32_t)(isdigit((unsigned char)c) ? c - '0' : (toupper((unsigned char)c) - 'A' + 10));
    }
    if (isxdigit((unsigned char)(*p)[digits])) return -1;
    *p += digits;
    *out = v;
    return 0;
}

int nmd_trace_parse(const char *line, nmd_trace_line *out)
{
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '\0' || *p == '\n' || *p == '\r' || *p == '#') return 0;

    memset(out, 0, sizeof *out);
    out->bus = NMD_TRACE_M68K;
    if (*p == 'Z') { out->bus = NMD_TRACE_Z80; p++; }
    if (*p == 'R') out->write = false;
    else if (*p == 'W') out->write = true;
    else return -1;
    p++;
    if (p[0] == '8') { out->bits = 8; p += 1; }
    else if (p[0] == '1' && p[1] == '6') { out->bits = 16; p += 2; }
    else return -1;
    if (out->bus == NMD_TRACE_Z80 && out->bits != 8) return -1;
    if (*p++ != ' ') return -1;
    if (parse_hex(&p, out->bus == NMD_TRACE_Z80 ? 4 : 6, &out->addr)) return -1;
    if (strncmp(p, out->write ? " <- " : " -> ", 4) != 0) return -1;
    p += 4;
    if (parse_hex(&p, out->bits / 4, &out->value)) return -1;
    if (out->bus == NMD_TRACE_Z80 && p[0] == ' ' && p[1] == '@') {
        char *end;
        if (!isdigit((unsigned char)p[2])) return -1;
        out->time = (uint32_t)strtoul(p + 2, &end, 10);
        p = end;
    }
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return *p == '\0' ? 1 : -1;
}
