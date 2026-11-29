#!/bin/sh
# Runs the SNES build in other emulators than snes-dk's and checks that they agree with the
# PC: the trace of tests/snes_trace.c (its checksum over 4000 frames of play), and that the
# game runs (a picture of each, build-snes/emu_<name>.ppm or .png). See snes-dk's
# docs/EMULATORS.md for the emulators.
#
# usage: tools/check_snes_emulators.sh SDK
#   libretro cores: snes9x and bsnes-mercury (accuracy) of the system's libretro directory,
#   and bsnes v115 if BSNES_CORE names its core (run with accurate settings and the
#   power-on state at random); Mesen 2 if MESEN names it (power-on state at random, and no
#   access to the PPU while the picture is drawn may happen).
# Needs what tools/check_snes_trace.sh builds (build-snes/trace.sfc, trace_host.txt): run it
# first.
set -e
cd "$(dirname "$0")/.."
sdk=$(cd "$1" && pwd)
cores=/usr/lib/x86_64-linux-gnu/libretro
out=build-snes
want=$(tail -1 $out/trace_host.txt)
fail=0
check() {   # name, what it printed last, exit code
  if [ "$2" = "$want" ] && [ "$3" -eq 0 ]; then
    echo "$1: the same as the PC ($2)"
  else
    echo "$1: differs from the PC: '$2' (exit code $3), the PC '$want'"
    fail=1
  fi
}
run_core() {   # name, core, options...
  name=$1 core=$2
  shift 2
  set +e
  got=$("$sdk/bin/retrorun" --core "$core" "$@" --frames 200000 --until-exit --symbols $out/trace.sfc.elf \
        $out/trace.sfc 2> /dev/null | tail -1)
  code=$?
  "$sdk/bin/retrorun" --core "$core" "$@" --frames 600 --screenshot $out/emu_$name.ppm $out/game.sfc > /dev/null 2>&1
  set -e
  check "$name" "$got" $code
}
for c in snes9x bsnes_mercury_accuracy; do
  [ -f $cores/${c}_libretro.so ] && run_core $c $cores/${c}_libretro.so
done
if [ -n "$BSNES_CORE" ]; then
  run_core bsnes "$BSNES_CORE" --option bsnes_ppu_fast=OFF --option bsnes_dsp_fast=OFF \
    --option bsnes_cpu_fastmath=OFF --option bsnes_entropy=High
fi
if [ -n "$MESEN" ]; then
  set +e
  log=$("$sdk/../../tools/mesen/run.sh" --frames 200000 --symbols $out/trace.sfc.elf $out/trace.sfc 2>&1)
  code=$?
  set -e
  check mesen "$(echo "$log" | grep '^checksum' | tail -1)" $code
  echo "$log" | grep '^mesen: .* accesses'
  "$sdk/../../tools/mesen/run.sh" --frames 600 --screenshot $(pwd)/$out/emu_mesen.png $out/game.sfc | grep '^mesen: .* accesses' ||
    true
fi
exit $fail
