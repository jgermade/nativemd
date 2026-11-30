/*
 * psg.c - SN76489 (the PSG inside the VDP): three square-wave tones and a noise channel.
 *
 * The Sega variant: a 16-bit noise shift register tapped at bits 0 and 3 for white
 * noise, reloaded with $8000 when the noise register is written; a tone period of 0
 * or 1 holds the output high (games use that for sample playback); attenuation in
 * 2 dB steps, 15 = off. The chip runs at the Z80 clock (master / 15) and its counters
 * at that clock / 16: one tick every 240 master clocks.
 */
#include <math.h>
#include <string.h>

#include "internal.h"

#define P (NMD.snd.psg)

/* Output of one channel at each attenuation; filled on reset. */
static int16_t volume_table[16];

void psg_reset(void)
{
    memset(&P, 0, sizeof P);
    for (int i = 0; i < 4; i++) P.vol[i] = 0x0F;
    P.lfsr = 0x8000;
    for (int i = 0; i < 4; i++) P.out[i] = 1;
    for (int i = 0; i < 15; i++)
        volume_table[i] = (int16_t)lround(NMD_PSG_MAX * pow(10.0, -0.1 * i)); /* 2 dB a step */
    volume_table[15] = 0;
}

void psg_apply(uint8_t v)
{
    if (v & 0x80) {
        P.latch = (uint8_t)((v >> 4) & 7);
        unsigned ch = P.latch >> 1;
        if (P.latch & 1) P.vol[ch] = v & 0x0F;
        else if (ch < 3) P.tone[ch] = (uint16_t)((P.tone[ch] & 0x3F0) | (v & 0x0F));
        else { P.noise = v & 7; P.lfsr = 0x8000; }
    } else {
        unsigned ch = P.latch >> 1;
        if (P.latch & 1) P.vol[ch] = v & 0x0F;
        else if (ch < 3) P.tone[ch] = (uint16_t)((P.tone[ch] & 0x00F) | ((v & 0x3F) << 4));
        else { P.noise = v & 7; P.lfsr = 0x8000; }
    }
}

/* One counter tick (master clock / 240). */
static void tick(void)
{
    for (int ch = 0; ch < 3; ch++) {
        if (P.count[ch] > 0) P.count[ch]--;
        if (P.count[ch] == 0) {
            P.count[ch] = P.tone[ch];
            if (P.tone[ch] <= 1) P.out[ch] = 1;
            else P.out[ch] = !P.out[ch];
        }
    }
    if (P.count[3] > 0) P.count[3]--;
    if (P.count[3] == 0) {
        unsigned rate = P.noise & 3;
        P.count[3] = rate == 3 ? P.tone[2] : (uint16_t)(0x10u << rate);
        if (P.count[3] == 0) P.count[3] = 1;
        P.noise_ff = !P.noise_ff;
        if (P.noise_ff) {                               /* the register shifts on rising edges */
            unsigned in = (P.noise & 4) ? ((P.lfsr ^ (P.lfsr >> 3)) & 1) : (P.lfsr & 1);
            P.lfsr = (uint16_t)((P.lfsr >> 1) | (in << 15));
            P.out[3] = P.lfsr & 1;
        }
    }
}

int32_t psg_run(uint32_t master_clocks)
{
    int32_t sum = 0;
    unsigned n = 0;
    P.phase += master_clocks;
    while (P.phase >= 240) {
        P.phase -= 240;
        tick();
        int32_t s = 0;
        for (int ch = 0; ch < 4; ch++) s += P.out[ch] ? volume_table[P.vol[ch]] : -volume_table[P.vol[ch]];
        sum += s;
        n++;
    }
    if (n) P.last = sum / (int32_t)n;
    return P.last;
}
