# nativemd — plan update: Sonic 2 (2026-12-09)

Follows `ROADMAP/2026-12-08/update-savestates-sonic2.md`. History:
`RECORD/2026-12-02.savestates.completed.md`, `RECORD/2026-12-02.sonic2-engine.WIP.md`.
Client plan: nativemd-internal `ROADMAP/2026-12-10/sonic2-plan.md`.

## Done since the last plan

- Savestates (5 slots, F5 / F9, `nmd_resume`), options and window settings kept between
  runs, `make up.sonic1` / `make up.sonic2`.
- Sonic 2 readiness, first part: line waits (`wait_line`, the oracle's `--line-wait`), the
  HBlank status bit in HINT handlers, interlace mode 2 (even field). Sonic 2's original
  code now runs on the engine through its attract loop, every zone and the special stage.

## Next, in order

1. **Z80 programs of a full sound driver**: whatever Sonic 2's SMPS Z80 driver in C needs
   from the engine (its timing against VINT, bank reads of the ROM for DAC samples, the
   YM2612 timer flags it may poll), found as the client writes it; sound comparisons with
   the reference emulators for Sonic 2.
2. **Interlace**: the odd field too (alternating fields, or both drawn into 448 lines for
   a host that shows them); the window plane in interlace mode 2 checked.
3. **Savestates and the YM2612**: held keys (key-on state per channel) kept across a load.
4. Later (from the previous plan): art overrides kind B, 2x / 4x pack images, a tile
   listing tool.

```mermaid
gantt
    title nativemd (Sonic 2, 2026-12-09)
    dateFormat YYYY-MM-DD
    section Done
    Savestates, options saved, make up.GAME      :done, d1, 2026-12-08, 1d
    Line waits, HBlank status, interlace mode 2  :done, d2, 2026-12-09, 1d
    section Next
    Z80 full sound driver support (with the client) :a1, 2026-12-10, 5d
    Interlace odd field                           :a2, after a1, 2d
    YM key-on state in savestates                 :a3, after a2, 1d
    Art overrides B, pack tools                   :a4, after a3, 3d
```
