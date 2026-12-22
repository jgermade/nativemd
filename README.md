# nativemd

A reusable **native Mega Drive / Genesis engine**: not an emulator, but a native
implementation of the console that the C of game decompilations links against. The game
provides its 68000 and Z80 programs as C; the engine provides the bus, VDP, DMA,
interrupts, sound, controllers, saves and frame pacing.

Fidelity: **behaviour-exact, not cycle-exact.** See [docs/contract.md](docs/contract.md).

Status: 0.1.0 (contract 0.1: it may still change). The engine runs games' C with the VDP's picture
(rendering of mode 5, line by line), sound (YM2612 through ymfm, the PSG, the Z80 program
as a coroutine with its own clock) and a desktop host (SDL2: window, pads, audio). The
verification harness has an oracle (Musashi running the original 68000 code on the same
hardware model), per-routine suites, hybrid execution (original code and C mixed in one
run), state fuzzing and per-suite coverage of the original code. A `hello` program's C
matches its 68000 code access for access. Its two clients, decompilations of Sonic 1 and
Sonic 2 kept in a separate private repository, have C for the whole of each game, the sound
drivers included: each routine verified with suites on real, fuzzed and edge states, and whole
runs that match runs of the original code access for access. Their sound is compared with
reference emulators (`docs/harness.md`, "Sound checks"). Current plan:
[ROADMAP/2026-12-22](ROADMAP/2026-12-22/).

Runs on macOS (Apple silicon) and Linux (arm64 and x86-64; gcc or clang).

## Build

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

Or with the Makefile:

```sh
make install          # system dependencies (apt, dnf, pacman, zypper or Homebrew)
make build            # engine, tools, tests into build/
make test             # build, then the tests
make up.sonic1        # local development: play the Sonic 1 client against this checkout (make up)
make up.sonic2        # Sonic 2: the same, with its ROM rebuilt by the client
```

`make up.sonic1 INTERNAL=VERSION` (or `up.sonic2`) picks the client version (the private `nativemd-internal`
repository, cloned into `internal/`): `main` (default), `latest` (the highest `vX.Y.Z` tag),
`vX.Y.Z`, or `same` (the branch this checkout is on). The client is built against this
nativemd tree, not its own submodule, so engine changes show at once; local changes in
`internal/` are kept (it is then not switched). `UP_ARGS="--scale 4 --fullscreen"` passes
options to the game. Needs access to the private repository and SDL2.

## Layout

- `include/nativemd/` — the contract headers game C is written against.
- `src/` — the engine.
- `harness/` — verification: the oracle (`nmd-oracle`, original code on Musashi + the
  engine's hardware), per-routine suites, side-effect replay, hybrid execution.
- `tools/` — `nmd-disasm` (68000 disassembler), `nmd-tracediff`, `nmd-statediff`,
  `mkhello` (test ROM generator).
- `tests/` — unit tests and `hello` (68000 source, C, generated ROM, golden files).
- `docs/` — contract, trace format, verification harness.
- `third_party/musashi/` — Musashi 68000 core (MIT), used only by the oracle and tools.
- `third_party/ymfm/` — ymfm (BSD-3-Clause): the YM2612's synthesis, part of the engine.
  Clients link a little C++ (their CMake project may enable only C).
- [`ROADMAP/`](ROADMAP/) — the plan by date. [`RECORD/`](RECORD/) — project memory.
- [`AGENTS.md`](AGENTS.md) — rules for agents and humans.

No ROMs or game assets are distributed: every user supplies their own dump.

License: MIT (see [LICENSE](LICENSE)); third-party code keeps its own license.
