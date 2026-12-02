# Third-party files

ymfm is part of the engine (the YM2612's synthesis). stb_truetype and Inter are used only by
the optional desktop host (`host/sdl`), for the HUD's text; stb_image by the harness, to read
art packs' PNG files (`harness/pack_load.c`).

| Path | What | Licence | Source |
|---|---|---|---|
| `ymfm/src/` (`ymfm.h`, `ymfm_fm.*`, `ymfm_opn.*`, `ymfm_ssg.*`, `ymfm_adpcm.*`; unmodified) | ymfm, Yamaha FM synthesis (the `ym2612` class) | BSD-3-Clause (`ymfm/LICENSE`) | github.com/aaronsgiles/ymfm, commit 81aec25ccbb98f4873a255f7551ac4dadac59b4a |
| `stb/stb_truetype.h` | TrueType rasteriser, v1.26 | public domain or MIT (in the file) | github.com/nothings/stb, commit f58f558c120e9b32c217290b80bad1a0729fbb2c |
| `stb/stb_image.h` | image loader, v2.30 (PNG only is compiled) | public domain or MIT (in the file) | github.com/nothings/stb, commit f58f558c120e9b32c217290b80bad1a0729fbb2c, SHA-256 594c2fe35d49488b4382dbfaec8f98366defca819d916ac95becf3e75f4200b3 |
| `inter/Inter-Medium.ttf` | Inter 4.1, Medium (unmodified) | SIL Open Font License 1.1 (`inter/LICENSE.txt`) | github.com/rsms/inter, release v4.1 (`extras/ttf/`), SHA-256 97ad806f526e41546d46365bb3a393145f75b7b1568913db74549ad8b8dba872 |

The font is embedded into the executables at build time (`cmake/embed.cmake`).
