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
| Wide picture | `nmd_config.width` > 320 (336-480, multiple of 16): the 320-pixel view in the middle, (width - 320) / 2 more on each side: planes scrolled as the view (H40 planes are 512 px wide: at 480 a game that keeps a 16-pixel strip drawn ahead on each side fills them whole), sprites where their 9-bit X reaches (X 128 - side .. 447 + side; past 448 px, X's bit 9 counts too, for 512-527; with X = 0 still the mask), the per-line limits the VDP's (20 sprites, 320 dots; sprites wholly in the sides not counted, off-picture ones counted: games use off-screen sprites to fill a line), the window plane in the view only; the host's window for the new aspect | 320 / 256 from the VDP's H40 / H32 |
| Sprite limits | per-line sprite and dot limits raised (no flicker) | the VDP's 20 / 320 (H40) |
| Ends blanked | `nmd_wide_blank(left, right)`: the wide picture's first / last pixels black (past a level's ends) | 0, 0 |
| Art packs (A) | the renderer draws tiles keyed by their pattern (+ palette line) with a replacement image (true colour, alpha) or an alpha: `nmd_pack_*`, `--pack DIR` | none |
| Art overrides (B) | tiles / palettes replaced as they are written to VRAM / CRAM, keyed by content, within the console's limits (planned) | none |
| Input read early | (game mod below; the engine needs nothing) | |

The wide picture changes nothing in VRAM, VDP registers or timing: only the renderer reads
more of the planes than the VDP would. A game that never asks for more width is unaffected.

Centred, not extended to the right (decided 2026-12-01, after a first version that extended
to the right): the game's camera, level limits and collision need no change at all (the
player stays centred), and sprites need no wrap-around trick (to the right only, X past 383
would not fit 9 bits). What the game must do for it is draw the planes and keep / show
objects over the wider view.

## Game-level mods (Sonic 1)

| Mod | Hooks (where in the client) | Notes |
|---|---|---|
| `widescreen` | tile streaming: LoadTilesAsYouMove / DrawChunks draw the columns of the wider view (camera - side - 16 .. camera + 320 + side + 16); objects: ObjPosLoad's load window and `out_of_range` widened by the side, BuildSprites' X culling (the side on each edge); the HUD moved left by the side (its sprites are screen-fixed); screens drawn for 320 (title, special stage, ending, continue, level select): left as they are (the sides show what the planes hold) or blanked | no camera change; ~70 places mention 320 / 160 / the culling window (23 files): each reviewed, few need a hook |
| `fixbugs` | the disassembly's `FixBugs` branches, one switch each or grouped (sound, collision, debug mode, art) | the C already notes every FixBugs = 0 choice |
| `input-early` | VBlank's ReadJoypads moved to when WaitForVBlank returns (the start of the frame's code): one frame less input lag | moved, not added; demos read recorded input: off in demo mode |
| `art` | replacement art / palettes through the engine's overrides | |

## Game-level mods (Sonic 2)

All off in the checks' tools. `s2-play` (and the app) starts with the ones the user chose: `width=auto`,
`two-player`, `shield=4`, `walls`, `waterfalls=filled`, `bushes`, `springs`, `input-early`, `fixbugs`, and with soft
edges, compact statistics and fullscreen (`nmd_play_set_defaults`). `--mod NAME=off` or the menu turns one off.

| Mod | Hooks (where in the client) | Notes |
|---|---|---|
| `input-early` | V-INT's ReadJoypads moved to when WaitForVint returns | as Sonic 1's; check: `sonic2/scripts/input_early.sh` |
| `widescreen` | the planes' strips and first rows (`draw.c`, `levelsetup.c`, `titlecardart.c`), BuildSprites' culling and the water's surface (`sprites.c`), the rings' window, the HUD, the players' sides (LevelBound); width, blanking and the redraw when it changes: `mods.c`, before V-INT's end | `--width 336-480`, `--mod width=auto`, `wide-ends=black`, `wide-hud=view`. No camera or object loading change. The title reaches the sides, and the logo with its streaks and Sonic (`nmd_wide_extend`); menus, special stage and ending between black ones. Two players: both views (`sprites2p.c`, `hud.c`), a level's ends always filled; at 320 with `two-player=sides`. What waits until it is on screen starts sooner. Checks: `sonic2/scripts/widescreen.sh`, `two_player.sh` |
| `shield`, `waterfalls`, `bushes` | `seethrough.c` (the art pack's entries, set at V-INT); BuildSprites for the shield (`sprites.c`) | `--mod shield=1-4`: the outer ring and the pulsing core, which the game shows in turns, both every frame at an alpha (soft, normal, strong, smooth pulse: half steps between its five bands). `--mod waterfalls`, `waterfalls=filled`: Emerald Hill's (sprites) and Aquatic Ruin's (plane A). `--mod bushes`: Emerald Hill's and Hill Top's round bushes (plane A), their 2x2 checkerboard drawn instead as a see-through cloud of tufts (true colour, from the palette, made again when it changes). Two players: no shield mod. Check: `sonic2/scripts/see_through.sh` |
| `walls` | BuildSprites tells the player's and the shield's sprites (`sprites.c`); the engine's `nmd_set_sprites_behind` | behind a wall that covers the player but for a few lines, his shoes and the shield's edge came out on the wall's other side. Cut there, column by column; not by thin or narrow fronts (grass, flowers, posts), nor once he is 6 lines past it. One player. Check: `see_through.sh` |
| `springs` | `seethrough.c` | the caps of the up, sideways and diagonal springs (red, yellow) in smooth shades, as Sonic 1's; not Oil Ocean's green ones. Check: `see_through.sh` |
| `sonic-sprites` | `sonic_sprites.c`; LoadSonicDynPLC (`anim.c`), ProcessDMAQueue (`dma.c`), BuildSprites (`sprites.c`, `sprites2p.c`) | Sonic 1 Definitive's Sonic, from the player's own image (`--mod sonic-sprites-file=PATH`), as Sonic 1's mod; the hack's tiles go over the game's in VRAM once V-INT's DMAs are done. Sonic 2's own frames where the hack has no pose (lying down, the tumble, hanging by the hands, Super Sonic). Check: `sonic2/scripts/sonic_sprites.sh` |
| `fixbugs` | `bgscroll.c` (SwScrl_EHZ) | the original's own errors; so far one: Emerald Hill's scroll covers 222 of the 224 lines, the last two showed other blocks. As Knuckles in Sonic 2 fixes it; it writes the scroll buffer. Check: `widescreen.sh` compares the 224 lines with it |
| `two-player` | `mods.c` (at V-INT; the engine's `nmd_set_interlace`) | `--mod two-player`: the interlaced two-player screens with their 448 lines at once, not one field; `two-player=sides`: in a level, the two views side by side at their own proportions (320 x 216 each); `two-player=off`: one field. Check: `sonic2/scripts/two_player.sh` |

## Checks

- check.sh unchanged (mods off): the guarantee that the verified path is untouched.
- `scripts/mods.sh` (new): per mod, native runs through the places it touches (every zone,
  the special stage, menus) with the mod on; no fatal error; two runs identical; screenshots
  at fixed frames into `work/s1/mods/` for review.
- The list of hooks (`grep MOD(`) is part of the review of a mod.

## Widescreen first: steps

1. Engine (done 2026-12-01): `nmd_config.width`, centred; renderer, framebuffer stride,
   host window, `--width` on play and hybrid runs; `test_render`'s wide case.
2. Client (first version done 2026-12-01): `--width` > 320 turns `widescreen` on
   (`mods.c`); tile streaming over the wide view (draw.c: strips and rows widened, the
   level-start rows begin the side to the left; whole 512-pixel rows untouched, they
   already cover the plane); BuildSprites' culling widened; the HUD to the wide left edge;
   screen-coordinate objects (title cards, menus) kept to the 320 view as the VDP kept
   them. Object load / delete windows needed nothing (they reach 128 / 192 pixels past
   the view already).
3. Every zone, the special stage and the screens drawn for 320: `scripts/mods.sh` (the
   client's) runs the title and demos, GHZ, every act through the level select and the
   special stage at 400 px: all finish, all deterministic; screenshots reviewed. Menus and
   the special stage keep their 320 picture in the middle (the sides show the planes).
4. The level's ends (done 2026-12-01): the camera stops at the level's limits, so there
   the sides show past the level, where neither plane holds anything meant to be seen (the
   background's layout has nothing left of X 0 either). The engine's `nmd_wide_blank(left,
   right)` blacks out that part of each side (clamped to the side, never the 320 view, not
   machine state); the client sets it at every VBlank from the camera and the level's widest
   limits (a boss arena that closes the limits keeps its sides), and moves the HUD to the
   left edge of what is shown. Tile strips no longer read left of the layout's X 0.
5. The special stage's sides (done 2026-12-01): SS_ShowLayout's culling widened by the
   side. Its block matrix (16 x 16 blocks of 24 px, around the
   centre) reaches 192 px each way: with the mod a grid of 24 x 24 is drawn instead, enough
   for 480 px at any angle; the matrix in RAM is left as is. Past the console's 80 sprites
   the blocks furthest to the sides are left out. The results screen and the other screens drawn for 320 keep their picture in the
   middle.
6. The HUD option (done 2026-12-01): `--mod wide-hud=view` keeps the HUD where the console
   had it (default `edge`: the left edge of what is shown). Play and hybrid runs accept
   `--mod NAME[=VALUE]` and leave it to the game.
7. Next: `fixbugs` (below).

## fixbugs: the disassembly's own fixes, checked against its own build

`--mod fixbugs` turns on, in the C, every branch the disassembly (s1disasm) keeps behind
`FixBugs = 1`: ~320 places in the game, its objects, the sound driver and a few data
tables (the C reads the original ROM: a data fix is a hook on what the C reads). Each hook
is the FixBugs code next to the original, `MOD(fixbugs)`; `FIX(fixed, original)` for a
value.

Unlike widescreen, this mod has an original to compare with: the disassembly built with
FixBugs = 1 (the client's build_rom.sh builds it as `s1fix.bin`). The client's
`scripts/fixbugs.sh` runs that ROM as original code (`--no-c`) and the C with
`--mod fixbugs` on the original ROM (`--native`) with the same input, and compares the
pictures frame by frame, and the sound (byte for byte: the engine makes the same samples
from the same writes). Runs from the title (its demos) and the level select (every act,
the special stage): states captured on the original ROM hold its addresses, so none start
from a state. The disassembly's fixes are reproduced as they are, oddities included (e.g.
Pow_Delete's `bmi .return`, ChkPartiallyVisible comparing d1 with 224).
Unused objects (the unused switch $1D, the sideways stomper $45) have none of the hooks.

## input-early: the pad read when the frame's code starts (done 2026-12-01)

The engine samples the pad between frames; Sonic 1 reads it in VBlank, at the end of the
frame before the code that acts on it. With `--mod input-early` the client defers VBlank's
ReadJoypads to the moment WaitForVBlank returns: the same read, in the same order with
respect to the game's own writes to the pad bytes (the level start clears them, so a button
still held reads as newly pressed), keeping the registers the interrupt would have saved
(Level_DelayLoop counts in d1: a first version clobbered it), but of a pad one frame newer.
Hence an equality, the mod's check (the client's `scripts/input_early.sh`): a run with the
mod and its input one frame later gives, frame by frame, the pictures of the run without
the mod. Latency (the client's `input_latency.sh`, from the sample to the picture): 3
frames in the contract's order, 2 with early display, 1 with early display and the mod.
Off in demos (recorded input).

## Art packs: kind A, at render time (2026-12-01)

Decided with the user: both kinds of art override, A first. A tile's art reaches VRAM
decompressed (Sonic 1: Nemesis, Kosinski, by the game's code), so a pack is keyed by what
the renderer sees, the tile's pattern (its 32 bytes) and optionally its palette line, not by
a ROM address.

- Engine (`src/pack.c`, `nativemd.h`): `nmd_pack_alpha(pattern, line, alpha)` (the tile's
  own colours, blended; `nmd_pack_alphas`: one alpha per colour index, e.g. highlights
  opaque), `nmd_pack_hblend(pattern, line, on)` (where the tile is, empty pixels included,
  and nothing opaque of another tile in front (a translucent sprite does not count), the finished picture blended 1-2-1 across
  columns: what composite video did to 1-pixel dithered stripes, e.g. a waterfall's water
  every other column with the background between), `nmd_pack_image(pattern, line, argb[64])` (an 8x8 true-colour
  replacement with alpha, flipped as the tile), `nmd_pack_clear`. A cache of the 2048 VRAM
  tiles re-resolves a tile when its 32 bytes change (no VRAM write path involved). The
  renderer: with no entry, the VDP's composition unchanged (same pictures, checked by
  frame hashes); with entries, pixels carry an alpha and a colour and are blended in the
  VDP's priority order over the layers below and the backdrop. The VDP keeps only the first
  sprite's pixel; with a pack, the first sprite pixel behind a translucent one is kept too,
  so a see-through sprite shows the sprite behind it. Not machine state.
- Harness: `--pack DIR` (hybrid and play) reads `DIR/pack.txt` (`harness/pack_load.c`):
  `alpha PATTERN LINE ALPHA`, `alphas PATTERN LINE A0 .. A15`, `pattern PATTERN LINE REPL`,
  `hblend PATTERN LINE` and
  `image PATTERN LINE FILE X Y [ALPHA]` (PNG via stb_image).
- `test_render`: alpha over the backdrop / plane B / a sprite, a palette line's entry, an
  image (its alpha 0 hides the tile's pixel; flips), a sprite behind a translucent one,
  clearing.
- First use: Sonic 1's `transparency` mod (the client): the shield and the invincibility
  stars drawn every frame, at an alpha, instead of flickering.
- Next: 2x / 4x images; a tool listing the tiles of a frame with their patterns (to write
  packs); kind B.

## Options: mods changed while playing (2026-12-01)

The user asked for a pause menu with the video options and the mods. A game declares its
options in `nmd_game.options` (`nmd_option`, cart.h: name, label, value labels, get / set,
a note); the engine only carries them. `nmd_set_width` / `nmd_set_early_display` change
those settings between frames.

- Desktop host (`host/sdl`): Esc (a controller's Back) opens the menu, on any screen (Start only
  where the game allows it, `menu_allowed`); the game holds, the
  picture dimmed behind. Video: window size, fullscreen, VSync, frame delay, early display,
  statistics (the HUD, also Caps Lock); Game: the game's options; Continue, Quit. Up /
  Down, Left / Right (Enter / A: next value), Esc / B / Back closes; buttons held when it
  closes reach the game only after a release. The mouse too (a hand over what can be
  clicked): the item under it is selected; a
  click is Enter on it, or its arrow, or a key of the bottom line; the right button goes back, the
  wheel steps; a slot's question is answered with its keys only. A new picture width keeps the window's scale.
- Headless runs: `--set NAME=VALUE@N` sets an option after frame N, as the menu would
  (hybrid tools), for checks and screenshots of changes while playing.
- Sonic 1 (client `mods.c`): widescreen 320 / 352 / 384 / 400 / 416 (the planes drawn
  again at the next VBlank in a level: the strips only draw what scrolls in), its HUD
  place, transparency off / soft / normal / strong, input latency (early read), fix bugs.
  Mods off, the hooks cost nothing: check.sh unchanged.
- Width: the engine rounds to a multiple of 16, so the `--width 424` used before was 416;
  the option offers 416. Options saved between runs: docs/harness.md, "Playing" (2026-12-02).
- Sections (the user's layout): an option's `section` names its heading; "Graphics" joins
  the host's video settings (Sonic 1: widescreen and its HUD), the rest follow under their
  own ("Mods"). The transparencies are separate options (shield, invincibility stars,
  waterfalls, the distant waterfall), which needed hblend per layer: the same kind of
  dithering in plane A (foreground waterfalls) and plane B (the distant one).
- The menu's bar (asked by the user): Enter on an option leaves it alone in a bar at the
  bottom, the picture uncovered; Left / Right change it and the picture is drawn again from
  the VDP's state (`nmd_render_again`; an HINT's mid-screen changes are not redone), Up /
  Down step through the options, Enter returns to the whole menu, Esc to the game; Esc
  reopens the menu as it was left.
- Widescreen's level ends (the user): by default the sides past a level's start / end now
  show the level again (the client reads layout X past the ends a chunk, 256 px, back
  inside: the first / last chunk repeated) instead of nmd_wide_blank's black, which stays
  as the option "Level ends: black".
- Widescreen "auto" (the user): the host sets `nmd_set_fit_width` every frame, the width that
  fills its window (224 lines scaled to the window's height, a multiple of 16, 320 below
  336, up to 416), and does not resize the window for a width that follows it; Sonic 1's
  "auto" applies it at each VBlank when it changes (planes redrawn in levels).
- `nmd_pack_select_flip(flip)`: entries registered next are for one flip (H / V as drawn); the
  exact flip wins over any. For sprites whose mirrored halves share tiles but should look
  different (Sonic 1's shield shine sweeping across). The tile cache is now invalidated by a
  generation counter (no clearing: entries can change every few frames).


## Savestates: 5 slots in the pause menu (2026-12-02)

Designed with the user (RECORD/2026-12-01.mods.completed.md, final entry). A slot holds the
machine state at a frame's end, the game's code suspended at its wait point. The C's call
stack is not machine state, so a game says where it can be resumed: `nmd_game.resume`
(`nmd_resume`, cart.h) fills the routine that goes on from that wait (in the original, the
instruction after it; it must be in the game's routine table), the registers it starts
with, and `then` / `then_a7`, where the game goes on when that routine returns (its
caller's code, e.g. the main game loop); or returns a message for the player ("only while
playing a level"). `nmd_savestate_save` / `nmd_savestate_load` (between frames): a load
applies the state and the game's coroutine starts again at the resume point when the next
frame runs (before the first frame: the game starts there instead of at reset).

- What a load does not keep: the Z80 program restarts at 0000 (as with any state applied),
  the YM2612's envelopes and held keys (rebuilt from its registers): a note held across
  the save is cut, the next ones play. Pictures after a load are the run's own (Sonic 1:
  2000 frames identical, natively and hybrid; only the DAC's last value differs).
- Hybrid play: the game's wait point must be C (no original code suspended under it on the
  oracle CPU). The resume entry may be original code (2026-12-03, for Sonic 2, whose level
  loop has no C yet): the missing-routine handler runs it as the game's main routine, with
  no return address pushed, so when it returns it pops what the saved stack holds (the
  caller's return, e.g. into the main game loop) and `then` goes on from there. The engine
  marks that call (`nmd_take_main_start`) instead of the hybrid guessing "the first run of
  the entry". Tests: hello_asm_savestate_* (the hello ROM with no C at all).
- Desktop host: "Savestates" first in the menu, Save state / Load state on slot 1-5 (Left /
  Right; the value shows when the slot was saved, or "empty"), Enter acts; a load returns
  to the game; the outcome (or a refusal) is shown under the menu. F5 / F9 save to / load
  from the current slot while playing (a message on the picture for 2 s). Files next to
  the ROM: `ROM-without-extension.N.nmsv`.
- Tests: test_savestate (hello: save, run, load, run: the same state and picture; a fresh
  machine loading before its first frame; refusals), hello_savestate_* through the hybrid
  runner. Sonic 1: check.sh's savestate section.

## Another game's Sonic: Sonic 1 Definitive's sprites (client mod, 2026-12-02)

Asked by the user, in the Sonic 1 client (`sonic_sprites.c`): Sonic drawn with the sprites
of the hack Sonic 1 Definitive (SHC 2021), read at run time from the player's own image
(`--mod sonic-sprites=FILE`), never shipped. Sonic 1's logic stays: its animations choose
its 88 frames, each drawn as the hack's frame of the same pose (a table from the two
games' animation scripts). Engine-wise nothing new: the client swaps the tiles it copies
into Sonic's buffer and the pieces BuildSprites reads (from its own data, off the bus),
and optionally Sonic's palette. A general pattern for "another game's character": art
and mappings read from a file the player owns, mapped onto the original frame numbers.

A second source, a TOEI-style sprite sheet, was added on 2026-12-02 and removed on
2026-12-03 at the owner's request; `make up` fetches only the Definitive's image (never part
of either repository).
