#!/usr/bin/env bash
# Local development: play a game of nativemd-hedge (Sonic 1 and 2 as C) built against THIS
# nativemd checkout instead of its own submodule, so engine changes show at once.
#
# Usage: tools/up.sh [GAME] [VERSION]   (make up.GAME GAMES=VERSION; make up = up.sonic1)
#   GAME     sonic1 (default) | sonic2
#   VERSION  auto (default: the branch this nativemd checkout is on when nativemd-hedge has
#            one of that name, else main) | main | latest (highest vX.Y.Z tag) | vX.Y.Z |
#            same (the branch this nativemd checkout is on) | any other branch name of
#            nativemd-hedge; git:VERSION (e.g. git:same): the same, over SSH
# Environment: GAMES_REPO (clone URL), GAMES_DIR (default: ../nativemd-hedge when it is there,
#              else ./hedge, cloned), UP_ARGS (options of the player, e.g. "--windowed --scale 4").
# The clone is yours to edit: with local changes, or commits that are on no remote branch, it is
# not switched or pulled (a warning says so); the ROM is rebuilt from the disassembly only when
# missing. The sprites of Sonic 1 Definitive (a mod of Sonic 1): your own copy of its image, in
# work/s1/s1definitive.bin of the clone.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
GAME=sonic1
case "${1:-}" in sonic1|sonic2) GAME="$1"; shift;; esac
VERSION="${1:-auto}"
REPO="${GAMES_REPO:-https://github.com/jgermade/nativemd-hedge.git}"
case "$VERSION" in
    git:*) VERSION="${VERSION#git:}"; VERSION="${VERSION:-auto}"
           REPO="${GAMES_REPO:-git@github.com:jgermade/nativemd-hedge.git}"; SSH=1;;
esac
HEDGE="$ROOT/../nativemd-hedge"
[ -e "$HEDGE/.git" ] || HEDGE="$ROOT/hedge"
DIR="${GAMES_DIR:-$HEDGE}"
case "$DIR" in /*) ;; *) DIR="$ROOT/$DIR";; esac

# The ref to use. auto: this checkout's branch if nativemd-hedge has it (work on both
# repositories goes on branches of the same name), else main.
if [ "$VERSION" = auto ]; then
    VERSION=main
    B="$(git -C "$ROOT" symbolic-ref --quiet --short HEAD 2>/dev/null || true)"
    if [ -n "$B" ] && [ "$B" != main ] &&
       GIT_TERMINAL_PROMPT=0 git ls-remote --exit-code --heads "$REPO" "$B" > /dev/null 2>&1; then
        VERSION="$B"
    fi
fi
case "$VERSION" in
    same)
        REF="$(git -C "$ROOT" symbolic-ref --quiet --short HEAD)" ||
            { echo "up: GAMES=same, but this nativemd checkout is not on a branch" >&2; exit 2; }
        KIND=branch;;
    main) REF=main; KIND=branch;;
    latest)
        REF="$(git ls-remote --tags --refs "$REPO" 'v*' | sed 's|.*refs/tags/||' |
               { grep -E '^v[0-9]+\.[0-9]+\.[0-9]+$' || true; } | sort -V | tail -1)"
        [ -n "$REF" ] || { echo "up: GAMES=latest, but $REPO has no vX.Y.Z tag yet" >&2; exit 2; }
        KIND=tag;;
    v[0-9]*.[0-9]*.[0-9]*) REF="$VERSION"; KIND=tag;;
    *) REF="$VERSION"; KIND=branch;;               # a branch of nativemd-hedge
esac

# The clone, at that ref (no submodule: this checkout is the engine).
if [ ! -e "$DIR/.git" ]; then
    echo "up: cloning $REPO into $DIR"
    git clone --quiet "$REPO" "$DIR"
fi
# git:VERSION on a clone made over HTTPS: its origin moves to the SSH URL.
if [ -n "${SSH:-}" ] && [ "$(git -C "$DIR" remote get-url origin)" != "$REPO" ]; then
    echo "up: origin of $DIR set to $REPO"
    git -C "$DIR" remote set-url origin "$REPO"
fi
git -C "$DIR" fetch --quiet --tags origin
if [ -n "$(git -C "$DIR" status --porcelain --untracked-files=no)" ]; then
    echo "up: $DIR has local changes: using it as it is (not switched to $KIND $REF)" >&2
elif [ -n "$(git -C "$DIR" log -1 --format=%h HEAD --not --remotes)" ]; then
    echo "up: $DIR has commits that are on no remote branch: using it as it is (not switched to $KIND $REF)" >&2
elif [ "$KIND" = tag ]; then
    git -C "$DIR" rev-parse --quiet --verify "refs/tags/$REF" > /dev/null ||
        { echo "up: no tag $REF in $REPO" >&2; exit 2; }
    git -C "$DIR" checkout --quiet --detach "refs/tags/$REF"
else
    git -C "$DIR" rev-parse --quiet --verify "refs/remotes/origin/$REF" > /dev/null ||
        { echo "up: no branch $REF in $REPO" >&2; exit 2; }
    git -C "$DIR" checkout --quiet -B "$REF" "origin/$REF"
fi
echo "up: nativemd-hedge at $(git -C "$DIR" describe --always --tags --dirty) ($KIND $REF)," \
     "engine from $ROOT"

W="$DIR/work"
n="${GAME#sonic}"
ROM="$W/s$n/s${n}built.bin"
[ -f "$ROM" ] || NATIVEMD_DIR="$ROOT" WORK="$W" "$DIR/$GAME/scripts/build_rom.sh"
cmake -S "$DIR/$GAME" -B "$W/up-$GAME" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNATIVEMD_DIR="$ROOT" > /dev/null
if ! cmake --build "$W/up-$GAME" --target "s$n-play"; then
    grep -q 'nmd_sdl:' <(cmake --build "$W/up-$GAME" --target help) ||
        echo "up: no desktop host: SDL2 not found (make install)" >&2
    exit 2
fi
ARGS=()
DEF="$W/s1/s1definitive.bin"
[ "$GAME" = sonic1 ] && [ -f "$DEF" ] && ARGS=(--mod "sonic-sprites-file=$DEF")
# shellcheck disable=SC2086
exec "$W/up-$GAME/s$n-play" "$ROM" ${ARGS[@]+"${ARGS[@]}"} ${UP_ARGS:-}
