# nativemd — plan update: savestates, packs, ready for Sonic 2 (2026-12-08)

Follows `ROADMAP/2026-12-07/update-mods.md`. History: `RECORD/2026-12-01.mods.completed.md`,
`RECORD/2026-11-30.sound.completed.md`. Design: `docs/mods.md`.

## Done since the last plan

- The mod layer: wide picture (auto fit), the pause menu with the games' options, art packs
  (kind A) with the features Sonic 1's mods needed (alphas by colour, patterns, variants,
  flips, hblend, column signals, streaks); the VDP's sprite limits kept in a wide view.

## Next, in order (new session, new branch)

1. **Savestates**: 5 slots in the pause menu (design in the mods record's final entry):
   `nmd_game` resume callback (entry and continuation PC), engine slot save / load
   restarting the game coroutine, menu items, files next to the ROM; tests (save, run,
   load: the same frames after as from the save).
2. **Options saved between runs** (per game, next to the ROM or in the user's config).
3. **Sonic 2 readiness** (with the client's plan): the Z80's full SMPS driver as a Z80
   program in C (the biggest piece), interlace mode 2 (two-player split screen) in the
   renderer, HINT-heavy screens (water, special stage) checked.
4. Later: art overrides kind B (VRAM time), 2x / 4x pack images, a tile listing tool.

```mermaid
gantt
    title nativemd (savestates, Sonic 2 readiness, 2026-12-08)
    dateFormat YYYY-MM-DD
    section Done
    Mod layer, pause menu, art packs A          :done, d1, 2026-12-07, 1d
    section Next
    Savestates (5 slots)                        :a1, 2026-12-08, 2d
    Options saved between runs                  :a2, after a1, 1d
    Sonic 2: Z80 SMPS driver support            :a3, after a2, 5d
    Sonic 2: interlace (2P), HINT screens       :a4, after a3, 3d
    Art overrides B, pack tools                 :a5, after a4, 3d
```
