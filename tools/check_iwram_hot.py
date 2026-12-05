#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause OR MIT
"""Fails if a function named by src/hal/gba/iwram_hot.ld did not land in IWRAM.

The list names functions by section (.text.<name>) and library helpers by object file: a
renamed or removed function silently drops out of a linker script, so this checks the linked
image. Usage: check_iwram_hot.py <iwram_hot.ld> <image.elf> [nm]
"""
import re
import subprocess
import sys

# Library objects in the list and a symbol each defines.
LIBRARY = {
    "libc_a-memcpy-stub.o": "memcpy",
    "_thumb1_case_uhi.o": "__gnu_thumb1_case_uhi",
    "libc_a-memset.o": "memset",
    "_divsi3.o": "__divsi3",
    "_udivsi3.o": "__udivsi3",
    "libc_a-memcmp.o": "memcmp",
    "_muldi3.o": "__muldi3",
}


def main() -> int:
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    script, elf = sys.argv[1], sys.argv[2]
    nm = sys.argv[3] if len(sys.argv) > 3 else "arm-none-eabi-nm"
    text = re.sub(r"/\*.*?\*/", "", open(script).read(), flags=re.S)
    wanted = re.findall(r"\(\.text\.([A-Za-z_][A-Za-z0-9_.]*)\)", text)
    for obj, symbol in LIBRARY.items():
        if obj in text:
            wanted.append(symbol)
    unknown = [o for o in re.findall(r"^\s*\*([^(\s]+\.o)\(", text, flags=re.M) if o not in LIBRARY]

    addresses = {}
    for line in subprocess.run([nm, elf], capture_output=True, text=True, check=True).stdout.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[1] in "tTwW":
            addresses.setdefault(parts[2], int(parts[0], 16))

    bad = []
    for name in wanted:
        address = addresses.get(name)
        if address is None:
            bad.append(f"{name}: not in {elf} (renamed, removed or inlined everywhere?)")
        elif address >> 24 != 0x03:
            bad.append(f"{name}: at {address:#010x}, not in IWRAM")
    for obj in unknown:
        bad.append(f"{obj}: library object without a symbol to check in {sys.argv[0]}")
    for message in bad:
        print(message)
    if not bad:
        print(f"{len(wanted)} functions in IWRAM")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
