# Mod layer (design, 2026-12-01)

Options that change what a game does or shows, applied over the verified C without
weakening the verification. Draft; the first one to build is widescreen.

## Principles

1. **The verified path is the default and stays bit-exact.** Every mod is off unless asked
   for. With every mod off, the game's C behaves exactly as now: check.sh (suites, hybrid
   with / without C, native runs, sound) runs with mods off and must keep passing unchanged.
2. **A mod is a named switch read at a few marked places.** Game C reads
   `mod_on(MOD_x)` (client) or the engine reads `nmd_config.mods` (engine-level ones) at
   hook points. With the switch off, the hook takes the original path: the original code is
   not edited into another shape, the alternative is added beside it. Hooks are marked
   (`/* MOD(widescreen) */`), so they can be listed and reviewed.
3. **Mods-off cost is nil.** A hook is a branch on a flag; no state changes, no extra bus
   access, no different trace when off. The check proves it: traces with mods off equal the
   verified ones.
4. **Mods-on is checked for robustness, not equality.** There is no original to compare
   with. Each mod gets native runs with the mod on through the places it touches (no fatal
   error, no unmapped access, deterministic: two runs give identical traces), and
   screenshots for a person to look at.
5. **Engine mods are game-agnostic; game mods live with the game.** The engine offers
   capabilities (a wider picture, more sprites per line, art overrides); the game decides
   how to use them (camera, object ranges, HUD).
6. **Selected at start, shown in the HUD.** `--mod NAME[,NAME...]` (and a `mods.txt` next to
   the ROM, later); the HUD lists the active mods. No mod changes save data's meaning.

## Engine-level capabilities

| Capability | What the engine does | Off |
|---|---|---|
| Wide picture | `nmd_config.width` > 320 (up to 424, multiple of 8): the renderer draws planes, window and sprites over the wider line; plane wrap as on hardware (H40 planes are 512 px wide: up to 496 visible with no repeat); sprite X range widened (screen X = sprite X - 128, up to width); the HUD / host scale for the new aspect | 320 / 256 from the VDP's H40 / H32 |
| Sprite limits | per-line sprite and dot limits raised (no flicker) | the VDP's 20 / 320 (H40) |
| Art overrides | tiles / palettes replaced at DMA / VRAM-write time from files keyed by source address (ROM offset) | none |
| Input read early | (game mod below; the engine needs nothing) | |

The wide picture changes nothing in VRAM, VDP registers or timing: only the renderer reads
more of the planes than the VDP would. A game that never asks for more width is unaffected.

## Game-level mods (Sonic 1)

| Mod | Hooks (where in the client) | Notes |
|---|---|---|
| `widescreen` | camera: Sonic centred at width / 2 instead of 160 (ScrollHoriz), level limits (right edge - width); tile streaming: LoadTilesAsYouMove / DrawChunks draw columns up to camera + width + 16; objects: ObjPosLoad's load window and `out_of_range` (128 + 320 + 192 -> 128 + width + 192), BuildSprites' X culling; screens drawn for 320 (title, special stage, ending, continue, level select): centred with borders, or widened where the art allows; HUD stays at the left | ~70 places use 320 / 160 / the culling window (23 files): each one reviewed, most need the hook, some (menus) only centring |
| `fixbugs` | the disassembly's `FixBugs` branches, one switch each or grouped (sound, collision, debug mode, art) | the C already notes every FixBugs = 0 choice |
| `input-early` | ReadJoypads also at the start of the main loop's frame (before the game's logic): one frame less input lag | demos read recorded input: off in demo mode |
| `art` | replacement art / palettes through the engine's overrides | |

## Checks

- check.sh unchanged (mods off): the guarantee that the verified path is untouched.
- `scripts/mods.sh` (new): per mod, native runs through the places it touches (every zone,
  the special stage, menus) with the mod on; no fatal error; two runs identical; screenshots
  at fixed frames into `work/s1/mods/` for review.
- The list of hooks (`grep MOD(`) is part of the review of a mod.

## Widescreen first: steps

1. Engine: `nmd_config.width`; renderer over the wider line (planes, window, sprites, the
   sprite limits as a separate switch); framebuffer wider; host window aspect; tests
   (`test_render`: a wide picture of known planes and sprites).
2. Client: the mod switches (`mods.c`, `--mod` in s1-play / s1-hybrid), the camera and tile
   streaming in levels (GHZ first), object load / delete windows, BuildSprites culling.
3. Every zone, then the special stage and the screens drawn for 320.
4. `scripts/mods.sh`; screenshots; record.
