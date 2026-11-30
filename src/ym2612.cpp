/*
 * ym2612.cpp - the YM2612 behind a C interface (internal.h, "ym2612.cpp").
 *
 * Synthesis is ymfm's (third_party/ymfm, BSD-3-Clause). This file adds what ymfm leaves
 * to its host: the timers, counted in the chip's input clocks as samples are generated.
 * The busy flag always reads 0 (the contract has no elapsed time between writes).
 */
#include "ymfm_opn.h"

extern "C" {
#include "internal.h"
}

namespace {

class nmd_ym_interface : public ymfm::ymfm_interface {
public:
    int32_t timer[2] = { -1, -1 };   /* input clocks left, -1 when stopped */

    void ymfm_set_timer(uint32_t tnum, int32_t duration_in_clocks) override
    {
        timer[tnum & 1] = duration_in_clocks;
    }

    /* Advance the timers by `clocks` input clocks. */
    void advance(int32_t clocks)
    {
        for (uint32_t t = 0; t < 2; t++) {
            if (timer[t] < 0) continue;
            timer[t] -= clocks;
            if (timer[t] <= 0) {
                int32_t over = -timer[t];
                timer[t] = -1;
                m_engine->engine_timer_expired(t);       /* re-arms through ymfm_set_timer */
                if (timer[t] > 0) timer[t] = timer[t] > over ? timer[t] - over : 1;
            }
        }
    }
};

struct ym_chip {
    nmd_ym_interface intf;
    ymfm::ym2612     chip;
    ym_chip() : chip(intf) {}
};

ym_chip *ym;

constexpr int32_t CLOCKS_PER_SAMPLE = 144;   /* input clocks per output sample */

} // namespace

extern "C" void ym2612_reset(void)
{
    if (!ym) ym = new ym_chip();
    ym->intf.timer[0] = ym->intf.timer[1] = -1;
    ym->chip.reset();
}

extern "C" void ym2612_write(unsigned port, uint8_t v)
{
    if (!ym) ym2612_reset();
    ym->chip.write(port & 3, v);
}

extern "C" uint8_t ym2612_status(void)
{
    if (!ym) ym2612_reset();
    return ym->chip.read_status();
}

extern "C" void ym2612_generate(int32_t *left, int32_t *right)
{
    if (!ym) ym2612_reset();
    ymfm::ym2612::output_data out;
    ym->chip.generate(&out, 1);
    ym->intf.advance(CLOCKS_PER_SAMPLE);
    *left = out.data[0];
    *right = out.data[1];
}
