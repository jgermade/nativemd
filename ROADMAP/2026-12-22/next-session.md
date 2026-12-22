# Engine plan (2026-12-22)

Follows `ROADMAP/2026-12-11/next-session.md`. The work goes on in a new session, on a new branch, on
a Mac mini M4 (arm64).

## Done since the last plan

- The pause menu's look, merged (PRs 14 and 15).
- The Z80: a program can run as the original, interpreted, as a reference for its C
  (`--z80-original`), and the traces have its writes to the sound chips with their times
  (`RECORD/2026-12-22.z80-reference`, `z80-chips-trace`).
- The engine alone (`--native`) follows an address that only holds a jump, and goes on from an entry
  inside a routine (`jumps-and-entries`); `nmd-hybrid --coverage` (`hybrid-coverage`).
- `make up.sonic2` plays the client's C, with sound.

## Next, in order

1. **Merge the work branch** (`claude/zen-ritchie-ef3mu9`, before nativemd-internal's).
2. **arm64 and macOS**: `make test` there (48 tests; every one of today's runs was on x86-64 Linux).
   To look at: the coroutines (`src/coro_ucontext.c`: `ucontext` is deprecated on macOS), the sound's
   filter (`src/sound.c`: floating point, which a compiler may fuse on arm64), and the owner's checks
   on a real display (120 Hz pacing, hidden windows, the menu with a pad).
3. **Tools on macOS**, found by reading them:
   - `tools/install_deps.sh`: brew also needs `bash` (4.3 or later), `coreutils`, `numpy`;
   - `tools/refemu/fetch_cores.sh`: `nproc`, and the cores are `.dylib` there; BlastEm's makefile has
     an arm64 case (its fast CPU is x86 only);
   - the suites (`harness/suite.c`): a file with the list of states, as a big suite's arguments pass macOS's 1 MB.
4. **For the client's builder** (when its owner starts it): a coroutine back end for Windows (fibers);
   the desktop host in a macOS `.app` with SDL2 inside; options and savestates in the user's folder;
   a player that says when it runs original code for an address without C.
5. **Interlace mode 2, odd field** (two players), still from the last plan.

```mermaid
gantt
    title Engine plan (2026-12-22)
    dateFormat YYYY-MM-DD
    section Done
    Z80 reference, chip traces, jumps, entries  :done, d1, 2026-12-22, 1d
    section Next
    Merge                                       :a1, 2026-12-22, 1d
    arm64 and macOS (tests, display)            :a2, after a1, 1d
    Tools on macOS                              :a3, after a1, 1d
    For the builder (fibers, app, folders)      :a4, after a2, 3d
    Interlace odd field                         :a5, after a4, 2d
```
