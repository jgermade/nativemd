# nativemd — plan update: the mod layer (2026-12-07)

Follows `ROADMAP/2026-11-30/update-sound.md`. Design: `docs/mods.md`. History:
`RECORD/2026-11-30.sound.WIP.md`, `RECORD/2026-12-01.mods.WIP.md`.

## Done

- Sound, the Z80 in the oracle's full runs, BUSREQ holds, early display and frame delay.
- Mod layer: the wide picture (`nmd_config.width`, centred), `nmd_wide_blank` for the parts
  past a level's ends, `--mod NAME[=VALUE]` passed to the game. Sonic 1's widescreen mod
  (client) uses them; its fixbugs mod needs nothing from the engine.

## Next

1. (Client) fixbugs: the last sound differences; check8 with mods off.
2. Art overrides: tiles / palettes replaced at DMA / VRAM-write time from files keyed by
   source address; `test_render` cases; a Sonic 1 mod using it.
3. Sprite limits raised as an option (no flicker).

```mermaid
gantt
    title nativemd (mods update, 2026-12-07)
    dateFormat YYYY-MM-DD
    section Done
    Wide picture, ends blanked, --mod          :done, d1, 2026-12-06, 1d
    section Next
    Client fixbugs sound, check8               :a1, 2026-12-07, 1d
    Art overrides                              :a2, after a1, 3d
    Sprite limits option                       :a3, after a2, 1d
```
