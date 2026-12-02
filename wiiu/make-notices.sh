#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later (part of Yabause for the Wii U, see yabause/COPYING)
# Write the licence files that ship with the app into OUTDIR. wiiu/build-wiiu.sh runs this, bundles OUTDIR into
# the .wuhb (its content folder) and copies the files beside it in wiiu/dist/:
#   COPYING.txt              Yabause's licence (GPL version 2), verbatim (yabause/COPYING)
#   THIRD-PARTY-NOTICES.txt  everything else in the app, with its licence text
# Fails if any text is missing.
# usage: wiiu/make-notices.sh OUTDIR
set -e
OUT="${1:?usage: make-notices.sh OUTDIR}"
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
SRC="$ROOT/yabause/src"
mkdir -p "$OUT"

cp "$ROOT/yabause/COPYING" "$OUT/COPYING.txt"

N="$OUT/THIRD-PARTY-NOTICES.txt"
cat > "$N" <<'EOF'
Yabause (Wii U) - third-party notices

Yabause and this build are free software under the GNU General Public License,
version 2 or (at your option) any later version: COPYING.txt. The app also
contains the following software and font, each under its own licence,
reproduced below. Where each part comes from: wiiu/THIRD-PARTY-NOTICES.md in
the source.

  wut (Wii U toolchain) .............. zlib licence
  libretro API (libretro.h) .......... MIT
  Musashi 68000 core ................. MIT-style
  PowerPC emitters (from nullDC) ..... MIT
  libchdr (CHD disc images) .......... BSD 3-clause
    FLAC ............................. BSD 3-clause (Xiph.Org)
    zlib ............................. zlib licence
    LZMA SDK ......................... public domain
  Roboto font ........................ SIL Open Font License 1.1

The devkitPPC runtime (newlib and libgcc) is linked as well, under newlib's
BSD-style licences and the GCC Runtime Library Exception.

No Sega code or data is included: the Saturn BIOS and the games are supplied
by the user.
EOF

section() {   # section NAME
    printf '\n\n==============================================================================\n%s\n==============================================================================\n\n' "$1" >> "$N"
}
add() {       # add NAME FILE
    [ -f "$2" ] || { echo "make-notices: missing licence text for $1: $2" >&2; exit 1; }
    section "$1"
    cat "$2" >> "$N"
}
add_lines() { # add_lines NAME FILE FIRST LAST MARKER: lines FIRST-LAST of FILE, which must contain MARKER
    [ -f "$2" ] || { echo "make-notices: missing file for $1: $2" >&2; exit 1; }
    sed -n "$3,$4p" "$2" | grep -q "$5" || { echo "make-notices: licence text for $1 not at lines $3-$4 of $2" >&2; exit 1; }
    section "$1"
    sed -n "$3,$4p" "$2" >> "$N"
}

add       "wut"                       "$HERE/licenses/wut-LICENSE.txt"
add_lines "libretro API (libretro.h)" "$SRC/libretro/libretro-common/include/libretro.h" 1 21 "Permission is hereby granted"
add_lines "Musashi 68000 core"        "$SRC/musashi/m68k.h" 4 28 "Permission is hereby granted"
add       "PowerPC emitters (nullDC)" "$SRC/sh2_ppc/ppcemit/LICENSE.nulldc"
add       "libchdr"                   "$SRC/libchdr/LICENSE.txt"
add       "FLAC (in libchdr)"         "$SRC/libchdr/deps/flac-1.3.3/COPYING.Xiph"
add_lines "zlib (in libchdr)"         "$SRC/libchdr/deps/zlib-1.2.11/zlib.h" 1 24 "Permission is granted"
add       "LZMA SDK (in libchdr)"     "$SRC/libchdr/deps/lzma-19.00/LICENSE"
add       "Roboto font"               "$HERE/licenses/Roboto-OFL.txt"

echo "notices: $OUT/COPYING.txt $N"
