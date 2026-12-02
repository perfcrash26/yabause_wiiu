#!/bin/bash
# Build Yabause Wii U: the libretro core, the player and the .wuhb. Run in the container of wiiu/Dockerfile,
# from the repo root (see wiiu/BUILDING-WiiU.md):
#   docker run --rm -v "$PWD":/src yabause-wiiu wiiu/build-wiiu.sh
# Result: wiiu/dist/yabause.wuhb. Objects go to wiiu/build/ (a copy of the sources), not into the source folders.
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT=$PWD
BLD=$ROOT/wiiu/build
DIST=$ROOT/wiiu/dist
VERSION="Yabause 0.9.15-Exp1"
NAME="Yabause Exp1"
JOBS=${JOBS:-$(nproc)}

rm -rf "$BLD" "$DIST"
mkdir -p "$BLD" "$DIST"
# a copy of the sources to build in
tar -C "$ROOT" --exclude=./.git --exclude=./wiiu/build --exclude=./wiiu/dist -cf - . | tar -C "$BLD" -xf -
BUILD_ID=$(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo src)

echo "== core"
make -C "$BLD/yabause/src/libretro" -j"$JOBS" platform=wiiu STRICT_FP=1 > "$BLD/core.log" 2>&1 || { tail -30 "$BLD/core.log"; exit 1; }
CORE=$BLD/yabause/src/libretro/yabause_libretro_wiiu.a
test -f "$CORE"

echo "== player"
make -C "$BLD/wiiu/player" player BUILD_ID="$BUILD_ID" VERSION="$VERSION" CORE_A="$CORE" > "$BLD/player.log" 2>&1 || { tail -30 "$BLD/player.log"; exit 1; }

echo "== art, licences and package"
mkdir -p "$BLD/art"
python3 "$ROOT/wiiu/art/make_art.py" "$BLD/art"
# the licence texts go inside the .wuhb (its content folder) and beside it
sh "$ROOT/wiiu/make-notices.sh" "$BLD/content"
wuhbtool "$BLD/wiiu/player/yabause.rpx" "$DIST/yabause.wuhb" --name="$NAME" --short-name="$NAME" \
    --author="Yabause team, Wii U build" --icon="$BLD/art/icon.png" --tv-image="$BLD/art/tv.png" \
    --drc-image="$BLD/art/drc.png" --content="$BLD/content" > /dev/null
cp "$BLD/content/COPYING.txt" "$BLD/content/THIRD-PARTY-NOTICES.txt" "$DIST/"
(cd "$DIST" && sha256sum yabause.wuhb > SHA256SUMS)
ls -la "$DIST"
