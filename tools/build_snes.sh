#!/bin/sh
# Builds the game for the SNES: build-snes/game.sfc.
#
# usage: tools/build_snes.sh SDK [HOST_BUILD]
#   SDK         the build of snes-dk (its build/sdk directory)
#   HOST_BUILD  a host build of this project (default: build); its target game_snes_pack
#               cooks the pack (the cartridge game's rooms and assets, profile snes)
#
# BM_SNES_OPT replaces the optimisation flags (default -O3 -flto), BM_SNES_FLAGS adds flags
# (-DBM_SNES_ROOM=\"rural_street\" starts in that room). The ROM is a 2 MB LoROM;
# BM_SNES_HIROM=1 makes it a HiROM.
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
# The code and constants first, then the pack (read in place, in one piece; no chunk crosses a
# 32 KB bank) in the ROM's data banks (snes-genld).
if [ -n "$BM_SNES_HIROM" ]; then
  map=hirom
  python3 "$sdk/bin/snes-genld" hirom 32 16 > $out/game.ld     # 16 banks of 64 KB, then the pack's 16
  mapflags=
else
  map=lorom
  python3 "$sdk/bin/snes-genld" lorom 64 20 > $out/game.ld     # 44 banks of 32 KB, then the pack's 20
  mapflags=-DBM_SNES_LOROM
fi
python3 tools/snes_embed_pack.py $map $out/pack.bmpk $out/embed_pack.s
# The sound processor's program and every song of the pack, loaded at start-up (sound_snes.c).
python3 tools/snes_sound.py tools/spcasm.py src/hal/snes/sound_spc.s $out/pack.bmpk $out/embed_sound.s $out/sound.bin > $out/sound.log
inc="-Isrc/core/public -Isrc/core/private -Isrc/graphics/public -Isrc/hal/public
     -Isrc/ppu -Isrc/pack -Isrc/world -Isrc/ui -Isrc/link -Isrc/script -Isrc/sound -Isrc/data"
"$sdk/bin/snes-clang" ${BM_SNES_OPT:--O3 -flto} -Wall -Wextra -Wno-c23-extensions -DBM_PLATFORM_SNES \
  $inc -I$out -L$out -T game.ld -Wl,--defsym=__snes_sram_size=3 -DBM_NATIVE_STATIC $mapflags ${BM_SNES_FLAGS} \
  $out/scripts.c apps/game_snes/main.c src/hal/snes/*.c src/hal/snes/light_kernel.s src/hal/snes/oam_build.s $out/embed_pack.s $out/embed_sound.s \
  src/core/public/*.c src/pack/pack.c src/world/*.c src/ui/*.c src/script/*.c src/data/*.c \
  src/graphics/public/backdrop.c src/graphics/public/tilemap.c src/graphics/public/color.c \
  -o $out/game.sfc
echo "$out/game.sfc"
