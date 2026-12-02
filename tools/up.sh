#!/usr/bin/env bash
# Local development: play a game of the client (nativemd-internal, private) built against
# THIS nativemd checkout instead of its own submodule, so engine changes show at once.
#
# Usage: tools/up.sh [GAME] [VERSION]   (make up.GAME INTERNAL=VERSION; make up = up.sonic1)
#   GAME     sonic1 (default): the Sonic 1 client (s1-play: its C, the rest original code);
#            sonic2: the ROM rebuilt by the client's sonic2/scripts/build_rom.sh, played by
#            its s2-play once it has one, until then by nmd-play (all original code on the
#            oracle CPU, this engine's hardware; no sound yet: the Z80 driver needs C)
#   VERSION  main (default) | latest (highest vX.Y.Z tag) | vX.Y.Z | same (the branch this
#            nativemd checkout is on) | any other branch name of nativemd-internal;
#            git:VERSION (e.g. git:same): the same, over SSH (git@github.com:...), for
#            accounts whose git has no HTTPS credentials for the private repository
# Sonic 1 also fetches Sonic 1 Definitive's image (a release asset of nativemd-internal) for
# the client's sprites mod, when gh or GITHUB_TOKEN can reach it.
# Environment: INTERNAL_REPO (clone URL), INTERNAL_DIR (default ./internal),
#              UP_ARGS (extra s1-play options, e.g. "--scale 4 --fullscreen").
# The clone in INTERNAL_DIR is yours to edit: with local changes it is not switched or
# pulled (a warning says so); the ROM is rebuilt from the disassembly only when missing.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
GAME=sonic1
case "${1:-}" in sonic1|sonic2) GAME="$1"; shift;; esac
VERSION="${1:-main}"
REPO="${INTERNAL_REPO:-https://github.com/jgermade/nativemd-internal.git}"
case "$VERSION" in
    git:*) VERSION="${VERSION#git:}"; VERSION="${VERSION:-main}"
           REPO="${INTERNAL_REPO:-git@github.com:jgermade/nativemd-internal.git}"; SSH=1;;
esac
DIR="${INTERNAL_DIR:-$ROOT/internal}"
case "$DIR" in /*) ;; *) DIR="$ROOT/$DIR";; esac

# The ref to use.
case "$VERSION" in
    same)
        REF="$(git -C "$ROOT" symbolic-ref --quiet --short HEAD)" ||
            { echo "up: INTERNAL=same, but this nativemd checkout is not on a branch" >&2; exit 2; }
        KIND=branch;;
    main) REF=main; KIND=branch;;
    latest)
        REF="$(git ls-remote --tags --refs "$REPO" 'v*' | sed 's|.*refs/tags/||' |
               { grep -E '^v[0-9]+\.[0-9]+\.[0-9]+$' || true; } | sort -V | tail -1)"
        [ -n "$REF" ] || { echo "up: INTERNAL=latest, but $REPO has no vX.Y.Z tag yet" >&2; exit 2; }
        KIND=tag;;
    v[0-9]*.[0-9]*.[0-9]*) REF="$VERSION"; KIND=tag;;
    *) REF="$VERSION"; KIND=branch;;               # a branch of nativemd-internal
esac

# The clone, at that ref (no submodule: this checkout is the engine).
if [ ! -d "$DIR/.git" ]; then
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
elif [ "$KIND" = tag ]; then
    git -C "$DIR" rev-parse --quiet --verify "refs/tags/$REF" > /dev/null ||
        { echo "up: no tag $REF in $REPO" >&2; exit 2; }
    git -C "$DIR" checkout --quiet --detach "refs/tags/$REF"
else
    git -C "$DIR" rev-parse --quiet --verify "refs/remotes/origin/$REF" > /dev/null ||
        { echo "up: no branch $REF in $REPO" >&2; exit 2; }
    git -C "$DIR" checkout --quiet -B "$REF" "origin/$REF"
fi
echo "up: nativemd-internal at $(git -C "$DIR" describe --always --tags --dirty) ($KIND $REF)," \
     "engine from $ROOT"

W="$DIR/work"
if [ "$GAME" = sonic2 ]; then
    [ -x "$DIR/sonic2/scripts/build_rom.sh" ] ||
        { echo "up: this nativemd-internal ($KIND $REF) has no Sonic 2 yet; try INTERNAL=same or a newer one" >&2; exit 2; }
    [ -f "$W/s2/s2built.bin" ] || NATIVEMD_DIR="$ROOT" WORK="$W" "$DIR/sonic2/scripts/build_rom.sh"
    if [ -f "$DIR/sonic2/CMakeLists.txt" ] && grep -q s2-play "$DIR/sonic2/CMakeLists.txt"; then
        cmake -S "$DIR/sonic2" -B "$W/build-up2" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNATIVEMD_DIR="$ROOT" > /dev/null
        cmake --build "$W/build-up2" --target s2-play
        # shellcheck disable=SC2086
        exec "$W/build-up2/s2-play" "$W/s2/s2built.bin" ${UP_ARGS:-}
    fi
    cmake -S "$ROOT" -B "$W/build-up-engine" -G Ninja -DCMAKE_BUILD_TYPE=Release > /dev/null
    cmake --build "$W/build-up-engine" --target nmd-play ||
        { echo "up: no desktop host: SDL2 not found (make install)" >&2; exit 2; }
    # WaitForVint's loop (s2disasm REV01: tst.b (Vint_routine).w / bne.s at 3388-338E).
    # shellcheck disable=SC2086
    # BuildSprites_P2 waits for the two-player HINT (tst.w (Hint_flag).w / bne.s: 16A7A-16A80).
    exec "$W/build-up-engine/nmd-play" "$W/s2/s2built.bin" --sym "$W/s2/s2.sym" --idle 3388:338E \
        --line-wait 16A7A:16A80 ${UP_ARGS:-}
fi

# The ROM (rebuilt bit-perfect from the disassembly), then the game against this engine.
if [ ! -f "$W/s1/s1built.bin" ]; then
    # Versions older than NATIVEMD_DIR in build_rom.sh take tools from their submodule.
    grep -q NATIVEMD_DIR "$DIR/sonic1/scripts/build_rom.sh" || git -C "$DIR" submodule update --init --quiet
    NATIVEMD_DIR="$ROOT" WORK="$W" "$DIR/sonic1/scripts/build_rom.sh"
fi
cmake -S "$DIR/sonic1" -B "$W/build-up" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNATIVEMD_DIR="$ROOT" > /dev/null
if ! cmake --build "$W/build-up" --target s1-play; then
    if ! grep -q s1-play "$DIR/sonic1/CMakeLists.txt"; then
        echo "up: this nativemd-internal ($KIND $REF) predates s1-play; try INTERNAL=same or a newer one" >&2
    elif ! grep -q 'nmd_sdl:' <(cmake --build "$W/build-up" --target help); then
        echo "up: no desktop host: SDL2 not found (make install)" >&2
    fi
    exit 2
fi
# Sonic 1 Definitive's sprites (the client's sonic-sprites mod): its image, a release asset
# of nativemd-internal (tag sonic1-definitive-inferno), fetched once into work/s1 with gh or
# with GITHUB_TOKEN; without either (or a client without the mod), played without it.
DEF_TAG=sonic1-definitive-inferno
DEF_MD5=5303e3ea5bc1a08b05c5cb52dda0d115
DEF="$W/s1/s1definitive.bin"
DEF_ARGS=()
if grep -q 'sonic-sprites-file=' "$DIR/sonic1/src/mods.c" 2>/dev/null; then
    if [ ! -f "$DEF" ]; then
        TMP="$DEF.part"; rm -f "$TMP"
        OWNER_REPO=$(echo "$REPO" | sed -E 's#^(https://github.com/|git@github.com:)##; s#\.git$##')
        if command -v gh > /dev/null && gh release download "$DEF_TAG" -R "$OWNER_REPO" -p '*.bin' -O "$TMP" 2> /dev/null; then :
        elif [ -n "${GITHUB_TOKEN:-}" ]; then
            ASSET=$(curl -fsSL -H "Authorization: Bearer $GITHUB_TOKEN" \
                    "https://api.github.com/repos/$OWNER_REPO/releases/tags/$DEF_TAG" |
                    python3 -c 'import json,sys; print(json.load(sys.stdin)["assets"][0]["url"])' 2> /dev/null || true)
            [ -n "$ASSET" ] && curl -fsSL -H "Authorization: Bearer $GITHUB_TOKEN" \
                -H "Accept: application/octet-stream" -o "$TMP" "$ASSET" || true
        fi
        # md5 with python3 (macOS has no md5sum; python3 is needed for the build anyway)
        if [ -f "$TMP" ] && [ "$(python3 -c 'import hashlib,sys; print(hashlib.md5(open(sys.argv[1],"rb").read()).hexdigest())' "$TMP")" = "$DEF_MD5" ]; then
            mv "$TMP" "$DEF"; echo "up: Sonic 1 Definitive's image fetched (release $DEF_TAG)"
        else
            rm -f "$TMP"
            echo "up: Sonic 1 Definitive's sprites not available (release $DEF_TAG: needs gh logged in, or GITHUB_TOKEN)" >&2
        fi
    fi
    if [ -f "$DEF" ]; then
        DEF_ARGS=(--mod "sonic-sprites-file=$DEF")
        echo "up: Sonic's sprites from Sonic 1 Definitive ($DEF); the menu (Mods) switches them"
    fi
else
    echo "up: this nativemd-internal has no Sonic 1 Definitive sprites mod (try INTERNAL=same)" >&2
fi
# The TOEI-style sheet ("(Kinda) Toei Sonic Sprites (V.2)" by Welber13 (Dashboy), free to use
# with credit): its PNG, a release asset of nativemd-internal (tag toei-sonic1-v2), fetched
# once like the Definitive's and packed by the client's sprite_sheet_pack.py for its mod.
TOEI_TAG=toei-sonic1-v2
TOEI_MD5=f3fc3af226bcad30620609ab003cabdb
TOEI_PNG="$W/s1/toei-sheet.png"
TOEI_PACK="$W/s1/toei-sheet.bin"
if [ -f "$DIR/sonic1/scripts/sprite_sheet_pack.py" ]; then
    if [ ! -f "$TOEI_PNG" ]; then
        TMP="$TOEI_PNG.part"; rm -f "$TMP"
        OWNER_REPO=$(echo "$REPO" | sed -E 's#^(https://github.com/|git@github.com:)##; s#\.git$##')
        if command -v gh > /dev/null && gh release download "$TOEI_TAG" -R "$OWNER_REPO" -p '*.png' -O "$TMP" 2> /dev/null; then :
        elif [ -n "${GITHUB_TOKEN:-}" ]; then
            ASSET=$(curl -fsSL -H "Authorization: Bearer $GITHUB_TOKEN" \
                    "https://api.github.com/repos/$OWNER_REPO/releases/tags/$TOEI_TAG" |
                    python3 -c 'import json,sys; print(json.load(sys.stdin)["assets"][0]["url"])' 2> /dev/null || true)
            [ -n "$ASSET" ] && curl -fsSL -H "Authorization: Bearer $GITHUB_TOKEN" \
                -H "Accept: application/octet-stream" -o "$TMP" "$ASSET" || true
        fi
        if [ -f "$TMP" ] && [ "$(python3 -c 'import hashlib,sys; print(hashlib.md5(open(sys.argv[1],"rb").read()).hexdigest())' "$TMP")" = "$TOEI_MD5" ]; then
            mv "$TMP" "$TOEI_PNG"; echo "up: the TOEI sheet fetched (release $TOEI_TAG)"
        else
            rm -f "$TMP"; echo "up: the TOEI sheet not available (release $TOEI_TAG: needs gh logged in, or GITHUB_TOKEN)" >&2
        fi
    fi
    if [ -f "$TOEI_PNG" ] && { [ ! -f "$TOEI_PACK" ] || [ "$DIR/sonic1/scripts/sprite_sheet_pack.py" -nt "$TOEI_PACK" ]; }; then
        python3 -I "$DIR/sonic1/scripts/sprite_sheet_pack.py" "$TOEI_PNG" "$W/s1/s1built.bin" "$TOEI_PACK" > /dev/null ||
            rm -f "$TOEI_PACK"
    fi
    if [ -f "$TOEI_PACK" ]; then
        DEF_ARGS+=(--mod "sonic-sprites-toei=$TOEI_PACK")
        echo "up: TOEI-style sprites by Welber13 ready; the menu (Mods, Sonic's sprites) chooses them"
    fi
fi
# shellcheck disable=SC2086
exec "$W/build-up/s1-play" "$W/s1/s1built.bin" ${DEF_ARGS[@]+"${DEF_ARGS[@]}"} ${UP_ARGS:-}
