#!/bin/sh
# Runs tests/snes_trace.c on the PC and on the SNES (in snes-dk's emulator) and compares the
# two. Needs the SNES pack and linker script that tools/build_snes.sh makes (build-snes/).
#
# usage: tools/check_snes_trace.sh SDK [clang options for the SNES build, default -O3 -flto]
set -e
cd "$(dirname "$0")/.."
sdk=$(cd "$1" && pwd)
shift
[ $# -eq 0 ] && set -- -O3 -flto
out=build-snes
# The ROM's map as tools/build_snes.sh made it (BM_SNES_HIROM).
mapflags=-DBM_SNES_LOROM
[ -n "$BM_SNES_HIROM" ] && mapflags=
inc="-Isrc/core/public -Isrc/core/private -Isrc/graphics/public -Isrc/hal/public -Isrc/ppu
     -Isrc/pack -Isrc/world -Isrc/ui -Isrc/link -Isrc/script -Isrc/sound -Isrc/data -Iapps/game"

${CC:-cc} -O1 -w -DBM_PLATFORM_HOST $inc -Isrc/hal/host tests/snes_trace.c apps/game/autopilot.c \
  src/hal/host/hal_host.c src/ppu/ppu.c src/ppu/ppu_snapshot_part.c src/core/public/*.c \
  src/pack/pack.c src/world/*.c src/ui/*.c src/script/*.c src/data/*.c src/sound/sound.c \
  src/sound/sound_room.c src/graphics/public/*.c -lm -o $out/trace_host
$out/trace_host $out/pack.bmpk > $out/trace_host.txt

"$sdk/bin/snes-clang" "$@" -Wno-c23-extensions -DBM_PLATFORM_SNES -DBM_NATIVE_STATIC $mapflags $inc -I$out -L$out -T game.ld \
  $out/scripts.c tests/snes_trace.c apps/game/autopilot.c src/hal/snes/*.c src/hal/snes/light_kernel.s src/hal/snes/oam_build.s $out/embed_pack.s $out/embed_sound.s \
  src/core/public/*.c src/pack/pack.c src/world/*.c src/ui/*.c src/script/*.c src/data/*.c \
  src/graphics/public/backdrop.c src/graphics/public/tilemap.c src/graphics/public/color.c -o $out/trace.sfc
"$sdk/bin/snesrun" --frames 100000 --ram-fill 0xff $out/trace.sfc > $out/trace_snes.txt   # (RAM as a console: not cleared)

if cmp -s $out/trace_host.txt $out/trace_snes.txt; then
  echo "the same on the PC and the SNES ($(wc -l < $out/trace_host.txt) samples)"
else
  echo "the SNES differs from the PC:"
  diff $out/trace_host.txt $out/trace_snes.txt | head -5
  exit 1
fi
