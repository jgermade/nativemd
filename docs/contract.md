# nativemd contract (draft 0.1)

This is the contract between **game C code** (a decompilation of a Mega Drive game's 68000
and Z80 programs) and the **engine** (a native implementation of the rest of the console).
The headers in `include/nativemd/` are the normative form; this document explains them.

Status: **draft**. Contract 0.x may change. Contract 1.0 will be frozen, and every later 1.x
release stays backward compatible (old game C keeps building and behaving the same).

## 1. Fidelity promise

nativemd promises **behaviour-exact, not cycle-exact** execution:

- The sequence of data accesses the game makes to the bus, and their effects on hardware
  state (RAM, VRAM, CRAM, VSRAM, VDP registers, I/O, sound chip registers), is the same as
  on the original hardware for the same inputs.
- Instruction timing, bus contention, prefetch and DMA duration are **not** modelled.
  Anything in the original program that depends on them must be expressed explicitly in
  the C (see section 5, "Execution model").

## 2. Who provides what

| Game C provides | Engine provides |
|---|---|
| The 68000 program as C (`machine.h`) | Bus and memory map, RAM |
| The Z80 program as C (`z80.h`) | VDP (planes, sprites, DMA, interrupts) |
| A routine table: 68000 address → C function | Z80 RAM, bus arbitration, bank window |
| Optional cartridge chips (`cart.h`) | YM2612, SN76489 PSG |
| | Controllers, saves, frame pacing, host (`host.h`) |

The ROM image is supplied by the user at run time. Neither the engine nor a game's C
repository ships ROMs or game assets.

## 3. 68000 bus policy

- **All** data accesses go through `m68k_rd8/16/32` and `m68k_wr8/16/32`. Game C never keeps
  pointers into machine memory.
- Addresses are 24-bit; the top 8 bits are ignored.
- **16-bit accesses** are the native bus width. 8-bit accesses are separate bus cycles.
- **32-bit accesses** are two 16-bit accesses, high word first. `MOVE.L` to `-(An)` writes the
  low word first: use `m68k_wr32_predec`. *(Checked against reference emulators for (An),
  (An)+, -(An), d16(An), abs.l, immediate and register sources: test ROM `movel`; to
  confirm on hardware.)*
- **Address errors**: a 16/32-bit access at an odd address is a fatal error. A game that
  deliberately relies on address-error exceptions must handle that case by hand in its C.
- **Prefetch** is not modelled. Self-modifying code that depends on prefetch must be
  rewritten by hand.
- **Instructions with special bus behaviour**:
  - `CLR` reads before it writes: `m68k_clr8/16/32`. (Musashi omits this read; the oracle
    adds it.)
  - `TAS` performs a locked read-modify-write; on the Mega Drive the write-back does not
    reach memory. `m68k_tas` performs only the read. *(Checked against reference emulators,
    value and flags: test ROM `tas`; to confirm on hardware.)*
  - Other read-modify-write instructions to memory (`ADDQ`, `SUBQ`, `OR`, `AND`, `EOR`,
    `NOT`, `NEG`, `BSET`, ...): a read followed by a write, `M68K_RMW8/16/32`.
- **Reads with side effects** (VDP data and control ports, controller ports, Z80 bus
  status) are real reads: the C must make exactly the reads the original makes, in order,
  including reads whose value is discarded.
- **Unmapped addresses, Z80 space without BUSREQ**: fatal errors. The engine never
  silently ignores an access the game should not make.
- **Writes to ROM that no cartridge chip claims** (no mapper, SRAM or bank register at that
  address): no effect, as on hardware without a mapper *(checked against reference
  emulators for byte, word and long writes: test ROM `romwrite`; to confirm on hardware)*. They are
  real accesses: traced like any other, so the C must make exactly the ROM writes the
  original makes (address, value, order). They are not silent: the engine counts them per
  address with the origin of the first one (`nmd_rom_write_sites`, `nmd_rom_writes_report`)
  and the tools report them at the end of a run. `nmd_config.rom_writes =
  NMD_ROM_WRITES_FATAL` (strict mode, `--rom-writes fatal` on the tools) makes them fatal,
  with the origin and the registers, for chasing corrupt pointers. A chip that claims the
  address receives the write as before.
- Byte writes to VDP ports put the byte on both halves of the 16-bit bus.
- Word accesses to 8-bit devices (Z80 space, I/O) perform one device access: a read returns
  the byte on both halves (Z80 space: the even byte; I/O: the odd register), a write to Z80
  space stores the high byte. *(Checked against reference emulators: test ROM `busword`;
  to confirm on hardware.)*

## 4. Registers and routines by address

- `M68K` holds `D0-D7`, `A0-A7` and `SR`. Most C keeps values in C locals; registers are used
  at the boundary of routines the original calls with arguments in registers, through
  `abi_` wrappers that read arguments from `M68K` and write results back.
- Every address reachable indirectly (exception vectors, jump tables, pointers in data) has
  an entry in the game's routine table (`nmd_game.routines`). `call_routine(addr)` and
  `jump_routine(addr)` dispatch through it. An address with no entry where the ROM has only
  a jump (`jmp (xxx).l`, `jmp (xxx).w`, `bra`: an assembler's jump islands) stands for the
  routine at its end.
- **A missing address is a fatal error, never a silent fallback.** The only exception is
  explicit: a harness may register a missing-routine handler
  (`nmd_set_missing_routine_handler`), which is how hybrid execution runs routines that
  have no C yet as original code. The engine itself never emulates a CPU.
- The reset vector's PC must be in the table; so must the handler of every interrupt the
  game enables.

## 5. Execution model

- One host thread, deterministic.
- The game's reset routine runs in a coroutine. It runs until a **wait point**:
  `wait_vblank()` or `wait_until(cond, user)`.
- At a wait point the engine runs the rest of the frame:
  1. Active display: the line loop; the HINT handler runs on the lines where the HINT
     counter (register 10) expires, if enabled and not masked.
  2. VBlank: the VINT handler runs if enabled and not masked by `M68K.sr`.
  3. Chips' per-frame hooks, host presentation, controller sampling.
  4. The game resumes, inside VBlank.
- Interrupts are taken **only at wait points**. Interrupt handlers run with `M68K` saved and
  restored around them and the interrupt mask raised, like the 68000's exception entry
  and `RTE`.
- Busy-wait loops on state changed by interrupts or hardware (a flag cleared by VINT, VDP
  status polling) must be written as `wait_until`/`wait_vblank`. Their repeated reads are
  collapsed in traces (`docs/trace-format.md`, "Poll reads"). A loop that polls a
  register the engine resolves immediately (e.g. the Z80 BUSREQ grant) may stay a loop.
- Writes made by main code take effect immediately on engine state, but rendering of the
  whole frame happens at the wait point. Mid-frame effects must come from HINT handlers.
- **Lag frames are outside the contract** (decided 2026-11-24). When the original's main
  code runs past a VBlank (long work, or work with interrupts masked), the hardware takes
  VINT in the middle of it or as soon as the mask is lowered, and games run "lag frame"
  logic (slowdown). The engine has no elapsed time inside main code, so on nativemd the C
  never lags: like the Enhanced level, it does not slow down. The oracle marks lag frames
  (`# lag` in traces) so full-run comparisons can tell them from bugs. Full-run checks of C
  are made against hybrid runs, which share the engine's timing. (Possible future option:
  a per-routine cost model to reproduce slowdown.)
- Behaviour that depends on how long main code takes is outside the contract. Example: an
  interrupt that becomes pending while interrupts are masked during init, and fires when
  `SR` is lowered. A decompilation must reproduce the original's observable result by hand
  where that matters.
- **Line waits** (decided 2026-12-02): main code that waits for something inside the frame
  (Sonic 2's two-player sprites wait for the HINT in the middle of the screen) uses
  `wait_line()` / `wait_line_until(cond, user)`: the active display then runs line by line,
  the game resumed after each line (its HINT, if any, taken), until it waits for the frame
  or the display ends (a line wait still pending goes on into the next frame's lines). Such
  frames run in the order above even with early display. The oracle's hybrid mode declares
  such a loop with `--line-wait START:END` (each pass yields a line).
- **Early display** (an option for play, decided 2026-12-01): a frame can instead run the
  game's code, then VBlank, then the active display. The game's code and VINTs alternate
  as above; only the active display (and its HINTs) moves after VINT, so the picture shows
  what VBlank just sent to the VDP, one frame sooner. Verification uses the order above.
- **Busy waits with interrupts masked** are the exception (decided 2026-11-30): a routine
  that spins with VINT masked (a delay loop inside an interrupt handler) freezes the whole
  game on hardware while the Z80 and the sound go on, and what is heard depends on it.
  The C declares the loop's cycles with `stall_cycles(cycles)` (fatal with the mask below
  6); cycles / cycles per frame, rounded to the nearest, frames then pass with no game code and no
  interrupts, the display, Z80 and sound running. The oracle's hybrid mode does the same
  for an original interrupt handler that runs a whole frame or longer, so runs with and
  without the C stay frame for frame alike (rounding, not truncating: the handler's count
  includes a little work besides the loop; Sonic 1's PAL "SEGA" wait is 107.998 frames in
  C and 108.006 as a whole handler).

### VDP timing

- DMA (68000 → VDP, fill, copy) completes immediately.
- The FIFO always reads empty; the DMA-busy bit always reads 0.
- The VBlank status bit reads 1 during VBlank (from the end of active display until the
  game resumes into the next frame's active display) and while the display is disabled.
- The H/V counter is coarse: it reflects only the scheduler phase.
- The HBlank status bit reads 1 while an HINT handler runs (the HINT is taken as its line's
  HBlank starts) and 0 elsewhere (2026-12-02, for Sonic 2's two-player HINT, which waits for
  it before changing the VDP's registers mid-screen).

## 6. Z80 and sound

The Z80 program is C against `z80.h`, listed in the game's Z80 routine table
(`nmd_game.z80_routines`: the entry at `0000`, and `0038` if it enables interrupts). The
68000 must hold BUSREQ to touch Z80 space. The Z80's `8000-FFFF` window maps to the 68000
bus through the serial bank register.

- **Scheduling.** The Z80 runs in its own coroutine, once per frame, after the 68000's frame
  and VINT, from where its clock stands to the end of the frame. It starts at `0000` when
  the 68000 releases its reset, and starts over after any reset. It does not run in a frame
  that ends with the 68000 holding its bus or its reset. A game with no routine for `0000`
  has a silent, idle Z80.
- **Time.** Z80 code takes no time except what it declares: `z80_delay(cycles)` (the
  original's instruction cycles where timing is heard: a sample loop's period),
  `z80_wait_until` (polling, time passing), `z80_wait_vblank` (to the next frame's start,
  where the interrupt is taken first if IFF1 is set in IM 1). The interrupt line is held for
  a scanline (228 cycles): a program that has it disabled when it is raised (a sample's two
  writes) takes it once it enables it, if it does so in that time. The 68000's writes to Z80
  RAM are seen by the Z80 as made at the start of the frame.
- **Restored states.** A state holds the Z80's RAM and the chips, not its registers or its
  place: the program starts over at `0000`, where `z80_restored()` tells it from a reset (a
  driver that keeps its tracks in RAM goes on with them).
- **The original program as the reference.** `nmd-hybrid --z80-original` and `nmd-oracle
  --z80-original` interpret the program the 68000 left in Z80 RAM (`harness/z80interp.c`),
  through the same calls as the C, every instruction with its cycles: the two runs' chip
  writes can be compared, with their times (`--trace FILE --trace-z80-chips`). A run that starts from a
  state adds `--z80-reset`, for both programs to start from a reset (the original knows no
  other start). A frame's end leaves the interpreted program between any two instructions, and
  the 68000's frame then runs with no Z80 time: a 68000 loop that waits for a flag the program
  lowers a moment later never ends (Sonic 1's `zDAC_Status`). Its C can lower it with no time in
  between; the original is compared alone, from a script that writes its RAM.
- **The chips.** YM2612 (ymfm's synthesis) and SN76489 PSG. Writes reach them in time order:
  the 68000's at the start of the frame, one YM sample (1008 master clocks) apart in program
  order (no elapsed time of its own, but a key off and a key on still reach the chip as two
  events); the Z80's at its clock. The Z80 stops while the 68000 holds BUSREQ (its time
  stands still through those stretches of the frame), so its writes never fall among the
  68000's YM2612 writes, made holding the bus (they share the chip's address latch).
  Status reads give the timer flags (timers run on the chip's clock); the busy flag reads 0.
- **Output.** The chips run at master / 1008 (53 267 Hz NTSC, 52 781 Hz PAL); FM and PSG are
  mixed (a full FM sine is about 3.1 times a full PSG square, between the reference
  emulators' ratios), DC-blocked (the console's output capacitors), resampled to the host's
  rate and given to `host.push_audio` once per frame.
- **Busy waits with interrupts masked** (`stall_cycles`, section 5) are the one place where
  the 68000's time is kept: frames pass with the game frozen and the Z80 and the sound
  running (Sonic 1 plays its "SEGA" voice that way).

Sound verification compares the ordered sequence of writes to the YM2612 and PSG (register
and value). Samples are compared with the reference emulators on test ROMs and full runs
(levels, pitch, spectrograms; `docs/harness.md`, "Sound checks"), with tolerances: the
synthesis cores differ.

## 7. Cartridge

`nmd_game` describes the game; the header of the user's ROM is parsed into
`nmd_cart_info`. Cartridge hardware (battery SRAM, mappers such as the SSF2 one, later
Sega CD / 32X) plugs in through `nmd_chip`: an address range on the 68000 bus with
read/write callbacks and reset/frame hooks.

## 8. Decisions still open

- Exact order of the two halves of `MOVE.L` per addressing mode, and of `MOVEM`.
- `TAS` write-back and word access to 8-bit devices: confirm on the oracle.
- Whether Z80 space is accessible while the Z80 is held in reset without BUSREQ. Seen on
  the reference emulators (2026-11-30): with the Z80 in reset, BUSREQ's grant does not
  show (bit 0 keeps reading 1); the engine grants at once. Games release the reset before
  waiting for the grant; a test ROM should settle it on hardware.
- `wait_line(n)` for raster effects in main code.
- ~~Project license~~: MIT (decided 2026-11-24). The engine must not include code from
  GPL/AGPL references or from Genesis Plus GX (non-commercial licence).
