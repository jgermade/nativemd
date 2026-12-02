# Engine plan (2026-12-11)

Follows `ROADMAP/2026-12-10/next-session.md`. Done since: `RECORD/2026-12-02.performance.completed.md`
(performance, pacing, smoothing modes, the new pause menu). The work continues on a new
branch in a new session.

## Next, in order

1. **Merge and try the menu on a real display**: the work branch's last commits (the
   menu's look, pages, the bar) as a PR; the user's checks on macOS (120 Hz pacing, hidden
   windows, the menu with a pad and the keyboard, hold Start, the animations). Fix what
   they find.
2. **Verification pass**: the engine's tests and nativemd-internal's full `check.sh`
   (Sonic 1) after the renderer and host changes (art packs, smoothing, overlay tiles).
3. **Menu follow-ups**: the main page's slots row with the new look checked at other
   window sizes and in fullscreen (scales, wide windows); the status / title at
   non-integer scales; Sonic 2's place, title and counters once it has C.
4. **Z80 contract for Sonic 2's SMPS driver** (with nativemd-internal's plan): banked ROM
   reads, DAC timing, the 68000 ↔ Z80 bus requests as wait points.
5. **Interlace mode 2, odd field** (Sonic 2's two-player).

```mermaid
gantt
    title Engine plan (2026-12-11)
    dateFormat YYYY-MM-DD
    section Done
    Performance, smoothing, the pause menu      :done, d1, 2026-12-02, 1d
    section Next
    Merge, the user's checks on macOS           :a1, 2026-12-11, 1d
    Verification pass (tests, check.sh)         :a2, after a1, 1d
    Menu follow-ups                             :a3, after a1, 2d
    Z80 contract for Sonic 2's driver           :a4, after a2, 4d
    Interlace odd field                         :a5, after a4, 2d
```
