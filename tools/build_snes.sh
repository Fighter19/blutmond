#!/bin/sh
# Builds the test level for the SNES: build-snes/game.sfc.
#
# usage: tools/build_snes.sh SDK [BMCOOK]
#   SDK     the build of snes-dk (its build/sdk directory)
#   BMCOOK  the host cooker (default: build/bmcook)
set -e
cd "$(dirname "$0")/.."
sdk=$(cd "$1" && pwd)
bmcook=${2:-build/bmcook}
out=build-snes
mkdir -p $out

a=assets/test_room
"$bmcook" --profile snes --report $out/report.txt -o $out/pack.bmpk \
  $a/room.tmx $a/room2.tmx $a/player.bmsprite $a/bat.bmsprite \
  $a/scripts/bat.ms $a/scripts/door.ms $a/scripts/pickup.ms \
  $a/music/castle.bmsong $a/music/jump.bmsong $a/music/hurt.bmsong > $out/cook.log

inc="-Isrc/core/public -Isrc/core/private -Isrc/graphics/public -Isrc/hal/public
     -Isrc/ppu -Isrc/pack -Isrc/world -Isrc/link -Isrc/script -Isrc/sound"
# A HiROM: its banks are 64 KB, and a pack is read in place, in one piece.
"$sdk/bin/snes-clang" ${BM_SNES_OPT:--O3 -flto} -Wall -Wextra -Wno-c23-extensions -DBM_PLATFORM_SNES \
  $inc -I$out -T hirom-8.ld ${BM_SNES_FLAGS} \
  apps/game_snes/main.c src/hal/snes/*.c src/hal/snes/embed_pack.s \
  src/core/public/*.c src/pack/pack.c src/world/*.c src/script/*.c \
  src/graphics/public/backdrop.c src/graphics/public/tilemap.c \
  -o $out/game.sfc
echo "$out/game.sfc"
