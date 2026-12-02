# Engine plan (2026-12-10)

Follows `ROADMAP/2026-12-09/update-sonic2.md`. Done since: savestates (5 slots, F5 / F9,
menu), options saved between runs, line waits, the HBlank bit in HINT handlers, interlace
mode 2 (even field), smoothing element by element (soft edges, 2x / 3x / 4x), `make up`
per game (`up.sonic1`, `up.sonic2`) fetching the Definitive and TOEI art.
Records: `RECORD/2026-12-02.savestates.completed.md`, `smoothing.completed.md`,
`sonic2-engine.completed.md`, `up-definitive.completed.md`, `up-toei.completed.md`.

## Next, in order

1. **Performance and latency** (reported by the user: max fps ~800-900 → ~400, audio
   latency about doubled):
   - measure on the user's machine with and without smoothing (statistics overlay);
   - soft edges cheaper: edge masks per element, the subpixels only on masked pixels,
     tight loops; 2x-4x the same way;
   - the SDL host's audio queue: shrink back after gaps instead of keeping the grown
     size; an option for the target latency.
2. **xBR-like upscaling** as another smoothing mode (better diagonals than EPX).
3. **Z80 contract for Sonic 2's SMPS driver** (with nativemd-internal's plan): banked ROM
   reads, DAC timing, the 68000 ↔ Z80 bus requests as wait points.
4. **Interlace mode 2, odd field** (Sonic 2's two-player).

```mermaid
gantt
    title Engine plan (2026-12-10)
    dateFormat YYYY-MM-DD
    section Done
    Savestates, options, smoothing, make up per game :done, d1, 2026-12-02, 1d
    section Next
    Measure fps and audio latency                   :a1, 2026-12-10, 1d
    Faster soft edges and 2x-4x                     :a2, after a1, 3d
    Audio queue shrinking, latency option           :a3, after a1, 1d
    xBR-like upscaling                              :a4, after a2, 3d
    Z80 contract for Sonic 2's driver               :a5, after a3, 4d
    Interlace odd field                             :a6, after a5, 2d
```
