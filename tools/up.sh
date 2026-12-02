#!/usr/bin/env bash
# Local development: play a game of the client (nativemd-internal, private) built against
# THIS nativemd checkout instead of its own submodule, so engine changes show at once.
#
# Usage: tools/up.sh [GAME] [VERSION]   (make up.GAME INTERNAL=VERSION; make up = up.sonic1)
#   GAME     sonic1 (default): the Sonic 1 client (s1-play: its C, the rest original code);
#            sonic2: the ROM rebuilt by the client's sonic2/scripts/build_rom.sh, played by
#            its s2-play once it has one, until then by nmd-play (all original code on the
#            oracle CPU, this engine's hardware; no sound yet: the Z80 driver needs C)
#   VERSION  auto (default: the branch this nativemd checkout is on when nativemd-internal
#            has one of that name, else main) | main | latest (highest vX.Y.Z tag) |
#            vX.Y.Z | same (the branch this nativemd checkout is on) | any other branch
#            name of nativemd-internal;
#            git:VERSION (e.g. git:same): the same, over SSH (git@github.com:...), for
#            accounts whose git has no HTTPS credentials for the private repository
# Sonic 1 also fetches the art of the client's sprites mod (Sonic 1 Definitive's image, the
# TOEI-style sheet): over git from nativemd-internal's orphan branch "art" (the clone's own
# access), else as release assets with a GitHub token: GITHUB_TOKEN,
# else gh's (gh auth token), else the one git uses for github.com over HTTPS (git
# credential fill: the macOS keychain once a clone over HTTPS has worked).
# Environment: INTERNAL_REPO (clone URL), INTERNAL_DIR (default ./internal),
#              UP_ARGS (extra s1-play options, e.g. "--scale 4 --fullscreen").
# The clone in INTERNAL_DIR is yours to edit: with local changes it is not switched or
# pulled (a warning says so); the ROM is rebuilt from the disassembly only when missing.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
GAME=sonic1
case "${1:-}" in sonic1|sonic2) GAME="$1"; shift;; esac
VERSION="${1:-auto}"
REPO="${INTERNAL_REPO:-https://github.com/jgermade/nativemd-internal.git}"
case "$VERSION" in
    git:*) VERSION="${VERSION#git:}"; VERSION="${VERSION:-auto}"
           REPO="${INTERNAL_REPO:-git@github.com:jgermade/nativemd-internal.git}"; SSH=1;;
esac
DIR="${INTERNAL_DIR:-$ROOT/internal}"
case "$DIR" in /*) ;; *) DIR="$ROOT/$DIR";; esac

# The ref to use. auto: this checkout's branch if nativemd-internal has it (work on both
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
# A release asset of nativemd-internal: fetch_asset TAG PATTERN MD5 OUT (true when OUT is
# there and its md5 is MD5). The token: GITHUB_TOKEN, gh's, or git's for github.com.
OWNER_REPO=$(echo "$REPO" | sed -E 's#^(https://github.com/|git@github.com:)##; s#\.git$##')
# The tokens to try, in order: GITHUB_TOKEN, gh's, git's for github.com (each may belong to
# another account: the first that can read the release is used).
tokens() {
    [ -n "${GITHUB_TOKEN:-}" ] && printf 'GITHUB_TOKEN %s\n' "$GITHUB_TOKEN"
    if command -v gh > /dev/null; then
        local t u; t="$(gh auth token 2> /dev/null || true)"
        [ -n "$t" ] && printf 'gh %s\n' "$t"
        # gh's other accounts on github.com (gh auth login can hold several; one is active)
        for u in $(gh auth status --hostname github.com 2>&1 | sed -n 's/.*account \([^ ]*\).*/\1/p'); do
            t="$(gh auth token --hostname github.com --user "$u" 2> /dev/null || true)"
            [ -n "$t" ] && printf 'gh:%s %s\n' "$u" "$t"
        done
    fi
    local g; g="$(printf 'protocol=https\nhost=github.com\n\n' |
        GIT_TERMINAL_PROMPT=0 git credential fill 2> /dev/null | sed -n 's/^password=//p' || true)"
    [ -n "$g" ] && printf 'git %s\n' "$g"
    return 0
}
md5_of() { python3 -c 'import hashlib,sys; print(hashlib.md5(open(sys.argv[1],"rb").read()).hexdigest())' "$1"; }
fetch_asset() {
    local tag="$1" pat="$2" md5="$3" out="$4" tmp="$4.part" asset src tok tried="" file="${5:-}"
    # First over git: the orphan branch "art" of nativemd-internal (the clone's own access).
    if [ -n "$file" ] && git -C "$DIR" fetch --quiet origin +refs/heads/art:refs/remotes/origin/art 2> /dev/null &&
       git -C "$DIR" show "refs/remotes/origin/art:$file" > "$tmp" 2> /dev/null &&
       [ "$(md5_of "$tmp")" = "$md5" ]; then
        mv "$tmp" "$out"; return 0
    fi
    while read -r src tok; do
        rm -f "$tmp"
        asset=$(curl -fsSL -H "Authorization: Bearer $tok" \
                "https://api.github.com/repos/$OWNER_REPO/releases/tags/$tag" 2> /dev/null |
                python3 -c 'import json,sys,fnmatch
a=[x["url"] for x in json.load(sys.stdin)["assets"] if fnmatch.fnmatch(x["name"], sys.argv[1])]
print(a[0] if a else "")' "$pat" 2> /dev/null || true)
        [ -n "$asset" ] && curl -fsSL -H "Authorization: Bearer $tok" \
            -H "Accept: application/octet-stream" -o "$tmp" "$asset" 2> /dev/null || true
        if [ -f "$tmp" ] && [ "$(md5_of "$tmp")" = "$md5" ]; then mv "$tmp" "$out"; return 0; fi
        local who; who=$(curl -fsSL -H "Authorization: Bearer $tok" https://api.github.com/user 2> /dev/null |
              python3 -c 'import json,sys; print(json.load(sys.stdin)["login"])' 2> /dev/null || echo "invalid token")
        tried="$tried${tried:+, }$src: $who"
    done < <(tokens)
    rm -f "$tmp"
    if [ -z "$tried" ]; then
        echo "up: not on nativemd-internal's branch art, and no GitHub token for release $tag (set GITHUB_TOKEN, or gh auth login, or clone over HTTPS once)" >&2
    else
        echo "up: release $tag of $OWNER_REPO: no token tried ($tried) can read it" \
             "(another account? gh auth switch / gh auth login, or GITHUB_TOKEN with access to $OWNER_REPO)" >&2
    fi
    return 1
}

DEF_MD5=5303e3ea5bc1a08b05c5cb52dda0d115
DEF="$W/s1/s1definitive.bin"
DEF_ARGS=()
if grep -q 'sonic-sprites-file=' "$DIR/sonic1/src/mods.c" 2>/dev/null; then
    if [ ! -f "$DEF" ]; then
        if fetch_asset "$DEF_TAG" '*.bin' "$DEF_MD5" "$DEF" s1definitive.bin; then
            echo "up: Sonic 1 Definitive's image fetched (release $DEF_TAG)"
        else
            echo "up: Sonic 1 Definitive's sprites not available" >&2
        fi
    fi
    if [ -f "$DEF" ]; then
        DEF_ARGS=(--mod "sonic-sprites-file=$DEF")
        echo "up: Sonic's sprites from Sonic 1 Definitive ($DEF); the menu (Mods) switches them"
    fi
else
    echo "up: this nativemd-internal ($KIND $REF) has no Sonic 1 Definitive sprites mod (try INTERNAL=same)" >&2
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
        if fetch_asset "$TOEI_TAG" '*.png' "$TOEI_MD5" "$TOEI_PNG" toei-sheet.png; then
            echo "up: the TOEI sheet fetched (release $TOEI_TAG)"
        else
            echo "up: the TOEI sheet not available" >&2
        fi
    fi
    if [ -f "$TOEI_PNG" ] && { [ ! -f "$TOEI_PACK" ] || [ "$DIR/sonic1/scripts/sprite_sheet_pack.py" -nt "$TOEI_PACK" ]; }; then
        python3 -I "$DIR/sonic1/scripts/sprite_sheet_pack.py" "$TOEI_PNG" "$W/s1/s1built.bin" "$TOEI_PACK" > /dev/null ||
            { rm -f "$TOEI_PACK"; echo "up: the TOEI sheet could not be packed (sprite_sheet_pack.py failed)" >&2; }
    fi
    if [ -f "$TOEI_PACK" ]; then
        DEF_ARGS+=(--mod "sonic-sprites-toei=$TOEI_PACK")
        echo "up: TOEI-style sprites by Welber13 ready; the menu (Mods, Sonic's sprites) chooses them"
    fi
fi
# shellcheck disable=SC2086
exec "$W/build-up/s1-play" "$W/s1/s1built.bin" ${DEF_ARGS[@]+"${DEF_ARGS[@]}"} ${UP_ARGS:-}
