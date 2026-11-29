#!/usr/bin/env python3
"""Writes the assembly that puts a pack into a SNES ROM.

usage: snes_embed_pack.py lorom|hirom PACK OUT.s

The pack goes into the ROM's data banks (snes-dk's snes-genld, DATA_BANKS): a HiROM's are one
region, the section .bankdata; a LoROM's are 32 KB at $8000 of each bank, so the pack is cut
into pieces, piece N in section .bankdata.N (src/pack/pack.c finds a chunk's bytes; the cooker
keeps each chunk within a piece). bm_embedded_pack is the pack's start, bm_embedded_pack_size
its size.
"""
import os
import sys


def main():
    if len(sys.argv) != 4 or sys.argv[1] not in ("lorom", "hirom"):
        sys.exit(__doc__)
    kind, pack, out = sys.argv[1:]
    size = os.path.getsize(pack)
    name = os.path.basename(pack)
    lines = ["; Made by tools/snes_embed_pack.py from %s (%d bytes, %s)." % (name, size, kind), ""]
    if kind == "hirom":
        lines += ["\t.section .bankdata,\"a\",@progbits",
                  "\t.globl\tbm_embedded_pack",
                  "bm_embedded_pack:",
                  "\t.incbin\t\"%s\"" % name]
    else:
        piece = 0x8000
        for n, at in enumerate(range(0, size, piece)):
            lines.append("\t.section .bankdata.%d,\"a\",@progbits" % n)
            if n == 0:
                lines += ["\t.globl\tbm_embedded_pack", "bm_embedded_pack:"]
            lines.append("\t.incbin\t\"%s\", %d, %d" % (name, at, min(piece, size - at)))
    lines += ["", "\t.section .rodata.bm_embedded_pack_size,\"a\",@progbits",
              "\t.globl\tbm_embedded_pack_size",
              "bm_embedded_pack_size:",
              "\t.byte\t%d, %d, %d, %d" % (size & 255, (size >> 8) & 255, (size >> 16) & 255, size >> 24), ""]
    open(out, "w").write("\n".join(lines))


if __name__ == "__main__":
    main()
