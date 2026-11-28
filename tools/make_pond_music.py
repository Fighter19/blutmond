#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause OR MIT
"""Writes "ice_waltz", the frozen pond's music (the skating minigame, tools/make_pond.py): a
small waltz for skating under the snow at night, D major, 3/4 at 168 beats a minute. A bell-like
tune over oom-pah-pah: the bass on the first beat, a soft chord on the second and third; sixteen
bars, then from the start again.

usage: make_pond_music.py [<assets/mitsuki/pond>]

Writes ice_waltz.bmsong (24 ticks a beat, as the other songs).
"""
import os
import sys
import xml.etree.ElementTree as ET

BEAT = 24
BAR = 3 * BEAT

# The tune: per bar, (key, beats) that fill its three beats.
TUNE = [
    [(81, 2), (78, 1)], [(79, 2), (83, 1)], [(81, 1), (79, 1), (76, 1)], [(78, 3)],
    [(78, 1), (83, 1), (86, 1)], [(83, 2), (79, 1)], [(81, 1), (76, 1), (79, 1)], [(78, 2), (74, 1)],
    [(79, 2), (83, 1)], [(81, 2), (78, 1)], [(79, 1), (76, 1), (83, 1)], [(81, 3)],
    [(78, 1), (81, 1), (86, 1)], [(86, 2), (83, 1)], [(83, 1), (81, 1), (76, 1)], [(74, 3)],
]
# The harmony: the bass's root and the chord, per bar.
D, G, A, BM, EM, A7 = (38, (62, 66, 69)), (43, (62, 67, 71)), (45, (61, 64, 69)), (47, (62, 66, 71)), (40, (64, 67, 71)), (45, (61, 64, 67))
HARMONY = [D, G, A, D, BM, G, A7, D, G, D, EM, A, D, BM, A7, D]


def note(track, t, key, length, vel):
    ET.SubElement(track, "note", {"t": str(t), "key": str(key), "len": str(length), "vel": str(vel)})


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "assets", "mitsuki", "pond")
    os.makedirs(out, exist_ok=True)
    song = ET.Element("song", {"version": "1", "bpm": "168", "length": str(BAR * len(TUNE)), "loop": "0", "effect": "0",
                               "echo": "180", "echo-feedback": "90"})
    for name, attrs in (
        ("bell", {"wave": "sine", "attack": "0", "decay": "40", "sustain": "70", "release": "24", "volume": "150", "pan": "-10"}),
        ("glint", {"wave": "triangle", "attack": "0", "decay": "10", "sustain": "0", "release": "6", "volume": "60", "pan": "20"}),
        ("bass", {"wave": "triangle", "attack": "0", "decay": "10", "sustain": "160", "release": "6", "volume": "190", "pan": "0"}),
        ("pah", {"wave": "pulse12", "attack": "0", "decay": "6", "sustain": "40", "release": "4", "volume": "56", "pan": "12"}),
    ):
        ET.SubElement(song, "instrument", dict({"name": name}, **attrs))
    tune = ET.SubElement(song, "track", {"name": "tune", "instrument": "bell"})
    glint = ET.SubElement(song, "track", {"name": "glint", "instrument": "glint"})
    bass = ET.SubElement(song, "track", {"name": "bass", "instrument": "bass"})
    pah = ET.SubElement(song, "track", {"name": "pah", "instrument": "pah"})
    for bar, notes in enumerate(TUNE):
        t = bar * BAR
        for key, beats in notes:
            note(tune, t, key, beats * BEAT - 4, 100)
            # An octave up, quietly and short: the ice's glint on every tune note of the second half.
            if bar >= 8:
                note(glint, t, key + 12, 6, 70)
            t += beats * BEAT
        root, chord = HARMONY[bar]
        note(bass, bar * BAR, root, BEAT - 4, 110)
        for beat in (1, 2):
            for key in chord[:2]:
                note(pah, bar * BAR + beat * BEAT, key, BEAT // 2, 80)
    ET.indent(song, " ")
    ET.ElementTree(song).write(os.path.join(out, "ice_waltz.bmsong"), encoding="UTF-8", xml_declaration=True)
    print("ice_waltz: %d bars" % len(TUNE))


if __name__ == "__main__":
    main()
