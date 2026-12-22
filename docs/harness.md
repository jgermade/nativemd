# Verification harness

The harness decides whether a routine's C is correct. A model or a person may propose
the C; **the harness decides**.

The oracle is the original ROM running on an instrumented emulator. A routine's C is
accepted when, from the same starting state, it makes the same data accesses to the bus,
in the same order, and leaves the same declared output registers and memory.

## Pipeline

```mermaid
flowchart LR
    ROM[User's ROM] --> O[Oracle emulator<br/>bus hook, no fetches]
    O -->|breakpoint at routine entry| S[State files<br/>.nmds]
    S --> O2[Oracle: run routine<br/>until sentinel return]
    S --> C[Candidate: load state,<br/>call abi_ wrapper]
    O2 --> T1[expected trace + final state]
    C --> T2[actual trace + final state]
    T1 --> D{nmd-tracediff<br/>+ register/RAM diff}
    T2 --> D
```

1. **Capture**: on the oracle, break at the entry of a routine and save the machine state
   (registers, RAM, VRAM, CRAM, VSRAM, VDP registers, Z80 RAM) as a state file. Collect
   many real states per routine by playing; then fuzz inside valid ranges.
2. **Run the oracle**: load the state, push a sentinel return address, run until it is
   reached. Record the trace and the final state.
3. **Run the candidate**: `nmd_state_load`, call the routine's `abi_` wrapper with tracing
   on, then save the final state.
4. **Compare**: traces with `nmd-tracediff`; declared output registers; RAM/VRAM/CRAM/VSRAM.
5. **Side-effect reads** (VDP ports, controllers): the oracle's read values are recorded and
   replayed to the candidate in order. *(Replay mode: to do.)*
6. **Incremental migration**: routines without C still run on the oracle, so the hybrid
   game always works. A routine joins the C build only with its suite green. Start with
   leaf routines.
7. **Z80 / audio**: compare the ordered writes to the YM2612 and PSG (traces); the sound
   itself with the reference emulators ("Sound checks").
8. **Whole game**: scripted input, per-frame dumps of VRAM/CRAM/VSRAM/RAM and image hashes.

## State files (`.nmds`, version 3)

Big-endian. The layout is documented at the top of `src/state.c`. Besides CPU registers,
RAM, VRAM, CRAM, VSRAM, VDP registers and Z80 RAM (version 1), version 2 stores the
latches a routine can depend on: VDP command/address/pending flags/HINT counter, I/O
data and control registers and pad state, Z80 bus request/reset/bank, YM2612 address and
registers, last PSG write; version 3 the PSG's registers. Older files still load (latches
at reset values, the PSG silent). Applying a state rebuilds the YM2612 and the PSG from
the registers (envelope phases and counters are not state) and restarts the Z80 program.

In C: `nmd_state_capture` / `nmd_state_apply` (machine ↔ `nmd_state_image`),
`nmd_state_write` / `nmd_state_read` (image ↔ file), `nmd_state_save` / `nmd_state_load`.

Delta files (`NMDD`): a state given as the bytes that differ from a plain base file (whose
absolute path it stores; layout at the top of `src/state.c`). `nmd_state_read` (and so
every tool and `nmd_state_load`) reads both kinds; `nmd_state_write_delta` writes one,
`nmd-statefuzz --delta` writes its outputs that way. A fuzzed state is then a few hundred
bytes instead of ~140 KB: games derive hundreds of thousands of states for their suites.
The base must stay in place while its deltas are used.

Savestate files (`NMSV`, the players' slots; layout at the top of `src/state.c`): a version 3
state file behind a header with where the game resumes (`nmd_resume`: entry, then, then's
A7), the game's name and a hash of the ROM image; `nmd_savestate_load` refuses another
game's or another ROM's. Headless: `--savestate-out N:FILE` / `--savestate-in N:FILE` (the
hybrid tools; 0: before the first frame) save or load at the end of frame N, as the play
host's menu does.

## Oracle: `nmd-oracle`

Musashi (MIT, `third_party/musashi`) runs the ROM's original 68000 code; the **nativemd
hardware model** sits behind it. The oracle therefore checks the CPU side: real 68000
semantics against the hand-written C, on identical hardware. The hardware model is
validated separately (own test ROMs, other emulators, MiSTer cores).

- **Frames mode** (`--frames N`): reset, then NTSC line timing (262 lines × 3420 master
  clocks, 68000 at /7). The VDP raises HINT per line and VINT at the end of active display;
  the HBlank status bit reads 1 while an HINT handler runs, as on the engine (contract,
  "VDP timing"; so does an `--irq` suite call of the HINT vector's handler, on both sides);
  the run stops right after the `RTE` of the N-th VINT handler, the point where the engine's
  `nmd_run_frames(N)` stops. `--state S --pc ADDR` resumes instead of resetting: the
  registers and the machine come from S and the CPU starts at ADDR. A state saved at the
  end of a frames run (`--state-out`) has no PC; there the main code of a game in sync
  waits in its idle loop, so ADDR is that loop (`--idle`'s start). Used to start a run
  from a patched level state (Sonic 1: `teleport.py`). `--state` without `--pc` in this
  mode is an error.
- **Routine mode** (`--state S --call ADDR [--irq]`): load a state, push a sentinel return
  address (or an exception frame for an interrupt handler) and run until it returns. With
  `--irq` the suite runs the C as the engine takes an interrupt: `M68K` is saved before the
  handler and restored after it (the oracle side restores through its `RTE`), so a handler
  is compared on what it leaves in memory and devices, not in registers. A run stops with
  an error after `--max-cycles N` cycles (default 10 000 000), for routines that never
  return; routines with long busy waits (Sonic 1's "SEGA" PCM in VBlank) need more.
- **Trace filters**: instruction fetches (Musashi's immediate reads) are not traced;
  PC-relative reads are. The vector fetch of an interrupt and accesses to the stack range
  (default: the 1 KB below the initial SSP, `--stack`) are dropped, because the C does not
  reproduce exception frames, `JSR`/`RTS` traffic or register saves.
  `nmd-hybrid` applies the same window to the C's own accesses (`nmd_trace_set_c_stack`:
  `[A7 - 4, initial SSP)`, A7 from `M68K`), so original code and C that write over the
  stack in use (Sonic 1's boot clears all of RAM) give the same trace. The hybrid handler
  runs the reset routine without a sentinel return address (it never returns), A7 at the
  initial SSP as on hardware.
- **Idle loop** (`--idle LABEL`): repeated identical reads inside the declared polling
  loop are collapsed, matching the collapsing of `wait_until` reads on the C side.
- **Corrections to Musashi**: `CLR` to memory performs its read cycle (Musashi omits it;
  the 68000 does it). `TAS` does not write back (Mega Drive bus).
- `--coverage FILE` lists executed instruction addresses, for `nmd-disasm --coverage`.
  `nmd-hybrid` has it too: the instructions that ran as original code, so what a run still
  needs without C (a routine another one's C calls by address included).
- **ROM writes** that no mapper claims (contract section 3) have no effect and are traced;
  at the end of a run the oracle, `nmd-hybrid` and the suites print how many there were,
  per address, with the origin of the first one: the 68000 PC when original code made it,
  the innermost C routine when C did. `--rom-writes fatal` (all three tools) makes them
  fatal instead, with the origin and the registers.
- `--capture ADDR` (repeatable, by label or address) saves a state file every time the PC
  reaches ADDR, up to `--capture-max` per address, into `--capture-dir`. This is how real
  input states for a routine are collected while the game runs.

The oracle is also a library (`harness/oracle/oracle.h`), used by the CLI, the suite runner
and hybrid execution.

## Suites

`harness/suite.h`: a game's test binary calls `nmd_suite_main(argc, argv, &game)`. For each
state file it runs the routine on the oracle and the C on the engine **in the same
process**, then compares the traces and the final states (RAM, VRAM, CRAM, VSRAM, VDP
registers, Z80 RAM, latches; the stack range is skipped; `--regs` adds output registers).
`--keep DIR` writes both traces of a failing state. A state where either side wrote to ROM
prints `ignored ROM writes: oracle N, C M`; the end of the run lists the addresses per side
(with the state of the first write). Being in the traces, a ROM write only one side makes
fails the state at its exact position. `--replay` feeds the oracle's device
reads to the C (below). Fatal errors on either side fail that state and the suite goes on.
`--coverage FILE` writes the instruction addresses the oracle executed over all the states
(the original routine and everything it calls), in the format of `nmd-oracle --coverage`:
instructions of the routine that no state reaches are paths the suite does not check.
`--states FILE` reads more states from a file, one path per line: a big suite's arguments do
not fit in a command line on macOS (1 MB).

The hello suites cover `VInt` and `HInt` (interrupt handlers, `--irq`) and `ReadPad` (a
register ABI: result in `d0`). A deliberately wrong C (`HELLO_BUG`) must make the suite
fail; that test guards against a harness that always passes.

## Fuzzing

Captured states show what a routine really receives while playing, but often only a few
distinct inputs (Sonic 1's `CalcSine` saw 2 angles of 256 in 1500 frames). `nmd-statefuzz`
derives states from a captured one: `--sweep FIELD=LO-HI` (exhaustive), `--rand FIELD=LO-HI`
(uniform, reproducible with `--seed`), `--value FIELD=V`. FIELD is a register part
(`d0.b`, `d1.w`, `a0.l`), a RAM location (`FFF636.l`) or RAM relative to an address register
(`(a0+12).w`: a field of the object `a0` points to, after `a0` itself is generated), or Z80
RAM (`z1B88.b`, 0000-1FFF: a sound driver's mailbox); only that part changes. Ranges take a step (`0-7E:2` for even values, `D800-EFC0:40` for object
slots).

Random states are not enough on their own: on Sonic 1's `CalcAngle` a deliberate bug at
the `-$8000` edge passed 2000 random states and failed hand-picked edge cases (zeros, equal
magnitudes, sign boundaries). Suites should combine captured, swept, random and edge states.

## Side-effect read replay

`nmd_replay_open(trace)`: while active, every read the C makes from a device
(`$A00000-$DFFFFF`) must match the next device read of the recorded trace in size and
address; the device is still read for its side effects, and the recorded value is
returned. Out-of-order or extra reads are fatal; fewer reads fail the suite. With the
oracle on the engine's own hardware the values are the same anyway; replay matters when
the recording comes from another emulator or real hardware.

## Hybrid execution

`oracle_install_hybrid()` registers the oracle as the engine's missing-routine handler
(`nmd_set_missing_routine_handler`). Then:

- **C → ASM**: the reset routine, an interrupt handler or a `call_routine` target without C
  runs as original code on Musashi, with registers synced from `M68K`, until it returns
  (`RTS`, or `RTE` for interrupts) to a sentinel.
- **ASM → C**: when that code reaches an address that has C, the C runs instead with
  registers synced to `M68K`, and returns as by `RTS`.
- **Idle loop**: the declared ASM idle loop yields to the engine (`wait_vblank`) on its
  second pass, so the engine's frame loop and interrupts run as with C.
- Musashi is not re-entrant; each nested run saves and restores its context.

- **From a saved state** (`nmd-hybrid --state S --pc ADDR`, `nmd_set_entry`): the machine
  and the registers come from S and the game's main routine starts at ADDR instead of the
  reset vector, as C if ADDR has C (also under `--native`), else as original code without a
  sentinel. ADDR must be a point the game can be entered from with those registers:
  typically its main loop, with A7 set to that loop's stack, or a point inside a routine,
  whose return goes on at the address on that stack: a state saved at the end of a frames
  run is inside the idle loop, so its address works too (under `--native` the loop, and
  what it returns to, must have C). Used to compare
  runs in parts of a game no pad script from power-on reaches (Sonic 1: the Final Zone).

So a game can start with no C at all and gain C one routine at a time; the hello tests run
with only `HInt` in C, and with `HInt` + `ReadPad` (called by `BSR` from ASM `VInt`), and
must match the full-oracle trace and state.

Screenshots: `--screenshot N:FILE.png` (repeatable) on `nmd-hybrid` and every game runner
built on `nmd_hybrid_main` writes the picture at the end of frame N (1-based, as `--frames`
counts) as a PNG (`harness/png.c`: no dependencies, uncompressed). The picture comes from
the engine's renderer (`src/render.c`, milestone 4), drawn line by line before each line's
HINT. Without `--screenshot` the tools run with `no_render` (headless, as fast as before);
the suites and `nmd-oracle` always do. A run with C and the same run without C give
identical pictures when their traces match.

Musashi does not model the 68000's bus-cycle details beyond this (prefetch, exact
`MOVE.L` half order, `MOVEM` order). Those stay "to verify" in the contract and need other
references (hardware, FX68K).

`--native` (nmd-hybrid, the game's hybrid and play tools): no oracle. The engine runs the
game alone and an address without C is a fatal error, as in a finished port; a run that
gets through shows that every routine it reached has C.

## Playing

`nmd_play_main()` (`harness/play.c`) is the hybrid runner with the desktop host
(`host/sdl`, SDL2): a window with the renderer's picture, keyboard and game controllers as
pad 1, frames paced at 59.92 Hz or 49.70 Hz by `--region jp|us|eu` (Japan and America at
60 Hz, Europe at 50 Hz; `us` by default; the region also sets the version register).
VSync is on by default (`--no-vsync`, key V with the HUD on): with the display within 1.5 % of the game's
rate it paces the game, otherwise the clock does and VSync only avoids tearing. The frame
rate reached is in the window title, with the most the machine could run (emulation and
drawing time per frame, waits excluded; also printed at exit). With Caps Lock on, a HUD
drawn at the window's resolution over the picture (Inter, antialiased with stb_truetype;
both in `third_party/`, the font embedded at build time) shows both, the region and rate, VSync,
the display's refresh, pause / fast forward. Built only when CMake
finds SDL2.
`nmd-play ROM --idle START:END` plays a ROM with no C at all; a game's own runner passes its
routine table and idle loop (the Sonic 1 client's `s1-play`). Keys: arrows, A / S / D =
A / B / C, Z / X / C = X / Y / Z (games see them once `io.c` has the 6-button protocol),
Enter = Start, Alt+Enter (Cmd+Enter on macOS) = fullscreen, P = pause, Tab (held) = fast
forward, Caps Lock = HUD, V = VSync and F = frame delay (both only with the HUD on, which
shows them with their state at the bottom of the window), M = mute, Esc = the menu.
In a two-player game (`nmd_game.two_players`) the keyboard is shared, by the keys' places: player 1 R / D / F / G (up, left, down,
right), Q / A / Z = A / B / C, W / S / X = X / Y / Z, 1 = Start; player 2 the arrows, J / K / L, U / I / O,
Enter = Start; P, H and F are then not the player's own keys. Two controllers: the first is player 1's.

Frame delay (on by default; F, or `NMD_FRAME_DELAY=0` at start): with VSync pacing the game,
the host waits after each refresh for most of the period, then reads the pad and computes
the next frame (~1 ms) just before the next refresh, so a press shows up to a period
sooner. The wait is the period less the costliest of the last 60 frames (x1.5) and a
margin that grows by 1 ms at each missed refresh (a frame shown twice) and shrinks slowly
without. The HUD shows the wait and the missed refreshes; they are printed at exit.

Sound goes to an SDL audio queue (48 kHz; the device's buffer: 256 samples). The engine
makes a frame's sound at once, so the queue holds that and a margin: it aims at 20 ms to
start with (`NMD_AUDIO_MS` sets another start) and 5 ms more at each gap, up to 60, so each
machine settles at the lowest depth it keeps; each frame's samples are stretched or squeezed by at most 0.5 % toward that depth,
so the video pacing and the sound card's clock never drift apart audibly; a queue that ran
dry restarts with that much silence, one far too deep skips a frame's samples. Nothing is
queued while paused or fast-forwarding. The HUD (Caps Lock) shows the queue's depth (now
and its lowest over the last half second) and the gaps so far (dry / dropped); the window
title counts gaps, and they are printed at exit.

Input latency: `--frame-hashes FILE` (nmd-hybrid) writes a hash of each frame's picture;
two runs from one state, one with a press at frame F, give the first frame the press shows
in (the Sonic 1 client's `scripts/input_latency.sh`). Sonic 1: 3 frames, at every phase
(the pad is read in VBlank, Sonic moves in the next frame, his sprite reaches the VDP in the
VBlank after: as on the console). In the desktop host the pad is sampled right after a frame
is presented and the next frame is computed and drawn at once, so a press is on screen 2
frames (33 ms) after it is sampled, plus on average half a frame before the sampling, plus
VSync's and the display's own delay.

Early display (`nmd_config.early_display`; the default of `nmd_play_main`, `--late-display`
turns it off; `--early-display` on nmd-hybrid): each frame runs the game's code, then VBlank,
then the active display, so the picture shows what the VBlank just sent to the VDP (the
console shows it in the next scanout): 2 frames instead of 3 for Sonic 1 (17 ms less). The
game's code and VINTs alternate exactly as in the contract's order: Sonic 1's RAM after
10 000 frames of title and demos, and 3 000 in LZ (water: HINTs), is identical in both
orders; each picture is the contract's next one, except where the game's code writes the VDP
directly (LZ's animated art, 3.5 % of LZ's frames), which shows in the same frame as before.
Verification keeps the contract's order (traces differ: the HINTs come after VINT).

- **Options kept between runs**: `ROM-without-extension.options` next to the ROM, read at
  start and written at exit: the game's options by value label (`option.NAME=LABEL`) and
  the window's settings (`host.scale`, `fullscreen`, `vsync`, `frame-delay`, `statistics`,
  `slot`, `early-display`). The command line wins: an option named by `--mod NAME[=...]`
  (or `--width`) and `--scale`, `--fullscreen`, `--no-vsync`, `--late-display` keep what
  they say. A saved value the game refuses in a run (e.g. a mod that needs a file not given
  this time) is written back unchanged.

## Sound checks

`--wav FILE` on `nmd-hybrid` (and a game's runner) and on `nmd-oracle` writes the sound as a
16-bit stereo WAV file (48 kHz) through the null host. The oracle's full runs time the
68000's writes by its cycles; the engine spaces them as the contract says. `refemu` writes a
reference core's sound with `REFEMU_WAV=FILE` in the environment (MAGIC `-` skips the RAM
check: `refemu CORE ROM FRAMES /dev/null -`).

`tools/refemu/sndcmp.py` (Python with numpy) measures and compares WAV files: `levels`
(RMS per window), `pitch`, `bands` (energy per octave band, two files), `compare` (aligns
two files on their envelopes and gives the correlation of their log spectrograms; with a
threshold, exit status 1 below it), `rom-check` (a test ROM's segments against reference
machines, with thresholds; exit status 1 if one fails).

`rom-check`'s checks, per segment (times are the same in every file):

| Check | Passes when |
|---|---|
| `l` level | the RMS, relative to the machine's own level on a normalising segment (`--norm`: the machines' overall gains differ by 1.5x), is within the references' range widened by 15 % either way; where the references are silent, below 50 |
| `p` pitch | the strongest frequency is within 0.1 Hz of every reference's |
| `h` pitch by harmonics | the same for the median of the 2nd to 5th harmonics, each over its number: a tone whose fundamental wavers (periodic noise: BlastEm's moved 0.16 Hz between builds, its harmonics 0.01) |
| `s` spectral shape | the energy in sixth-octave bands from 100 Hz to 8 kHz, overall level removed, is within 3 dB RMS of the nearest reference (or within the references' own distance, if larger: periodic noise aliases differently at each output rate) |
| `e` envelope | the RMS every 10 ms correlates >= 0.95 with every reference's, aligned by up to 0.1 s |

Thresholds were set from the references against each other and checked by mutation: a PSG
1.7x too loud fails four level checks, a wrong noise tap fails the noise's shape (6 dB off),
the 68000 and the Z80 sharing the YM2612's latch fails the full-run check below.

What is compared (the client's check.sh runs both, ~10 s):

- **Test ROM** (`test-roms/sound`, with the client's test ROMs; `test-roms/sound.sh`):
  silence, an FM sine, a PSG tone, PSG white noise, a DAC square, an FM timbre (algorithm 4,
  feedback), an FM envelope, a PSG chord at three attenuations, PSG periodic noise. On
  2026-11-30 every check passes: pitch identical to 0.01 Hz, shapes within 0.3-0.5 dB of
  Genesis Plus GX, envelope r 0.999-1.000, levels inside the cores' range.
- **Full runs**: log spectrograms (20 ms hops, 128 bands up to 8 kHz) aligned on their
  envelopes; the correlation of the aligned spectrograms. Sonic 1's title music (8 s):
  0.87 against either core (threshold 0.82), which agree with each other at 0.945. Only
  that stretch compares: the hardware's lag frames (outside the contract) put the title
  screen ~3 s later and the attract demos at other times still. The oracle's full runs,
  which keep the hardware's timing, stay aligned with the cores (offset 0.18 s) all along,
  so the drift is the contract's timing, not the sound.
- **Oracle full runs with the Z80** (`nmd_oracle_main(argc, argv, game)`: the original 68000
  code, the game's Z80 program on the engine's coroutine; the Sonic 1 client's `s1-oracle`):
  the 68000's writes at their cycle times, the DAC from the Z80, the same timing as the
  hardware. Sonic 1's title, "SEGA" voice and four demos (46 s) correlate 0.935 with Genesis
  Plus GX and 0.908 with BlastEm (threshold 0.88); the cores agree at 0.955; without the Z80,
  0.79. This found the Z80 waiting, in the oracle, for the 68000's last YM2612 write of the
  frame (in VBlank, ~85 % into the frame): the DAC held one value for 14 ms at a time
  (strong sub-40 Hz content). The Z80 now stops only while the 68000 holds BUSREQ.

## Reference emulators

The oracle and the C share nativemd's hardware model, so a mistake in that model would pass
every suite. The contract's hardware facts are therefore checked separately, with small test
ROMs (sources kept with the game clients, outside this repository) run on nativemd and on
reference emulators:

- `tools/refemu/fetch_cores.sh` fetches Genesis Plus GX and BlastEm (libretro cores, at
  pinned commits) into `work/refemu` and builds them with `refemu`, a minimal libretro
  runner (ours): it runs a ROM for N frames with no input and dumps the 68000 RAM (and,
  with `REFEMU_WAV`, its sound). No emulator code is part of nativemd.
- `tools/refemu/run.sh TEST_ROMS_DIR` builds the test ROMs, runs each on `nmd-oracle` and
  on both cores, and compares the result blocks (`tools/refemu/results.py`): every check
  must give the contract's expected value on every machine.
- A test ROM writes its checks (observed and expected words) at $FF0000 and turns the
  background green when they all match the contract, red otherwise, so the same ROM can be
  run on a MiSTer or a console. Emulators are a second reference, not ground truth:
  hardware runs settle what the emulators disagree on.
- Each test includes a control where it matters (the opposite order of a `MOVE.L`, a byte
  that must differ), so a test that cannot tell the cases apart fails instead of passing.

## Tools

| Tool | Purpose |
|---|---|
| `nmd-oracle` | run original code, emit trace / state / coverage |
| `nmd-tracediff` | compare traces |
| `nmd-statediff` | compare state files (RAM ranges can be ignored; registers on request) |
| `nmd-disasm` | 68000 disassembler (Musashi's); symbols; coverage-guided code/data split |

## The hello example

`tests/hello` has the three levels of one program: `hello.s` (68000 source, encoded by
`tools/mkhello.c`, checked by disassembly against `hello.lst`), `hello_game.c` (the C) and
the ROM image. CTest checks that the oracle running the ROM and the engine running the C
produce the same trace (342 accesses over 10 frames) and the same final state, and that a
single routine (`VInt`) gives the same trace from the same captured state.

## Status

| Piece | State |
|---|---|
| Trace format, writer, parser, `nmd-tracediff` | done |
| State files, `nmd-statediff` | done (v1) |
| Oracle on Musashi: frames and routine modes, filters | done |
| End-to-end check on `hello` (ASM vs C) | done |
| Disassembler with coverage | done (first version) |
| State files v2 (latches) | done |
| State capture at breakpoints while the ROM runs | done |
| Per-routine suite runner (in-process) | done |
| Side-effect read replay | done |
| Hybrid execution, both directions, idle loop | done |
| Fuzzing captured states within valid ranges (`nmd-statefuzz`) | done |
| Scripted input for captures in hybrid runs | to do |
| Z80 in the oracle | done: full runs run a game's Z80 program (`nmd_oracle_main(game)`) |
| Sound: YM2612, PSG, Z80 coroutine, host audio, WAV | done (first version) |
| Sound checks against the reference emulators | `sndcmp.py`, run by hand (test ROM, full runs) |
