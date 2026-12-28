# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Snap-fit case for the IoT Uni-Stick V2.2 dongle (ESP-12F module, USB-A plug). Two shells, no screws.

Usage: python case.py OUTDIR     (needs: pip install manifold3d numpy)
Writes case_bottom.stl and case_top.stl (print both flat side down, no supports).

Dimensions and where each comes from:
  BOARD_L x BOARD_W  23.5 x 19.0 mm  board outline, Edge_Cuts gerber of dudanov/iot-uni-dongle (jlcpcb/single)
  ANT_OVER           7.0 mm          module antenna past the board edge: README footprint 30.5 mm minus board 23.5 mm
  INNER_H            10.5 mm         owner: 4.5 mm plug height plus about 3 mm per half
  PLUG_W             12.0 mm         USB-A plug width
  WALL_TB            1.5 mm          top and bottom wall (owner)
  LED_X, LED_Y       6.3, 17.0 mm    module LED, measured from a photo of the stick (about +-1 mm), hence the 3 mm hole
"""
import struct
import sys

import numpy as np
from manifold3d import Manifold

BOARD_L, BOARD_W, ANT_OVER = 23.5, 19.0, 7.0
INNER_H = 10.5
PLUG_W, PLUG_H = 12.0, 4.5
CLR = 0.3            # clearance around the board
PLUG_CLR = 0.2       # clearance around the plug
WALL_TB = 1.5
WALL_S = 1.6         # side wall; the inner half of it forms the snap lip
LIP_T = 0.8          # lip thickness (inner part of the side wall)
LIP_H = 1.5          # lip height above the split
LIP_GAP = 0.2        # sliding clearance between lip and top shell
RIDGE = 0.3          # snap ridge on the lip
RIDGE_L = 4.0        # snap ridge length (two per long side)
LED_X, LED_Y, LED_D = 6.3, 17.0, 3.0

L_IN = ANT_OVER + BOARD_L + 2 * CLR
W_IN = BOARD_W + 2 * CLR
L = L_IN + 2 * WALL_S
W = W_IN + 2 * WALL_S
H = INNER_H + 2 * WALL_TB
SPLIT = WALL_TB + INNER_H / 2      # the plug is centred on the split


def box(x, y, z, dx, dy, dz):
    return Manifold.cube([dx, dy, dz]).translate([x, y, z])


def cyl(x, y, z, d, h):
    return Manifold.cylinder(h, d / 2, d / 2, 48).translate([x, y, z])


def cavity():
    return box(WALL_S, WALL_S, WALL_TB, L_IN, W_IN, INNER_H)


def plug_cut():
    pw, ph = PLUG_W + 2 * PLUG_CLR, PLUG_H + 2 * PLUG_CLR
    return box(L - WALL_S - 0.01, (W - pw) / 2, SPLIT - ph / 2, WALL_S + 0.02, pw, ph)


def ridge_positions():
    # two ridges on each long side, at a quarter and three quarters of the length
    return [L * 0.25 - RIDGE_L / 2, L * 0.75 - RIDGE_L / 2]


def bottom():
    shell = box(0, 0, 0, L, W, SPLIT) - cavity()
    # lip: inner part of the side wall, rising above the split
    lip_outer = box(WALL_S - LIP_T, WALL_S - LIP_T, SPLIT, L_IN + 2 * LIP_T, W_IN + 2 * LIP_T, LIP_H)
    lip = lip_outer - box(WALL_S, WALL_S, SPLIT - 0.01, L_IN, W_IN, LIP_H + 0.02)
    part = shell + lip
    for x in ridge_positions():
        for y in (WALL_S - LIP_T - RIDGE, WALL_S + W_IN + LIP_T):
            part = part + box(x, y, SPLIT + LIP_H / 2 - 0.4, RIDGE_L, RIDGE, 0.8)
    return part - plug_cut()


def top():
    shell = box(0, 0, SPLIT, L, W, H - SPLIT) - cavity()
    # pocket for the lip: remove the inner part of the wall for the lip height
    pocket = box(WALL_S - LIP_T - LIP_GAP, WALL_S - LIP_T - LIP_GAP, SPLIT - 0.01,
                 L_IN + 2 * (LIP_T + LIP_GAP), W_IN + 2 * (LIP_T + LIP_GAP), LIP_H + LIP_GAP + 0.01)
    part = shell - pocket
    # snap windows the ridges click into (through the remaining outer wall)
    for x in ridge_positions():
        for y in (-0.01, W - (WALL_S - LIP_T - LIP_GAP) - 0.01):
            part = part - box(x - 0.2, y, SPLIT + LIP_H / 2 - 0.5, RIDGE_L + 0.4,
                              WALL_S - LIP_T - LIP_GAP + 0.02, 1.0)
    # LED hole through the top wall
    part = part - cyl(WALL_S + CLR + LED_X, WALL_S + CLR + LED_Y, H - WALL_TB - 0.01, LED_D, WALL_TB + 0.02)
    return part - plug_cut()


def write_stl(m, path, flip=False):
    mesh = m.to_mesh()
    v = np.asarray(mesh.vert_properties)[:, :3].astype(np.float64)
    t = np.asarray(mesh.tri_verts)
    if flip:  # print the top shell outer face down
        v = v * np.array([1, -1, -1]) + np.array([0, W, H])
    with open(path, 'wb') as f:
        f.write(b'Mini Split Buddy case'.ljust(80, b' '))
        f.write(struct.pack('<I', len(t)))
        for a, b, c in t:
            p0, p1, p2 = v[a], v[b], v[c]
            n = np.cross(p1 - p0, p2 - p0)
            ln = np.linalg.norm(n)
            n = n / ln if ln else n
            f.write(struct.pack('<12fH', *n, *p0, *p1, *p2, 0))


if __name__ == '__main__':
    out = sys.argv[1] if len(sys.argv) > 1 else '.'
    b, t = bottom(), top()
    write_stl(b, f'{out}/case_bottom.stl')
    write_stl(t, f'{out}/case_top.stl', flip=True)
    print(f'outer {L:.1f} x {W:.1f} x {H:.1f} mm; bottom volume {b.volume():.0f} mm3, top {t.volume():.0f} mm3; '
          f'genus {b.genus()} / {t.genus()}')
