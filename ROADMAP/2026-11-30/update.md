# nativemd — plan update (2026-11-30)

Supersedes `ROADMAP/2026-11-28/update.md`. History: `RECORD/2026-11-30.hybrid-resume.completed.md`,
`RECORD/2026-11-30.state-deltas.completed.md`. Next record: `RECORD/2026-11-30.sound.WIP.md`.

## Changed

**Sound moves ahead** of the remaining renderer work and the hardware-fact test ROMs: the
Sonic 1 client now has C for every place a player reaches (its sound driver included,
verified register write for register write), and silence is what its players notice most.
After sound: a **mod layer** kept apart from the verified path (design first).

## Done since the last update

- The desktop host (SDL2: window, keyboard / pads, pacing, HUD) and `make up` (#5).
- Delta state files (NMDD) (#6).
- Hybrid and native runs from a saved state: `nmd-hybrid --state S --pc ADDR`
  (`nmd_set_entry`); the client uses it for the Final Zone, the continue screen, the
  ending and GHZ 3's boss.
- `make up INTERNAL=<branch>` and `INTERNAL=git:<version>` (SSH); `make i`.

## Next, in order

1. **Sound** (milestones 5 and 6, reordered for what a game needs first):
   - **YM2612** synthesis: an existing, permissively licensed core (ymfm, BSD-3) behind the
     engine's register latching (`src/z80.c` keeps the writes today); its timers and status
     (the busy flag, read back by drivers).
   - **PSG** (SN76489): tone, noise, attenuation; own code (small).
   - **The Z80**: what Sonic 1 needs is its DAC driver (drum samples, the "SEGA" voice).
     Either a Z80 core (permissive licence) running the game's Z80 program in step with
     the 68000's bus requests, or that driver as C through the engine's chip mechanism;
     decide on what other games would need (a real Z80 core is general).
   - **Host audio**: an SDL audio stream fed per frame (NTSC / PAL rates), resampled; the
     null host writes WAV for tests.
   - **Checks**: register-write traces already match; for samples, compare against reference
     emulators (as `tools/refemu` does for hardware facts) on own test ROMs (FM tones, PSG
     tones and noise, DAC playback), with tolerances where cores differ.
2. **Mod layer** (design): options applied over the verified C without changing it
   (widescreen first: ~400 px fits the 512-px planes; tile streaming, object culling and
   camera limits parameterised in the client), art replacement, fixes (`FixBugs`).
3. Then, as before: renderer, rest of mode 5; hardware-fact test ROMs (+ MiSTer).

```mermaid
gantt
    title nativemd plan (update, 2026-11-30)
    dateFormat YYYY-MM-DD
    section Done
    Desktop host, deltas, runs from a state   :done, d1, 2026-11-28, 3d
    section Sound
    YM2612 (ymfm) + PSG                       :s1, 2026-12-01, 4d
    Z80 (DAC driver)                          :s2, after s1, 3d
    Host audio, WAV, checks                   :s3, after s2, 3d
    section Mods
    Mod layer design, widescreen prototype    :m1, after s3, 5d
    section Engine
    Renderer: rest of mode 5, test ROMs       :e1, after m1, 7d
    Hardware-fact test ROMs (+ MiSTer)        :e2, after e1, 10d
```
