# SPDX-License-Identifier: BSD-2-Clause OR MIT
"""Mitsuki on skates, for the skating minigame on the frozen pond (docs/plans/skating.md): her
model (assets/mitsuki/mitsuki.py) with blades under her boots, seen from above at the rink's
angle (isometric 2:1: the camera 30 degrees down), in the directions the skater faces.

The engine draws it in place of her figure while she skates (src/world/skate.c: the sprite
"<character>_skate"), by the skater's heading: 8 ways, 5 of them drawn (the others are those
mirrored): s (toward the viewer), se, e, ne, n (away). A heading h (256 a turn, 0 along the
floor's u: down and right on the screen) is a camera yaw of 45 + h * 360 / 256 degrees about
her (yaw 0: her right side seen, facing right; 90: from the front). Her poses: gliding, pushing
off with the right foot and with the left, the hop of a kick, braking (the blades turned in).

  python3 tools/sprite3d/make_sprite.py assets/mitsuki/pond/skater.py \\
      --layout assets/mitsuki/pond/skater_layout.bmsprite --sink 2 --out assets/mitsuki/pond \\
      --name mitsuki_skate --preview mitsuki_skate_x4.png

and then sources/mitsuki_skate.* moved up to assets/mitsuki/pond (one sheet, no figure).
"""

import math
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import mitsuki  # noqa: E402

PITCH = 30.0
# The directions drawn: their names (the animations' suffixes) and camera yaws.
DIRS = (('s', 90.0), ('se', 45.0), ('e', 0.0), ('ne', -45.0), ('n', -90.0))
KINDS = ('glide', 'push_r', 'push_l', 'hop', 'brake')
BLADE = 0.9         # a blade's height under the boot's sole
THIGH, SHIN, SOLE = 4.9, 4.8, 1.5   # hip to knee, knee to ankle, ankle to the sole (mitsuki.py)


def skates(r):
    """A blade under each boot: a thin runner, a little longer than the boot, on two posts."""
    for s, y in mitsuki.SIDES:
        r.box('ankle_' + s, 'blade', (0.9, 1.15 * y, 0.2 - BLADE), (4.0, 0.3, 0.4), group='skates')
        for x in (-0.3, 2.0):
            r.box('ankle_' + s, 'blade', (x, 1.15 * y, (0.4 - BLADE) / 2), (0.3, 0.3, BLADE - 0.4), group='skates')
        r.box('ankle_' + s, 'blade', (3.0, 1.15 * y, 0.35 - BLADE), (0.3, 0.3, 0.5), rot=(0, -35, 0), group='skates')


def _angle(v):
    return (v, 0) if isinstance(v, (int, float)) else (v[0], v[1])


def grounded(joints):
    """How far her root goes up or down so the lower blade stands on the ice (its bottom on the
    ground, z 0): the legs' joints followed down (swing about the side, spread out to the side);
    standing straight that is the blade's height, bent knees take her lower."""
    low = 0.0
    for s in ('R', 'L'):
        hip, spread = _angle(joints.get('hip_' + s, 0))
        knee = _angle(joints.get('knee_' + s, 0))[0]
        ankle = _angle(joints.get('ankle_' + s, 0))[0]
        c = math.cos(math.radians(spread))
        drop = (THIGH * math.cos(math.radians(hip)) + SHIN * math.cos(math.radians(hip + knee)) +
                SOLE * math.cos(math.radians(hip + knee + ankle))) * c
        low = max(low, drop)
    return BLADE + low - (THIGH + SHIN + SOLE)


def poses():
    """The five poses (KINDS), as joints."""
    flow = dict(hair=-18, hair_end=-8, scarf=-28)
    glide = dict(spine=-14, head=10, hip_R=(22, -4), knee_R=-38, ankle_R=16, hip_L=(22, 4), knee_L=-38, ankle_L=16,
                 shoulder_R=(12, -26), elbow_R=24, shoulder_L=(12, 26), elbow_L=24, **flow)
    # Pushing off with the right foot: it goes out and back, the leg straight; she rides the
    # left, bent; the right arm swings forward, the left back.
    push_r = dict(spine=-22, head=14, hip_R=(-18, -32), knee_R=-6, ankle_R=-10, hip_L=(34, 4), knee_L=-56, ankle_L=22,
                  shoulder_R=(40, -12), elbow_R=36, shoulder_L=(-34, 14), elbow_L=20, hair=-24, hair_end=-12, scarf=-36)
    push_l = mitsuki.mirror(mitsuki.pose(**push_r))['joints']
    hop = dict(spine=-10, head=6, hip_R=(56, -6), knee_R=-78, ankle_R=20, hip_L=(46, 6), knee_L=-66, ankle_L=18,
               shoulder_R=(70, -34), elbow_R=18, shoulder_L=(70, 34), elbow_L=18, hair=8, hair_end=4, scarf=-10)
    # Braking: the blades turned in and pushed apart, leaning back, the arms forward for balance.
    brake = dict(spine=8, head=-4, hip_R=(14, -26, 22), knee_R=-34, ankle_R=12, hip_L=(14, 26, -22), knee_L=-34, ankle_L=12,
                 shoulder_R=(52, -34), elbow_R=14, shoulder_L=(52, 34), elbow_L=14, hair=6, hair_end=2, scarf=8)
    return {'glide': glide, 'push_r': push_r, 'push_l': push_l, 'hop': hop, 'brake': brake}


def build(Rig):
    r = mitsuki.model(Rig, 'mitsuki_skate')
    r.view = dict(r.view, pitch=PITCH)
    skates(r)
    ps = poses()
    for kind in KINDS:
        for name, yaw in DIRS:
            p = mitsuki.pose(view=(yaw, PITCH), show=('skates',) + (('far_eye',) if yaw > 20 else ()), **ps[kind])
            joints = dict(mitsuki.IDLE)
            joints.update(ps[kind])
            p['root'] = (0, 0, grounded(joints))
            r.pose(**p)
    return r
