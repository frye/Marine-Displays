#!/usr/bin/env python3
"""Generate the snap-rim wall enclosure STLs. Requires manifold3d and numpy."""

import argparse
from pathlib import Path
import struct

from manifold3d import CrossSection, Error, Manifold
import numpy as np

HALF = 60           # Square outline, 120 mm.
CORNER = 6
WALL = 2.6
SEAM = 24.5         # Bezel face to the front's rear edge.
PLATE = 3.5
SPACER = 9.5        # Extra rim depth on the center-connector backplate.
EPS = 0.02
FACE = 2.8
MOUNT_Z = 12        # Display mounting standoffs, from the Waveshare 3D model.
BUTTON_Z = 9.5
BUTTON_Y = (27.4, 20.19, 12.98)
SWITCH_X = 41.8
DISPLAY_SCREWS = tuple((x, y) for x in (-33.25, 33.25) for y in (-34.25, 34.25))

# Keepouts, measured from the glass face. Board values come from the Waveshare
# V4 drawing and 3D model; the terminal block and components are conservative.
GLASS, PCB_BACK, COMPONENTS, TERMINAL_TOP = 3.2, 8.0, 13.0, 21.5
CONNECTOR_CLEAR = 1.0   # Radial room around the connector body.
WIRE_BEND = 8.0         # Room for the pigtail wires to turn beyond the body.

VARIANTS = {"corner": 0, "center": SPACER}


def box(x0, x1, y0, y1, z0, z1):
    return Manifold.cube((x1 - x0, y1 - y0, z1 - z0)).translate((x0, y0, z0))


def prism(x0, x1, profile):
    """Extrude a convex (y, z) profile along X."""
    return Manifold.hull_points([(x, y, z) for x in (x0, x1) for y, z in profile])


def round_rect(size, radius):
    return CrossSection.square((size - 2 * radius, size - 2 * radius), True).offset(radius, quality=48)


def outline(inset=0):
    return round_rect(2 * (HALF - inset), max(0.5, CORNER - inset))


def layer(section, z0, z1):
    return section.extrude(z1 - z0).translate((0, 0, z0))


def bore(x, y, z0, z1, diameter, end_diameter=None):
    return Manifold.cylinder(z1 - z0, diameter / 2, (end_diameter or diameter) / 2, 48).translate((x, y, z0))


def x_bore(x0, x1, y, z, diameter):
    return bore(0, 0, 0, x1 - x0, diameter).rotate((0, 90, 0)).translate((x0, y, z))


def connector_xy(variant, body):
    if variant == "center":
        return 0.0, 0.0
    # Lower corner away from the buttons, clear of the board and its mounting lands.
    c = HALF - WALL - body / 2 - CONNECTOR_CLEAR
    return -c, -c


def front_part():
    front = layer(outline(), 0, FACE) + layer(outline() - outline(WALL), FACE - EPS, SEAM)
    # The display drops in from the front and seats on four rear screw lands.
    for x, y in DISPLAY_SCREWS:
        if x < 0 and y < 0:
            # Run this land down to the bottom wall so the connector corner stays open.
            front += box(x - 1.8, x + 1.8, -(HALF - WALL + 0.6), y, MOUNT_Z, MOUNT_Z + 3.4)
        else:
            sign = 1 if x > 0 else -1
            front += box(*sorted((x, sign * (HALF - WALL + 0.6))), y - 1.8, y + 1.8, MOUNT_Z, MOUNT_Z + 3.4)
        front += bore(x, y, MOUNT_Z, MOUNT_Z + 3.4, 7)
    # Short stop collars leave the switch end of each replaceable plunger exposed.
    for y in BUTTON_Y:
        front += x_bore(SWITCH_X, HALF - 0.4, y, BUTTON_Z, 5.2)
    front -= layer(round_rect(84.9, 0.8), -EPS, FACE + EPS)
    for x, y in DISPLAY_SCREWS:
        front -= bore(x, y, MOUNT_Z - EPS, MOUNT_Z + 3.4 + EPS, 2.9)
    for y in BUTTON_Y:
        front -= x_bore(SWITCH_X - EPS, HALF + EPS, y, BUTTON_Z, 2.7)
    # Screwdriver slot under the bottom edge, at the seam.
    front -= box(-4, 4, -HALF - EPS, -HALF + WALL + EPS, SEAM - 1.8, SEAM + EPS)
    return front


def snap_profile(face, b0, depth):
    # Shallow lead-in, then a 45-degree release face so a screwdriver can pry it off.
    return ((face - 0.3, b0), (face, b0), (face + depth, b0 + 1.4 * depth),
            (face + depth, b0 + 2.0 * depth), (face, b0 + 3.4 * depth), (face - 0.3, b0 + 3.4 * depth))


def snap_rim(front, length=10, thickness=1.4, depth=0.6):
    """Flexible snap strips along each wall, plus matching hidden grooves in the front."""
    flex = Manifold()
    face = HALF - WALL - 0.2
    b0 = SEAM - length + 0.5
    for angle, span in ((0, 36), (180, 36), (90, 30), (270, 30)):
        arm = box(-span, span, face - thickness, face, SEAM - length, SEAM + EPS)
        barb = prism(-span, span, snap_profile(face, b0, depth))
        groove = box(-span - 0.4, span + 0.4, HALF - WALL - EPS, HALF - WALL + depth + 0.3,
                     b0 - 0.2, b0 + 3.4 * depth + 0.05)
        front -= groove.rotate((0, 0, angle))
        flex += (arm + barb).rotate((0, 0, angle))
    # Leave a gap in the bottom strip for the display land that runs down to the wall.
    x, _ = DISPLAY_SCREWS[0]
    flex -= box(x - 2.4, x + 2.4, -HALF, -HALF + WALL + 3, MOUNT_Z - 1, MOUNT_Z + 4.4)
    return front, flex


def wall_screws():
    y = HALF - 14
    return (-40, y), (40, y), (40, -y), (-12, -y)


def backplate(variant, hole, body):
    spacer = VARIANTS[variant]
    inner = SEAM + spacer
    back = layer(outline(), inner, inner + PLATE)
    # The snap strips root on a ledge just inside the rim.
    back += layer(outline() - outline(WALL + 2.0), SEAM, inner + EPS)
    # Wall screws are hidden behind the bezel; heads sit below the plate's inner face.
    for x, y in wall_screws():
        back -= bore(x, y, inner - EPS, inner + PLATE + EPS, 4.5)
        back -= bore(x, y, inner - EPS, inner + 2.2, 8.6, 4.5)
    back -= bore(*connector_xy(variant, body), inner - EPS, inner + PLATE + EPS, hole)
    return back


def keepouts(variant, body, length):
    """Spaces that must stay empty: display, terminal block and wiring, connector body and wire turn."""
    inner = SEAM + VARIANTS[variant]
    x, y = connector_xy(variant, body)
    space = body + 2 * CONNECTOR_CLEAR
    return {
        "display glass": box(-42.1, 42.1, -42.1, 42.1, FACE, GLASS),
        "display board": box(-37.25, 37.25, -38.25, 38.25, GLASS, PCB_BACK),
        "board components": box(-30, 30, -30, 30, PCB_BACK, COMPONENTS),
        "terminal block": box(-21, 21, -41, -20, PCB_BACK, TERMINAL_TOP),
        "terminal wiring": box(-21, 21, -53, -41, PCB_BACK, TERMINAL_TOP),
        "connector body": bore(x, y, inner - length, inner - EPS, space),
        "connector wire turn": bore(x, y, inner - length - WIRE_BEND, inner - length, space),
    }


def check(variant, front, back, rigid, body, length):
    def overlap(part, z=0):
        return (front.translate((0, 0, z)) ^ part).volume()

    if overlap(back) > 0.01:
        raise ValueError(f"{variant}: front and backplate overlap")
    if overlap(back, z=-1.0) < 0.3:
        raise ValueError(f"{variant}: front is not retained")
    for step in range(31):
        if overlap(rigid, z=-step / 2) > 0.01:
            raise ValueError(f"{variant}: push-on path binds")
    space = keepouts(variant, body, length)
    for name, region in space.items():
        for part_name, part in (("front", front), ("backplate", back)):
            if (part ^ region).volume() > 0.01:
                raise ValueError(f"{variant}: {part_name} intrudes on {name}")
    board = space["display board"] + space["board components"] + space["terminal block"] + space["terminal wiring"]
    for name in ("connector body", "connector wire turn"):
        if (space[name] ^ board).volume() > 0.01:
            raise ValueError(f"{variant}: {name} hits the display or its wiring")


def mirrored(part):
    # Looking at the bezel from negative Z with +Y up, the viewer's right is -X.
    return part.mirror((1, 0, 0))


def build(hole, body, length):
    front, flex = snap_rim(front_part())
    parts = {}
    for variant in VARIANTS:
        rigid = backplate(variant, hole, body)
        back = rigid + flex
        check(variant, front, back, rigid, body, length)
        parts[variant] = mirrored(back)
    return mirrored(front), parts


def plunger():
    # Outer end down in print coordinates. Sand the switch end to set free play.
    shaft = HALF - SWITCH_X + 1.05
    return bore(0, 0, 0, shaft + 0.1, 2.35) + bore(0, 0, shaft, shaft + 0.97, 4.2) + bore(0, 0, shaft + 0.9, shaft + 1.75, 2.0)


def fit_gauge(hole):
    plate = box(0, 65, 0, 24, 0, 3.5)
    for x, diameter in ((11, 12.3), (32.5, 15.9), (54, hole)):
        plate -= bore(x, 12, -EPS, 3.5 + EPS, diameter)
    return plate


def save_stl(path, solid):
    if solid.status() != Error.NoError or len(solid.decompose()) != 1 or solid.volume() <= 0:
        raise ValueError(f"{path.name} is not a single printable solid")
    mesh = solid.to_mesh()
    xyz = mesh.vert_properties[:, :3][mesh.tri_verts]
    cross = np.cross(xyz[:, 1] - xyz[:, 0], xyz[:, 2] - xyz[:, 0])
    area = np.linalg.norm(cross, axis=1)
    normals = np.divide(cross, area[:, None], out=np.zeros_like(cross), where=area[:, None] > 0)
    records = np.zeros(len(xyz), dtype=[("normal", "<f4", (3,)), ("xyz", "<f4", (3, 3)), ("attr", "<u2")])
    records["normal"], records["xyz"] = normals, xyz
    with path.open("wb") as stream:
        stream.write(b"Marine Displays wall enclosure".ljust(80, b"\0"))
        stream.write(struct.pack("<I", len(records)))
        stream.write(records.tobytes())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--connector-hole", type=float, default=16.3, help="Panel bore in mm")
    parser.add_argument("--connector-body", type=float, default=20, help="Body diameter inside the case, mm")
    parser.add_argument("--connector-length", type=float, default=12, help="Body length inside the case, mm")
    parser.add_argument("--output", type=Path, default=Path(__file__).parent / "print")
    args = parser.parse_args()
    if not 11 <= args.connector_hole <= 17:
        parser.error("connector bore must be between 11 and 17 mm")
    front, backs = build(args.connector_hole, args.connector_body, args.connector_length)
    args.output.mkdir(parents=True, exist_ok=True)
    save_stl(args.output / "front.stl", front)
    for variant, back in backs.items():
        depth = SEAM + VARIANTS[variant] + PLATE
        save_stl(args.output / f"backplate-{variant}-connector.stl", back.rotate((180, 0, 0)).translate((0, 0, depth)))
    save_stl(args.output / "button-plunger-print-3.stl", plunger())
    save_stl(args.output / "connector-fit-gauge.stl", fit_gauge(args.connector_hole))


if __name__ == "__main__":
    main()
