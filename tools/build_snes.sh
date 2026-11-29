#!/bin/sh
# Builds the game for the SNES: build-snes/game.sfc.
#
# usage: tools/build_snes.sh SDK [HOST_BUILD]
#   SDK         the build of snes-dk (its build/sdk directory)
#   HOST_BUILD  a host build of this project (default: build); its target game_snes_pack
#               cooks the pack (the cartridge game's rooms and assets, profile snes)
#
# BM_SNES_OPT replaces the optimisation flags (default -O3 -flto), BM_SNES_FLAGS adds flags
# (-DBM_SNES_ROOM=\"rural_street\" starts in that room).
set -e
cd "$(dirname "$0")/.."
sdk=$(cd "$1" && pwd)
host=${2:-build}
out=build-snes
mkdir -p $out

cmake --build "$host" --target game_snes_pack > $out/cook.log
cp "$host/game_snes.bmpk" $out/pack.bmpk
cp "$host/game_snes_report.txt" $out/report.txt
# The scripts as C, compiled into the ROM (BM_NATIVE_STATIC): their image in the read-only data.
sed 's/section(".bmhead"), //' "$host/game_snes_scripts.c" > $out/scripts.c
# 8 KB of battery-backed save memory (the header's size: 2^3 KB; hal_snes.c).
# A 2 MB HiROM: code and constants in the first 16 banks of 64 KB, the pack (read in place,
# in one piece; no chunk crosses a bank) in the 16 after them.
python3 "$sdk/bin/snes-genld" hirom 32 16 > $out/game.ld

inc="-Isrc/core/public -Isrc/core/private -Isrc/graphics/public -Isrc/hal/public
     -Isrc/ppu -Isrc/pack -Isrc/world -Isrc/ui -Isrc/link -Isrc/script -Isrc/sound -Isrc/data"
"$sdk/bin/snes-clang" ${BM_SNES_OPT:--O3 -flto} -Wall -Wextra -Wno-c23-extensions -DBM_PLATFORM_SNES \
  $inc -I$out -L$out -T game.ld -Wl,--defsym=__snes_sram_size=3 -DBM_NATIVE_STATIC ${BM_SNES_FLAGS} \
  $out/scripts.c apps/game_snes/main.c src/hal/snes/*.c src/hal/snes/embed_pack.s \
  src/core/public/*.c src/pack/pack.c src/world/*.c src/ui/*.c src/script/*.c src/data/*.c \
  src/graphics/public/backdrop.c src/graphics/public/tilemap.c src/graphics/public/color.c \
  -o $out/game.sfc
echo "$out/game.sfc"
