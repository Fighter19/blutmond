#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause OR MIT
"""Draws the frozen pond, the skating minigame's room (src/world/skate.h), and writes it.

The pond is seen from above at an angle, isometric (2:1): the ice is a diamond, a square of
floor seen corner first. Around it snow, pines and two stone lanterns at night; a trodden path
leaves at the bottom left (where the minigame lets the player go). The rink's edge is a low
bank of snow: at the back its inner side faces the viewer, at the front only its top is seen.
All of it is one background layer: a foreground layer (to have the skater pass behind the
front bank) would cover the UI layer's boxes, which share its priority and lose to it.

What the engine needs is in the objects: the rink (`SkateRink`, a point at the diamond's top
corner, its side `size` in floor pixels), the gates in the order they are to be passed
(`SkateGate`: the middle of the gate, `along` the way the line between its two flags runs,
`width` half its width) and the rocks on the ice (`SkateRock`: the middle of the rock's foot,
`radius`), all in room pixels; the skater starts at the PlayerStart. The rocks are drawn here,
the flags by the engine (they change colour as the gates are passed).

usage: make_pond.py [<assets/mitsuki/pond>]

Writes frozen_pond_tiles.png and frozen_pond.tmx.
"""
import math
import os
import random
import sys
import xml.etree.ElementTree as ET

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import make_test_room as rooms  # noqa: E402  (csv, prop)

T = 16
W, H = 576, 352              # the room in pixels (36 x 22 tiles)
OX, OY = 288, 72             # the diamond's top corner: floor (0, 0)
S = 240                      # the rink's side in floor pixels: the diamond is 480 x 240

# Colours: a moonlit night, everything blue-grey but the lanterns.
SNOW = [(150, 162, 196), (174, 186, 214), (200, 210, 232), (226, 232, 244)]   # shade .. light
SNOW_DARK = (112, 124, 164)
ICE = [(40, 70, 112), (56, 94, 140), (74, 118, 164), (104, 150, 192), (150, 190, 222)]  # deep .. sheen
ICE_LINE = (190, 216, 236)
PINE = [(16, 38, 44), (26, 56, 60), (40, 78, 78)]
TRUNK = (54, 42, 40)
ROCK = [(60, 62, 78), (86, 90, 108), (116, 120, 140)]
STONE = [(72, 74, 88), (100, 102, 118)]
GLOW = [(255, 214, 140), (236, 160, 86)]
OUTLINE = (22, 26, 40)

# The course (room pixels): the skater's start, the gates (middle, the way their line runs:
# x along the screen, y up the screen, u and v along the diamond's sides; half width in floor
# pixels) and the rocks (middle of the foot, radius in floor pixels).
START = (288, 286)
GATES = [
    ((288, 246), "x", 22),
    ((180, 206), "y", 20),
    ((214, 136), "u", 20),
    ((300, 110), "y", 20),
    ((404, 148), "v", 20),
    ((452, 196), "x", 22),
    ((372, 236), "u", 20),
    ((288, 186), "x", 20),
]
ROCKS = [((292, 160), 10), ((236, 176), 8), ((356, 118), 8), ((396, 204), 9), ((330, 262), 7)]
# Pines: base (room pixels), height. Those whose base is below the rink's front edges are in front.
PINES = [(40, 70, 44), (96, 40, 40), (150, 22, 36), (230, 12, 34), (350, 14, 36), (430, 26, 40), (500, 46, 42),
         (546, 92, 44), (24, 150, 46), (552, 170, 40), (36, 240, 42), (548, 262, 44), (70, 320, 40),
         (150, 346, 44), (440, 344, 42), (520, 322, 46), (220, 352, 38), (372, 352, 40)]
LANTERNS = [(70, 172), (506, 172)]


def floor_of(x, y):
    """Room pixel -> floor (u, v)."""
    return (y - OY) + (x - OX) / 2.0, (y - OY) - (x - OX) / 2.0


class Layer:
    def __init__(self):
        self.rgb = np.zeros((H, W, 3), np.uint8)
        self.alpha = np.zeros((H, W), bool)

    def put(self, x, y, c):
        if 0 <= x < W and 0 <= y < H:
            self.rgb[y, x] = c
            self.alpha[y, x] = True


_NOISE = []
for _k in range(4):
    _r = random.Random(_k + 100)
    _NOISE.append([[_r.randrange(256) for _ in range(16)] for _ in range(16)])


def hashed(x, y, k=0):
    """A repeatable noise value 0..255 that repeats every 16 pixels (few distinct tiles)."""
    return _NOISE[k][y % 16][x % 16]


def ground(L):
    """Snow everywhere, the ice diamond, the bank around it (its back half), the path."""
    for y in range(H):
        for x in range(W):
            u, v = floor_of(x, y)
            # How far outside the rink (floor pixels; negative inside).
            out = max(-u, -v, u - S, v - S)
            if out <= 0:
                L.put(x, y, ice_colour(x, y, u, v))
                continue
            h = hashed(x, y)
            c = SNOW[1]
            if h < 12:
                c = SNOW[2]
            elif h > 248:
                c = SNOW[0]
            # The bank: at the back its inner side (shaded, facing the viewer) rises 5 pixels
            # above the ice's edge, then its top, light; at the front only its top (front_bank).
            back = (-u >= -v and u < 0) or (-v > -u and v < 0)
            if back and out <= 3.5:
                c = SNOW_DARK if out <= 1.5 else SNOW[0]
            elif out <= 9:
                c = SNOW[3] if out <= 6 else SNOW[2]
            L.put(x, y, c)
    # The trodden path, from the bottom left corner of the ice out of the room.
    for t in range(0, 120):
        cx, cy = 120 - t * 1.1, 262 + t * 0.55
        for dx in range(-9, 10):
            for dy in range(-4, 5):
                if (dx / 9.0) ** 2 + (dy / 4.5) ** 2 <= 1:
                    x, y = int(cx + dx), int(cy + dy)
                    u, v = floor_of(x, y)
                    if max(-u, -v, u - S, v - S) > 9:
                        L.put(x, y, SNOW[0] if hashed(x, y, 3) < 236 else SNOW_DARK)


def ice_colour(x, y, u, v):
    # Lines scratched along the diamond's sides, every 48 floor pixels (they repeat: few tiles);
    # the bank's shadow along the back edges; a moonlit sheen across the middle.
    if min(u, v) < 4:
        return ICE[0]
    a, b = int(2 * (y - OY) + (x - OX)), int(2 * (y - OY) - (x - OX))
    if a % 96 in (0, 1) and (b // 6) % 5 != 0:
        return ICE[3]
    if b % 96 in (0, 1) and (a // 6) % 4 != 0:
        return ICE[3]
    d = ((u - 120) / 120.0) ** 2 + ((v - 100) / 70.0) ** 2
    base = 2 if d < 0.6 else 1
    if d < 0.15:
        base = 3
    h = hashed(x, y, 1)
    if h < 5:
        return ICE[4]
    if h > 250:
        return ICE[base - 1]
    return ICE[base]


def ellipse(L, cx, cy, rx, ry, colour_of):
    for y in range(int(cy - ry) - 1, int(cy + ry) + 2):
        for x in range(int(cx - rx) - 1, int(cx + rx) + 2):
            d = ((x - cx) / rx) ** 2 + ((y - cy) / ry) ** 2
            if d <= 1:
                c = colour_of(x, y, d)
                if c is not None:
                    L.put(x, y, c)


def rock(L, cx, cy, r):
    """A low rock frozen into the ice: its foot a floor circle (an ellipse), a dome lit from the
    top left, snow on its top."""
    rx, ry, tall = r * 1.41, r * 0.71, r * 0.8
    # Its shadow on the ice, to the bottom right.
    ellipse(L, cx + 3, cy + 1, rx, ry, lambda x, y, d: ICE[0])
    my, hy = cy - tall / 2.0, ry + tall / 2.0

    def col(x, y, d):
        nx, ny = (x - cx) / rx, (y - my) / hy
        if d > 0.82:
            return OUTLINE
        if ny < -0.25 + 0.3 * nx * nx:
            return SNOW[3] if nx < 0.1 else SNOW[2]
        light = -0.6 * nx - 0.8 * ny
        return ROCK[2] if light > 0.25 else ROCK[1] if light > -0.25 else ROCK[0]
    ellipse(L, cx, my, rx, hy, col)


def pine(L, bx, by, h):
    """A pine with snow on its branches: a trunk, three tiers, outlined."""
    # Its shadow on the snow, then the trunk.
    ellipse(L, bx + 4, by, h * 0.36, h * 0.12, lambda x, y, d: SNOW[0])
    for y in range(by - 6, by + 1):
        for x in range(bx - 2, bx + 2):
            L.put(x, y, TRUNK)
    tiers = 3
    for t in range(tiers):
        top = by - h + t * h // 5
        bottom = by - 4 - (tiers - 1 - t) * h // 6
        half_w = (h * 0.34) * (0.6 + 0.2 * t)
        for y in range(top, bottom + 1):
            f = (y - top) / max(1, bottom - top)
            w = half_w * f
            for x in range(int(bx - w) - 1, int(bx + w) + 2):
                if abs(x - bx) > w:
                    continue
                edge = abs(x - bx) > w - 1.2 or y == bottom
                snowy = y >= bottom - 1 and (x * 7 + y) % 5 != 0
                lit = x < bx
                c = OUTLINE if edge else SNOW[3] if snowy else PINE[2] if lit and (x + y) % 3 else PINE[1] if lit else PINE[0]
                if not edge and (y - top) < 3 and lit:
                    c = SNOW[2]
                L.put(x, y, c)


def lantern(L, bx, by):
    """A stone lantern, its flame glowing behind paper."""
    for y in range(by - 5, by + 1):
        for x in range(bx - 5, bx + 6):
            L.put(x, y, STONE[0] if x > bx + 1 else STONE[1])
    for y in range(by - 15, by - 5):
        for x in range(bx - 2, bx + 3):
            L.put(x, y, STONE[0] if x > bx else STONE[1])
    for y in range(by - 25, by - 15):
        for x in range(bx - 5, bx + 6):
            edge = x in (bx - 5, bx + 5)
            L.put(x, y, OUTLINE if edge else GLOW[0] if abs(x - bx) < 3 and by - 23 < y < by - 17 else GLOW[1])
    for y in range(by - 30, by - 25):
        half = 7 - (by - 25 - y)
        for x in range(bx - half - 1, bx + half + 2):
            L.put(x, y, SNOW[3] if y < by - 28 else STONE[1])


def front_bank(F):
    """The bank's top along the front edges, a little over the ice's edge."""
    for y in range(H):
        for x in range(W):
            u, v = floor_of(x, y)
            front = u > S or v > S
            out = max(u - S, v - S)
            if front and -2 < out <= 9 and min(u, v) > -10:
                h = hashed(x, y, 2)
                F.put(x, y, SNOW[3] if out <= 4 or h < 40 else SNOW[2])
            elif front and -4 < out <= -2 and min(u, v) > -10:
                F.put(x, y, SNOW[2])


def cut(layers):
    tiles, index, maps = [], {}, []
    for L in layers:
        rgba = np.zeros((H, W, 4), np.uint8)
        rgba[..., :3] = L.rgb
        rgba[..., 3] = np.where(L.alpha, 255, 0)
        rgba[~L.alpha] = 0
        m = []
        for ty in range(H // T):
            row = []
            for tx in range(W // T):
                pic = rgba[ty * T:(ty + 1) * T, tx * T:(tx + 1) * T]
                if not pic[..., 3].any():
                    row.append(0)
                    continue
                key = pic.tobytes()
                if key not in index:
                    index[key] = len(tiles)
                    tiles.append(pic.copy())
                row.append(index[key] + 1)
            m.append(row)
        maps.append(m)
    return tiles, maps


def write(out, tiles, maps):
    cols = 16
    rows_n = (len(tiles) + cols - 1) // cols
    img = np.zeros((rows_n * T, cols * T, 4), np.uint8)
    for i, pic in enumerate(tiles):
        y, x = (i // cols) * T, (i % cols) * T
        img[y:y + T, x:x + T] = pic
    Image.fromarray(img, "RGBA").save(os.path.join(out, "frozen_pond_tiles.png"))
    (bg,) = maps
    tw, th = W // T, H // T
    first_col = 1 + len(tiles)
    m = ET.Element("map", {
        "version": "1.8", "tiledversion": "1.8.0", "orientation": "orthogonal", "renderorder": "right-down",
        "width": str(tw), "height": str(th), "tilewidth": str(T), "tileheight": str(T), "infinite": "0",
        "nextlayerid": "5", "nextobjectid": "1",
    })
    mp = ET.SubElement(m, "properties")
    for k, v in (("music", "ice_waltz"), ("room_id", "frozen_pond"), ("title", "The frozen pond"),
                 ("backdrop", "#1c2438")):
        rooms.prop(mp, k, v)
    ts = ET.SubElement(m, "tileset", {"firstgid": "1", "name": "frozen_pond_tiles", "tilewidth": str(T),
                                      "tileheight": str(T), "tilecount": str(len(tiles)), "columns": str(cols)})
    ET.SubElement(ts, "image", {"source": "frozen_pond_tiles.png", "width": str(cols * T), "height": str(rows_n * T)})
    ET.SubElement(m, "tileset", {"firstgid": str(first_col), "source": "../../engine/blutmond_collision.tsx"})
    # A floor under everything: the skater never touches it (the minigame moves the player), but
    # without the minigame (an engine that has none) the player stands rather than falls.
    solid = [[first_col + 1 if y == th - 1 else 0 for x in range(tw)] for y in range(th)]
    for lid, name, data, extra in ((1, "background", bg, None), (3, "collision", solid, {"opacity": "0.5"})):
        a = {"id": str(lid), "name": name, "width": str(tw), "height": str(th)}
        if extra:
            a.update(extra)
        layer = ET.SubElement(m, "layer", a)
        rooms.prop(ET.SubElement(layer, "properties"), "role", name)
        ET.SubElement(layer, "data", {"encoding": "csv"}).text = rooms.csv(data)
    og = ET.SubElement(m, "objectgroup", {"id": "4", "name": "objects"})
    rooms.prop(ET.SubElement(og, "properties"), "role", "objects")
    rink = [("size", S), ("gold", 20), ("silver", 28), ("flag", "PondSkated"),
            # Where the player goes when they leave (B on the result or before the start): the
            # riverside of Mitsuki's search, standing on its path.
            ("exit_room", "riverside"), ("exit_x", 240), ("exit_y", 128),
            # What the minigame says (translated: lang/*.bmlang).
            ("text_gates", "Gates"), ("text_time", "Time"), ("text_best", "Best"),
            ("text_start", "A: start  B: leave"), ("text_again", "A: again  B: leave"),
            ("text_done", "Finished!"), ("text_new", "A new best!"), ("text_go", "Go!"),
            ("text_gold", "Gold"), ("text_silver", "Silver"), ("text_bronze", "Bronze")]
    objects = [("PlayerStart", "start", START[0], START[1], True, [("facing", "right")]),
               ("SkateRink", "rink", OX, OY, True, rink)]
    for i, ((x, y), along, width) in enumerate(GATES):
        objects.append(("SkateGate", "gate_%d" % (i + 1), x, y, True, [("order", i + 1), ("along", along), ("width", width)]))
    for i, ((x, y), r) in enumerate(ROCKS):
        objects.append(("SkateRock", "rock_%d" % (i + 1), x, y, True, [("radius", r)]))
    oid = 1
    for otype, name, x, y, point, props in objects:
        o = ET.SubElement(og, "object", {"id": str(oid), "name": name, "type": otype, "x": str(x), "y": str(y)})
        if point:
            ET.SubElement(o, "point")
        if props:
            pp = ET.SubElement(o, "properties")
            for k, v in props:
                rooms.prop(pp, k, v)
        oid += 1
    m.set("nextobjectid", str(oid))
    ET.indent(m, " ")
    ET.ElementTree(m).write(os.path.join(out, "frozen_pond.tmx"), encoding="UTF-8", xml_declaration=True)


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "assets", "mitsuki", "pond")
    os.makedirs(out, exist_ok=True)
    random.seed(5)
    bg = Layer()
    ground(bg)
    front_bank(bg)
    for (x, y), r in ROCKS:
        rock(bg, x, y, r)
    # Back to front, so that nearer pines cover farther ones.
    for bx, by, h in sorted(PINES, key=lambda p: p[1]):
        pine(bg, bx, by, h)
    for x, y in LANTERNS:
        lantern(bg, x, y)
    tiles, maps = cut([bg])
    write(out, tiles, maps)
    print("frozen_pond: %d tiles of 16 x 16" % len(tiles))


if __name__ == "__main__":
    main()
