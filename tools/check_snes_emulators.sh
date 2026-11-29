#!/bin/sh
# Runs the SNES build in other emulators than snes-dk's (libretro cores, through snes-dk's
# retrorun) and checks that they agree with the PC: the trace of tests/snes_trace.c (its
# checksum over 4000 frames of play), and a picture of a room from each.
#
# usage: tools/check_snes_emulators.sh SDK [CORE.so ...]
#   default cores: snes9x and bsnes-mercury (accuracy) of the system's libretro directory
#   (Debian and Ubuntu: libretro-snes9x, libretro-bsnes-mercury-accuracy)
# Needs what tools/check_snes_trace.sh builds (build-snes/trace.sfc, trace_host.txt): run it
# first. The pictures go to build-snes/emu_<core>.ppm, from build-snes/game.sfc.
set -e
cd "$(dirname "$0")/.."
sdk=$(cd "$1" && pwd)
shift
cores=/usr/lib/x86_64-linux-gnu/libretro
[ $# -eq 0 ] && set -- $cores/snes9x_libretro.so $cores/bsnes_mercury_accuracy_libretro.so
out=build-snes
want=$(tail -1 $out/trace_host.txt)
fail=0
for core in "$@"; do
  name=$(basename "$core" _libretro.so)
  got=$("$sdk/bin/retrorun" --core "$core" --frames 200000 --until-exit --symbols $out/trace.sfc.elf \
        $out/trace.sfc 2> /dev/null | tail -1) || true
  if [ "$got" = "$want" ]; then
    echo "$name: the same as the PC ($got)"
  else
    echo "$name: differs from the PC: '$got', the PC '$want'"
    fail=1
  fi
  "$sdk/bin/retrorun" --core "$core" --frames 600 --screenshot $out/emu_$name.ppm $out/game.sfc > /dev/null 2>&1 ||
    { echo "$name: the game did not run"; fail=1; }
done
exit $fail
