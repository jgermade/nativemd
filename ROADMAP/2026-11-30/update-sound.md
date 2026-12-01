# nativemd — plan update: sound done (2026-11-30, second update)

Supersedes `update.md` in this directory. History: `RECORD/2026-11-30.sound.WIP.md`.

## Done

- **Sound, first version** (step 1 of `update.md`): the YM2612 through ymfm, the PSG, the
  Z80 program as a coroutine with its own clock (`z80_delay`, waits, interrupt), the 68000
  holding the Z80 off while it writes the YM2612, `stall_cycles` for busy waits with VINT
  masked, state files v3, SDL audio with rate control, WAV from the null host, `--wav` on
  the runners and the oracle, `REFEMU_WAV`, `tools/refemu/sndcmp.py`, `tests/test_sound.c`.
- The Sonic 1 client has its Z80 programs in C (start-up code, DAC driver): drums and the
  "SEGA" voice play; its title music correlates 0.87-0.93 with Genesis Plus GX and BlastEm
  (they agree with each other at 0.945).

## Next, in order

1. **Sound checks automated**: a script that runs the sound test ROM and a few full runs on
   nativemd and both cores and applies `sndcmp.py` thresholds (levels within the cores'
   range, pitch to 0.1 Hz, spectrogram r >= 0.85); the client's check.sh calls it. More test
   ROMs: FM envelopes and LFO, timers, PSG periods 0/1 and the noise rates, DAC through the
   Z80 (needs the Z80 in the oracle, or a Z80-only check on the engine).
2. **Z80 in the oracle's full runs** (the Z80 C on the engine's coroutine, the oracle's
   68000 timing): DAC in oracle WAVs; BUSREQ / reset behaviour per the reference cores
   (the grant does not show while in reset: confirm on hardware).
3. **Mod layer** (design), as before: widescreen first, art replacement, `FixBugs`.
4. Then: renderer (rest of mode 5), hardware-fact test ROMs (+ MiSTer).

```mermaid
gantt
    title nativemd plan (update, 2026-11-30, sound done)
    dateFormat YYYY-MM-DD
    section Done
    Sound: chips, Z80 coroutine, host audio  :done, d1, 2026-11-30, 1d
    section Sound
    Sound checks automated, test ROMs        :s1, 2026-12-01, 3d
    Z80 in the oracle's full runs            :s2, after s1, 3d
    section Mods
    Mod layer design, widescreen prototype   :m1, after s2, 5d
    section Engine
    Renderer: rest of mode 5, test ROMs      :e1, after m1, 7d
    Hardware-fact test ROMs (+ MiSTer)       :e2, after e1, 10d
```
