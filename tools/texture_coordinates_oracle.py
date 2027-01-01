"""The independent oracle of the per-map texture coordinates: the UV transform and the box, sphere
and tube projections of Aether README, Texture metadata, as the shaders evaluate them
(`textureCoordinates` in shaders/gpu_types.slang).

Two references, neither written from the shader:

* the Blender source of build c90c5498ec8d: Cycles' kernel - `texco_remap_square`,
  `svm_node_tex_image_mapping` and `svm_node_tex_image_box` in intern/cycles/kernel/svm/image.h,
  `map_to_sphere` / `map_to_tube` in intern/cycles/util/math_float3.h - transcribed in Blender's
  Z-up object space (`project_blender`); EEVEE's shaders (gpu_shader_material_tex_image.bsl.hh)
  carry the same formulas. Aether is Y-up, Blender (x, y, z) is Aether (x, z, -y), and the engine
  samples the first row of an image at v = 0 where Blender samples it at v = 1 (the V flip of the
  OBJ export), so the engine's lookup is Blender's with v -> 1 - v. The script proves for every
  case and a dense grid of points and normals that the Aether-axis form the shader implements
  (`project_aether`) equals that conversion (`check_axis_conversion`);
* a Blender render: Blender 5.4.0 Alpha (c90c5498ec8d), Cycles on the CPU, renders a unit cube
  spanning [0, 1]^3 in object space (flat shaded, identity transform) with a 4x4 Non-Color image
  whose red channel codes the cell, k = column + 4 * (v cell from the bottom), through an OpenPBR
  node as a pure emitter; three orthographic cameras frame the top (+Z), front (-Y) and right (+X)
  faces, 64x64 pixels, one sample, closest interpolation. The cell at the center of the probe
  pixels is read from the render. `BLENDER_RENDER_PROBES` holds the 128 probes that do not lie on
  a tile seam as (projection, face, i, j, column, row, k): (i, j) names the pixel, (column, row)
  the texel of the file Blender sampled (row 0 first) and k its value. The script checks that
  `project_blender` reproduces the rendered cell (the source formula is what Blender renders) and
  that `project_aether` lands on the same texel of the file (the engine is what Blender renders);
  the GPU test checks the shipped shader function on the same probes.

The tube on the top face is the one probe set left out: Blender's tube v is the object-space
z, 1.0 on that whole face, an exact tile seam where REPEAT wraps to v = 0 and the two renderers'
closest filters pick different edge rows (a sampler convention, measure zero); under linear
filtering both give the same 50/50 blend there.

Run as a test (`python tools/texture_coordinates_oracle.py`): it checks the axis conversion on
every case and the grid, the Blender render probes against both references, and fails when the
emitted header differs from the committed one, so the committed oracle cannot drift.
"""

from __future__ import annotations

import math
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "tests" / "fixtures" / "texture_coordinates_oracle.inc"

UV, BOX, SPHERE, TUBE = "uv", "box", "sphere", "tube"
TWO_PI = 2.0 * math.pi


def normalize(v):
    length = math.sqrt(sum(c * c for c in v))
    return tuple(c / length for c in v)


def blender_to_aether(p):
    """Blender (x, y, z) -> Aether (x, z, -y)."""
    x, y, z = p
    return (x, z, -y)


def project_blender(projection, p_b, n_b, blend=0.0):
    """Cycles c90c5498ec8d in Blender's Z-up object space, transcribed: the (u, v) the Image Texture node
    samples, v counted from the bottom row of the image. `blend` is the node's projection_blend; the
    oracle covers the default 0 only (a blend is not exported). Returns ((u, v), degenerate), the flag
    set where Cycles returns (0, 0) for a point with no direction (the center, the axis)."""
    if projection == UV:
        raise ValueError("the uv projection has no object-space formula")
    if projection in (SPHERE, TUBE):
        # svm_node_tex_image_mapping (image.h:50-61): sphere and tube remap the vector first.
        co = (p_b[0] - 0.5) * 2.0, (p_b[1] - 0.5) * 2.0, (p_b[2] - 0.5) * 2.0  # texco_remap_square, image.h:45-48
        if projection == SPHERE:
            # map_to_sphere, math_float3.h:808-826
            norm2 = co[0] * co[0] + co[1] * co[1] + co[2] * co[2]
            if not norm2 > 0.0:
                return (0.0, 0.0), True
            u = 0.0 if co[0] == 0.0 and co[1] == 0.0 else 0.5 - math.atan2(co[0], co[1]) / TWO_PI
            v = 1.0 - math.acos(max(-1.0, min(1.0, co[2] / math.sqrt(norm2)))) / math.pi  # safe_acosf
            return (u, v), False
        # map_to_tube, math_float3.h:792-806
        length = math.sqrt(co[0] * co[0] + co[1] * co[1])
        if not length > 0.0:
            return (0.0, 0.0), True
        return (0.5 - math.atan2(co[0] / length, co[1] / length) / TWO_PI, (co[2] + 1.0) * 0.5), False
    # svm_node_tex_image_box, image.h:86-187: the object-space shading normal picks one plane.
    nx, ny, nz = (abs(c) for c in n_b)
    total = nx + ny + nz
    weight = [0.0, 0.0, 0.0]
    limit = 0.5 * (1.0 + blend)
    if total == 0.0:
        weight[0] = 1.0  # N / 0 is NaN in Cycles: every test is false, the desperate mode below picks X
    else:
        nx, ny, nz = nx / total, ny / total, nz / total
        if nx > limit * (nx + ny) and nx > limit * (nx + nz):
            weight[0] = 1.0
        elif ny > limit * (nx + ny) and ny > limit * (ny + nz):
            weight[1] = 1.0
        elif nz > limit * (nx + nz) and nz > limit * (ny + nz):
            weight[2] = 1.0
        elif blend > 0.0:
            raise ValueError("the oracle covers the default projection_blend of 0 only")
        else:
            weight[0] = 1.0  # image.h:152-155, "Desperate mode, no valid choice anyway, fall back to one side."
    lookups = []
    if weight[0] > 0.0:  # image.h:165-169
        lookups.append((1.0 - p_b[1] if n_b[0] < 0.0 else p_b[1], p_b[2]))
    if weight[1] > 0.0:  # image.h:170-174
        lookups.append((1.0 - p_b[0] if n_b[1] > 0.0 else p_b[0], p_b[2]))
    if weight[2] > 0.0:  # image.h:175-179
        lookups.append((1.0 - p_b[1] if n_b[2] > 0.0 else p_b[1], p_b[0]))
    assert len(lookups) == 1, lookups
    return lookups[0], False


def project_aether(projection, p, n):
    """The same in Aether's Y-up object space with v counted from the first row of the image (what the
    shader implements, Aether README, Texture metadata). Blender's (0, 0) for a point without a
    direction passes through as it is."""
    c = (2.0 * p[0] - 1.0, 2.0 * p[1] - 1.0, 2.0 * p[2] + 1.0)  # texco_remap_square in Aether axes
    longitude = 0.5 - math.atan2(c[0], -c[2]) / TWO_PI  # atan2(co.x, co.y) with co.y = -c.z
    if projection == UV:
        raise ValueError("the uv projection has no object-space formula")
    if projection == SPHERE:
        norm2 = c[0] * c[0] + c[1] * c[1] + c[2] * c[2]
        if not norm2 > 0.0:
            return 0.0, 0.0
        u = 0.0 if c[0] == 0.0 and c[2] == 0.0 else longitude
        return u, math.acos(max(-1.0, min(1.0, c[1] / math.sqrt(norm2)))) / math.pi  # 1 - (1 - acos / pi)
    if projection == TUBE:
        length = math.sqrt(c[0] * c[0] + c[2] * c[2])
        if not length > 0.0:
            return 0.0, 0.0
        return longitude, 1.0 - p[1]  # (co.z + 1) / 2 = Blender z = p.y, flipped
    # The plane by the dominant component of |n|: Blender X, then Y, then Z, else X; Blender X, Y, Z
    # are Aether x, -z, y. Blender's v (co.z = p.y, or co.x = p.x) is flipped.
    ax, ay, az = (abs(v) for v in n)
    if ax > az and ax > ay:  # Blender X: (N.x < 0 ? 1 - co.y : co.y, co.z) with co.y = -p.z
        return ((1.0 + p[2]) if n[0] < 0.0 else -p[2]), 1.0 - p[1]
    if az > ax and az > ay:  # Blender Y: (N.y > 0 ? 1 - co.x : co.x, co.z) with N.y = -n.z
        return ((1.0 - p[0]) if n[2] < 0.0 else p[0]), 1.0 - p[1]
    if ay > ax and ay > az:  # Blender Z: (N.z > 0 ? 1 - co.y : co.y, co.x) with co.y = -p.z
        return ((1.0 + p[2]) if n[1] > 0.0 else -p[2]), 1.0 - p[0]
    return ((1.0 + p[2]) if n[0] < 0.0 else -p[2]), 1.0 - p[1]  # the desperate mode: X


def engine_lookup(projection, p, n, uv=(0.0, 0.0)):
    """The Aether-axis lookup for the shader-level API the cases use (uv for the uv projection)."""
    if projection == UV:
        return uv
    return project_aether(projection, p, n)


def transform(scale, rotation_deg, translation, p):
    """p' = translation + Rot(rotation) * (scale * p), counter-clockwise in UV space."""
    s = (scale[0] * p[0], scale[1] * p[1])
    theta = math.radians(rotation_deg)
    c, sn = math.cos(theta), math.sin(theta)
    return (translation[0] + s[0] * c - s[1] * sn, translation[1] + s[0] * sn + s[1] * c)


class Case:
    def __init__(self, name, *, scale=(1.0, 1.0), rotation=0.0, translation=(0.0, 0.0), projection=UV,
                 uv=(0.0, 0.0), position=(0.0, 0.0, 0.0), normal=(0.0, 1.0, 0.0), without_object_space=False):
        self.name = name
        self.scale, self.rotation, self.translation, self.projection = scale, rotation, translation, projection
        self.uv, self.position, self.normal = uv, position, normal
        self.without_object_space = without_object_space
        identity = scale == (1.0, 1.0) and rotation == 0.0 and translation == (0.0, 0.0) and projection == UV
        self.finite = projection == UV or not without_object_space
        if self.finite:
            projected = engine_lookup(projection, position, normal, uv)
            self.expected = uv if identity else transform(scale, rotation, translation, projected)
        else:
            self.expected = (math.nan, math.nan)


CENTER = (0.5, 0.5, -0.5)  # the image of Blender's object-space (0.5, 0.5, 0.5)


def cases():
    diagonal = (0.3, 0.4, 0.5)
    return [
        # The identity lookup returns the mesh UV untouched, whatever the object-space data.
        Case("identity", uv=(0.25, 0.75), position=diagonal, normal=(1.0, 0.0, 0.0)),
        Case("identity-no-object-space", uv=(0.125, 0.5), without_object_space=True),
        # The UV transform alone (uv projection): scale, rotation, translation, and all three.
        Case("scale", scale=(4.0, 0.5), uv=(0.25, 0.75)),
        Case("scale-negative", scale=(-2.0, 3.0), uv=(0.3, 0.2)),
        Case("rotation-90", rotation=90.0, uv=(0.25, 0.0)),
        Case("rotation-45", rotation=45.0, uv=(0.5, 0.5)),
        Case("rotation-minus-37.5", rotation=-37.5, uv=(0.2, 0.6)),
        Case("translation", translation=(0.1, -0.2), uv=(0.25, 0.75)),
        Case("scale-rotation-translation", scale=(2.0, 3.0), rotation=30.0, translation=(0.1, 0.9), uv=(0.3, 0.2)),
        # sphere: the direction from the object-space center (0.5, 0.5, -0.5), Blender's remapped
        # vector; u = 0.25 toward +X and 0.5 toward +Z; v from the +Y pole (0) to the -Y pole (1).
        Case("sphere-center", projection=SPHERE, position=CENTER),
        Case("sphere-plus-x", projection=SPHERE, position=(1.5, 0.5, -0.5)),
        Case("sphere-minus-x", projection=SPHERE, position=(-0.5, 0.5, -0.5)),
        Case("sphere-plus-y", projection=SPHERE, position=(0.5, 1.5, -0.5)),
        Case("sphere-minus-y", projection=SPHERE, position=(0.5, -0.5, -0.5)),
        Case("sphere-plus-z", projection=SPHERE, position=(0.5, 0.5, 0.5)),
        Case("sphere-minus-z", projection=SPHERE, position=(0.5, 0.5, -1.5)),
        Case("sphere-diagonal", projection=SPHERE, position=(0.8, 0.9, -0.3)),
        Case("sphere-far-point", projection=SPHERE, position=(10.0, 10.0, 10.0)),
        Case("sphere-and-transform", projection=SPHERE, scale=(3.0, 2.0), rotation=20.0, translation=(0.05, 0.4), position=(0.8, 0.9, -0.3)),
        # tube: the same longitude; the height 1 - p.y (Blender's v = z), unbounded beyond.
        Case("tube-axis", projection=TUBE, position=(0.5, 0.3, -0.5)),
        Case("tube-plus-x", projection=TUBE, position=(1.5, 0.25, -0.5)),
        Case("tube-minus-z", projection=TUBE, position=(0.5, 0.0, 0.5)),
        Case("tube-plus-y", projection=TUBE, position=(1.5, 1.0, -0.5)),
        Case("tube-diagonal", projection=TUBE, position=(0.8, 0.9, -0.3)),
        Case("tube-out-of-range", projection=TUBE, position=(1.5, 2.5, -0.5)),
        Case("tube-and-transform", projection=TUBE, scale=(1.0, 0.5), rotation=90.0, translation=(0.5, 0.0), position=(0.8, 0.9, -0.3)),
        # box: one plane by the object-space normal, Cycles' choice at projection_blend 0.
        Case("box-facing-x", projection=BOX, position=(0.7, 0.2, 0.4), normal=(1.0, 0.0, 0.0)),
        Case("box-facing-minus-x", projection=BOX, position=(0.7, 0.2, 0.4), normal=(-1.0, 0.0, 0.0)),
        Case("box-facing-y", projection=BOX, position=(0.7, 0.2, 0.4), normal=(0.0, 1.0, 0.0)),
        Case("box-facing-minus-y", projection=BOX, position=(0.7, 0.2, 0.4), normal=(0.0, -1.0, 0.0)),
        Case("box-facing-z", projection=BOX, position=(0.7, 0.2, 0.4), normal=(0.0, 0.0, 1.0)),
        Case("box-facing-minus-z", projection=BOX, position=(0.7, 0.2, 0.4), normal=(0.0, 0.0, -1.0)),
        Case("box-diagonal-normal", projection=BOX, position=(0.7, -0.2, 0.4), normal=(0.6, 0.8, 0.0)),
        Case("box-unnormalized-normal", projection=BOX, position=(0.7, 0.2, 0.4), normal=(0.0, 5.0, 5.0)),
        Case("box-tie-falls-back-to-x", projection=BOX, position=(0.7, 0.2, 0.4), normal=(1.0, 0.0, 1.0)),
        Case("box-x-wins-over-blender-y", projection=BOX, position=(0.7, 0.2, 0.4), normal=(2.0, 0.0, 1.0)),
        Case("box-and-transform", projection=BOX, scale=(2.0, 2.0), rotation=45.0, translation=(0.25, 0.25), position=(0.3, 0.9, -0.4), normal=diagonal),
        # A site without object-space data: the uv projection is unaffected, any other is NaN.
        Case("box-without-object-space", projection=BOX, uv=(0.25, 0.75), without_object_space=True),
        Case("sphere-without-object-space", projection=SPHERE, uv=(0.25, 0.75), without_object_space=True),
        Case("tube-without-object-space", projection=TUBE, uv=(0.25, 0.75), without_object_space=True),
    ]


# ---- the Blender render probes ----------------------------------------------------------------------
# (projection, face, i, j, column, row, k): Blender 5.4.0 Alpha (c90c5498ec8d), Cycles CPU, the unit cube
# [0, 1]^3, orthographic cameras on the +Z (top), -Y (front) and +X (right) faces, 64x64, one sample,
# closest interpolation, the 4x4 image with red = k / 15, k = column + 4 * (v cell from the bottom).
# (i, j) is the probe pixel from the bottom-left corner; (column, row) is the texel of the file Blender
# sampled, row 0 first; k the value rendered. 16 probes per face and projection, except the tube on
# the top face (an exact tile seam, see the module docstring).

BLENDER_RENDER_PROBES = [
    ("box", "top", 8, 8, 3, 3, 3),
    ("box", "top", 24, 8, 3, 2, 7),
    ("box", "top", 40, 8, 3, 1, 11),
    ("box", "top", 56, 8, 3, 0, 15),
    ("box", "top", 8, 24, 2, 3, 2),
    ("box", "top", 24, 24, 2, 2, 6),
    ("box", "top", 40, 24, 2, 1, 10),
    ("box", "top", 56, 24, 2, 0, 14),
    ("box", "top", 8, 40, 1, 3, 1),
    ("box", "top", 24, 40, 1, 2, 5),
    ("box", "top", 40, 40, 1, 1, 9),
    ("box", "top", 56, 40, 1, 0, 13),
    ("box", "top", 8, 56, 0, 3, 0),
    ("box", "top", 24, 56, 0, 2, 4),
    ("box", "top", 40, 56, 0, 1, 8),
    ("box", "top", 56, 56, 0, 0, 12),
    ("box", "front", 8, 8, 0, 3, 0),
    ("box", "front", 24, 8, 1, 3, 1),
    ("box", "front", 40, 8, 2, 3, 2),
    ("box", "front", 56, 8, 3, 3, 3),
    ("box", "front", 8, 24, 0, 2, 4),
    ("box", "front", 24, 24, 1, 2, 5),
    ("box", "front", 40, 24, 2, 2, 6),
    ("box", "front", 56, 24, 3, 2, 7),
    ("box", "front", 8, 40, 0, 1, 8),
    ("box", "front", 24, 40, 1, 1, 9),
    ("box", "front", 40, 40, 2, 1, 10),
    ("box", "front", 56, 40, 3, 1, 11),
    ("box", "front", 8, 56, 0, 0, 12),
    ("box", "front", 24, 56, 1, 0, 13),
    ("box", "front", 40, 56, 2, 0, 14),
    ("box", "front", 56, 56, 3, 0, 15),
    ("box", "right", 8, 8, 0, 3, 0),
    ("box", "right", 24, 8, 1, 3, 1),
    ("box", "right", 40, 8, 2, 3, 2),
    ("box", "right", 56, 8, 3, 3, 3),
    ("box", "right", 8, 24, 0, 2, 4),
    ("box", "right", 24, 24, 1, 2, 5),
    ("box", "right", 40, 24, 2, 2, 6),
    ("box", "right", 56, 24, 3, 2, 7),
    ("box", "right", 8, 40, 0, 1, 8),
    ("box", "right", 24, 40, 1, 1, 9),
    ("box", "right", 40, 40, 2, 1, 10),
    ("box", "right", 56, 40, 3, 1, 11),
    ("box", "right", 8, 56, 0, 0, 12),
    ("box", "right", 24, 56, 1, 0, 13),
    ("box", "right", 40, 56, 2, 0, 14),
    ("box", "right", 56, 56, 3, 0, 15),
    ("sphere", "top", 8, 8, 3, 1, 11),
    ("sphere", "top", 24, 8, 3, 0, 15),
    ("sphere", "top", 40, 8, 0, 0, 12),
    ("sphere", "top", 56, 8, 0, 1, 8),
    ("sphere", "top", 8, 24, 3, 0, 15),
    ("sphere", "top", 24, 24, 3, 0, 15),
    ("sphere", "top", 40, 24, 0, 0, 12),
    ("sphere", "top", 56, 24, 0, 0, 12),
    ("sphere", "top", 8, 40, 2, 0, 14),
    ("sphere", "top", 24, 40, 2, 0, 14),
    ("sphere", "top", 40, 40, 1, 0, 13),
    ("sphere", "top", 56, 40, 1, 0, 13),
    ("sphere", "top", 8, 56, 2, 1, 10),
    ("sphere", "top", 24, 56, 2, 0, 14),
    ("sphere", "top", 40, 56, 1, 0, 13),
    ("sphere", "top", 56, 56, 1, 1, 9),
    ("sphere", "front", 8, 8, 3, 2, 7),
    ("sphere", "front", 24, 8, 3, 2, 7),
    ("sphere", "front", 40, 8, 0, 2, 4),
    ("sphere", "front", 56, 8, 0, 2, 4),
    ("sphere", "front", 8, 24, 3, 2, 7),
    ("sphere", "front", 24, 24, 3, 2, 7),
    ("sphere", "front", 40, 24, 0, 2, 4),
    ("sphere", "front", 56, 24, 0, 2, 4),
    ("sphere", "front", 8, 40, 3, 1, 11),
    ("sphere", "front", 24, 40, 3, 1, 11),
    ("sphere", "front", 40, 40, 0, 1, 8),
    ("sphere", "front", 56, 40, 0, 1, 8),
    ("sphere", "front", 8, 56, 3, 1, 11),
    ("sphere", "front", 24, 56, 3, 1, 11),
    ("sphere", "front", 40, 56, 0, 1, 8),
    ("sphere", "front", 56, 56, 0, 1, 8),
    ("sphere", "right", 8, 8, 0, 2, 4),
    ("sphere", "right", 24, 8, 0, 2, 4),
    ("sphere", "right", 40, 8, 1, 2, 5),
    ("sphere", "right", 56, 8, 1, 2, 5),
    ("sphere", "right", 8, 24, 0, 2, 4),
    ("sphere", "right", 24, 24, 0, 2, 4),
    ("sphere", "right", 40, 24, 1, 2, 5),
    ("sphere", "right", 56, 24, 1, 2, 5),
    ("sphere", "right", 8, 40, 0, 1, 8),
    ("sphere", "right", 24, 40, 0, 1, 8),
    ("sphere", "right", 40, 40, 1, 1, 9),
    ("sphere", "right", 56, 40, 1, 1, 9),
    ("sphere", "right", 8, 56, 0, 1, 8),
    ("sphere", "right", 24, 56, 0, 1, 8),
    ("sphere", "right", 40, 56, 1, 1, 9),
    ("sphere", "right", 56, 56, 1, 1, 9),
    ("tube", "front", 8, 8, 3, 3, 3),
    ("tube", "front", 24, 8, 3, 3, 3),
    ("tube", "front", 40, 8, 0, 3, 0),
    ("tube", "front", 56, 8, 0, 3, 0),
    ("tube", "front", 8, 24, 3, 2, 7),
    ("tube", "front", 24, 24, 3, 2, 7),
    ("tube", "front", 40, 24, 0, 2, 4),
    ("tube", "front", 56, 24, 0, 2, 4),
    ("tube", "front", 8, 40, 3, 1, 11),
    ("tube", "front", 24, 40, 3, 1, 11),
    ("tube", "front", 40, 40, 0, 1, 8),
    ("tube", "front", 56, 40, 0, 1, 8),
    ("tube", "front", 8, 56, 3, 0, 15),
    ("tube", "front", 24, 56, 3, 0, 15),
    ("tube", "front", 40, 56, 0, 0, 12),
    ("tube", "front", 56, 56, 0, 0, 12),
    ("tube", "right", 8, 8, 0, 3, 0),
    ("tube", "right", 24, 8, 0, 3, 0),
    ("tube", "right", 40, 8, 1, 3, 1),
    ("tube", "right", 56, 8, 1, 3, 1),
    ("tube", "right", 8, 24, 0, 2, 4),
    ("tube", "right", 24, 24, 0, 2, 4),
    ("tube", "right", 40, 24, 1, 2, 5),
    ("tube", "right", 56, 24, 1, 2, 5),
    ("tube", "right", 8, 40, 0, 1, 8),
    ("tube", "right", 24, 40, 0, 1, 8),
    ("tube", "right", 40, 40, 1, 1, 9),
    ("tube", "right", 56, 40, 1, 1, 9),
    ("tube", "right", 8, 56, 0, 0, 12),
    ("tube", "right", 24, 56, 0, 0, 12),
    ("tube", "right", 40, 56, 1, 0, 13),
    ("tube", "right", 56, 56, 1, 0, 13),
]

BLENDER_RENDER_SIZE = 64  # the render's edge in pixels; the camera framed the face exactly
BLENDER_FACE_NORMAL = {"top": (0.0, 0.0, 1.0), "front": (0.0, -1.0, 0.0), "right": (1.0, 0.0, 0.0)}


def render_probe(probe):
    """One Blender render probe resolved: its name, its projection, the object-space point and face
    normal in Aether axes, and the texel of the file Blender sampled (column, row 0 first)."""
    projection, face, i, j, column, row, k = probe
    a, b = (i + 0.5) / BLENDER_RENDER_SIZE, (j + 0.5) / BLENDER_RENDER_SIZE  # screen right / up on the face
    # The cameras: top looks down -Z (right = +X, up = +Y), front looks +Y (right = +X, up = +Z),
    # right looks -X (right = +Y, up = +Z); the unit cube spans [0, 1]^3 in Blender object space.
    point_b = {"top": (a, b, 1.0), "front": (a, 0.0, b), "right": (1.0, a, b)}[face]
    normal_b = BLENDER_FACE_NORMAL[face]
    return {
        "name": f"blender-{projection}-{face}-{i}-{j}",
        "projection": projection,
        "position": blender_to_aether(point_b),
        "normal": blender_to_aether(normal_b),
        "blender_point": point_b,
        "blender_normal": normal_b,
        "texel": (column, row),
        "k": k,
    }


def blender_render_probes():
    return [render_probe(probe) for probe in BLENDER_RENDER_PROBES]


# ---- the checks ----------------------------------------------------------------------------------------


def close(got, want, tolerance=1.0e-12):
    return all(abs(g - w) <= tolerance * max(1.0, abs(w)) for g, w in zip(got, want))


def check_axis_conversion():
    """A Blender-space point and its Aether image give the same texel: Cycles' formulas on (p_b, n_b) with
    v -> 1 - v equal the Aether-axis definitions on (x, z, -y), for every case and a grid of points and
    normals; Blender's (0, 0) for a point without a direction passes through unflipped."""
    checks = 0
    grid = [(-1.0, 0.3, 0.7), (0.0, 0.0, 2.0), (0.5, -0.5, 0.5), (2.0, -1.0, -3.0), (0.1, 0.0, 0.0), (0.5, 0.5, 0.5),
            (0.5, 0.5, 2.5), (0.5, 0.5, -1.5), (2.5, 0.5, 0.5), (0.5, -0.5, 0.5), (0.5, 2.5, 0.5)]
    normals = [(1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, -1.0), (0.6, 0.8, 0.0), (-0.2, 0.3, 0.9), (1.0, 0.0, 1.0),
               (0.0, 0.5, 0.5), (2.0, 1.0, 0.0), (0.0, 0.0, 0.0)]
    points = grid + [c.position for c in cases() if c.position != (0.0, 0.0, 0.0)]
    for projection in (SPHERE, TUBE, BOX):
        for p_b in points:
            for n_b in normals if projection == BOX else [normals[0]]:
                a_p, a_n = blender_to_aether(p_b), blender_to_aether(n_b)
                got = project_aether(projection, a_p, a_n)
                want, degenerate = project_blender(projection, p_b, n_b)
                want = want if degenerate else (want[0], 1.0 - want[1])
                if not close(got, want):
                    raise AssertionError(f"{projection}: Blender {p_b} {n_b} -> {want}, Aether {a_p} {a_n} -> {got}")
                checks += 1
    return checks


def check_render_probes():
    """The Blender render against both references: Cycles' formulas reproduce the cell Blender rendered,
    and the Aether-axis lookup lands on the same texel of the file."""
    checks = 0
    for probe in blender_render_probes():
        (u, v), degenerate = project_blender(probe["projection"], probe["blender_point"], probe["blender_normal"])
        column, row = probe["texel"]
        iv = 3 - row
        got = (int(u * 4) % 4, int(v * 4) % 4)
        if degenerate or got != (column, iv):
            raise AssertionError(f"{probe['name']}: the source formula gives cell {got}, Blender rendered {(column, iv)}")
        a_u, a_v = project_aether(probe["projection"], probe["position"], probe["normal"])
        if (int(a_u * 4) % 4, int(a_v * 4) % 4) != (column, row):
            raise AssertionError(f"{probe['name']}: the Aether lookup gives texel {(int(a_u * 4) % 4, int(a_v * 4) % 4)}, Blender rendered {(column, row)}")
        if probe["k"] != column + 4 * iv:
            raise AssertionError(f"{probe['name']}: k {probe['k']} is not column + 4 * iv ({column}, {iv})")
        checks += 3
    return checks


def emit_header():
    lines = [
        "// Generated by tools/texture_coordinates_oracle.py - the independent Python reference of the",
        "// per-map texture coordinates (Aether README, Texture metadata) and the Blender render probes.",
        "// Do not edit; run the script.",
        "#ifndef TESTS_FIXTURES_TEXTURECOORDINATESORACLE_INC",
        "#define TESTS_FIXTURES_TEXTURECOORDINATESORACLE_INC",
        "",
        "#include <cstddef>",
        "#include <cstdint>",
        "#include <limits>",
        "",
        "/// The object-space data a site without it passes (textureCoordinatesWithoutObjectSpace).",
        "inline constexpr float kTextureCoordinatesNaN = std::numeric_limits<float>::quiet_NaN();",
        "",
        "/// One case for texture_coordinates_test.slang: the map's GpuTextureMeta (scale, cos, sin |",
        "/// translation, projection), the TextureCoordinates of the site, and the (u, v) the shader",
        "/// must produce. `finite` is false where a projection without object-space data gives NaN.",
        "struct TextureCoordinatesCase {",
        "    const char* name;",
        "    float scaleRotation[4];",
        "    float translationProjection[4];",
        "    float uv[2];",
        "    float objectPosition[3];",
        "    float objectNormal[3];",
        "    float expected[2];",
        "    bool finite;",
        "};",
        "",
        f"inline constexpr std::size_t kTextureCoordinatesCaseCount = {len(cases())};",
        "inline constexpr TextureCoordinatesCase kTextureCoordinatesCases[] = {",
    ]
    for c in cases():
        theta = math.radians(c.rotation)
        proj = {UV: 0, BOX: 1, SPHERE: 2, TUBE: 3}[c.projection]
        nan = "kTextureCoordinatesNaN"
        pos = (nan,) * 3 if c.without_object_space else c.position
        nrm = (nan,) * 3 if c.without_object_space else c.normal
        exp = c.expected if c.finite else (0.0, 0.0)
        lines.append(f'    {{"{c.name}",')
        lines.append(f"     {{{c.scale[0]}, {c.scale[1]}, {math.cos(theta)!r}, {math.sin(theta)!r}}},")
        lines.append(f"     {{{c.translation[0]}, {c.translation[1]}, {float(proj)}, 0.0}},")
        lines.append(f"     {{{c.uv[0]}, {c.uv[1]}}}, {{{pos[0]}, {pos[1]}, {pos[2]}}}, {{{nrm[0]}, {nrm[1]}, {nrm[2]}}},")
        lines.append(f"     {{{exp[0]!r}, {exp[1]!r}}}, {'true' if c.finite else 'false'}}},")
    lines += [
        "};",
        "",
        "/// A probe of the Blender render (Blender 5.4.0 Alpha, build c90c5498ec8d, Cycles on the CPU): a unit",
        "/// cube spanning [0, 1]^3 in object space, flat shaded, a 4x4 Non-Color image whose red channel codes",
        "/// the cell k = column + 4 * (v cell from the bottom), through an OpenPBR node as a pure emitter;",
        "/// orthographic cameras on the +Z (top), -Y (front) and +X (right) faces, 64x64 pixels, one sample,",
        "/// closest interpolation; the cell at the center of the probe pixel (i, j) read from the render.",
        "/// The point and the face normal are in Aether's Y-up object space (Blender (x, y, z) is Aether",
        "/// (x, z, -y)); `texel` is the texel of the image file Blender sampled, `texel[1]` counting the rows",
        "/// from the first row of the file, which the engine samples at v = 0: the shipped shader function",
        "/// must land on it (column = floor(4 u), row = floor(4 v)). `k` is the value Blender rendered.",
        "/// Provenance: the work directory of package T5b, blender_projection_oracle.py and oracle.json;",
        "/// the oracle script proves the Cycles source formulas of that build reproduce every cell.",
        "struct BlenderRenderProbe {",
        "    const char* name;",
        "    std::uint32_t projection; ///< kTextureProjection* of gpu_types.slang",
        "    float objectPosition[3];",
        "    float objectNormal[3];",
        "    int texel[2];  ///< column, row of the image file (row 0 first)",
        "    int k;         ///< the cell value Blender rendered",
        "};",
        "",
        f"inline constexpr std::size_t kBlenderRenderProbeCount = {len(BLENDER_RENDER_PROBES)};",
        "inline constexpr BlenderRenderProbe kBlenderRenderProbes[] = {",
    ]
    for probe in blender_render_probes():
        proj = {BOX: 1, SPHERE: 2, TUBE: 3}[probe["projection"]]
        p, n = probe["position"], probe["normal"]
        lines.append(f'    {{"{probe["name"]}", {proj}u, {{{p[0]!r}, {p[1]!r}, {p[2]!r}}}, {{{n[0]!r}, {n[1]!r}, {n[2]!r}}},'
                     f' {{{probe["texel"][0]}, {probe["texel"][1]}}}, {probe["k"]}}},')
    lines += ["};", "", "#endif // TESTS_FIXTURES_TEXTURECOORDINATESORACLE_INC", ""]
    return "\n".join(lines)


def main() -> int:
    axis_checks = check_axis_conversion()
    render_checks = check_render_probes()
    text = emit_header()
    summary = (f"texture_coordinates_oracle: {len(cases())} cases, {axis_checks} axis-conversion checks, "
               f"{len(BLENDER_RENDER_PROBES)} Blender render probes ({render_checks} checks)")
    if HEADER.exists() and HEADER.read_text(encoding="utf-8") == text:
        print(f"{summary}, header up to date")
        return 0
    if "--check" in sys.argv:
        print(f"{summary}: {HEADER} differs from the reference (run the script to regenerate)")
        return 1
    HEADER.write_text(text, encoding="utf-8", newline="\n")
    print(f"{summary}, wrote {HEADER.name}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
