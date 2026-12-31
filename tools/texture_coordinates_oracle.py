"""The independent oracle of the per-map texture coordinates: the UV transform and the box, sphere
and tube projections of Aether README, Texture metadata, as the shaders evaluate them
(`textureCoordinates` in shaders/gpu_types.slang).

The reference here is written from the Blender side: Cycles' kernel formulas in Blender's Z-up
object space, with the Blender Mapping node semantics for the transform. Aether is Y-up and the
exporter maps Blender (x, y, z) to Aether (x, z, -y); the script proves the axis conversion for
every case (a Blender-space point and its Aether image give the same (u, v)) and then emits the
cases in Aether axes for the GPU test (`tests/component/test_texture_coordinates.cpp` runs the
shipped shader function on them).

Run as a test (`python tools/texture_coordinates_oracle.py`): it checks the axis conversion on
every case and a dense grid of points and fails when the emitted header differs from the
committed one, so the committed oracle cannot drift from this reference.
"""

from __future__ import annotations

import math
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "tests" / "fixtures" / "texture_coordinates_oracle.inc"

UV, BOX, SPHERE, TUBE = "uv", "box", "sphere", "tube"


def normalize(v):
    length = math.sqrt(sum(c * c for c in v))
    return tuple(c / length for c in v)


def blender_to_aether(p):
    """Blender (x, y, z) -> Aether (x, z, -y)."""
    x, y, z = p
    return (x, z, -y)


def project_blender(projection, p_b, n_b):
    """Cycles' projection in Blender space: svm_image_texture's sphere/tube and the triplanar box
    planes (p.y, p.z) / (p.x, p.z) / (p.x, p.y) weighted by |n|."""
    if projection == UV:
        raise ValueError("the uv projection has no object-space formula")
    if projection == SPHERE:
        d = normalize(p_b)
        return (math.atan2(d[1], d[0]) / (2.0 * math.pi) + 0.5, math.acos(max(-1.0, min(1.0, d[2]))) / math.pi)
    if projection == TUBE:
        d = normalize(p_b)
        return (math.atan2(d[1], d[0]) / (2.0 * math.pi) + 0.5, (p_b[2] + 1.0) * 0.5)
    an = tuple(abs(c) for c in n_b)
    total = sum(an)
    w = tuple(c / total for c in an)
    return (w[0] * p_b[1] + w[1] * p_b[0] + w[2] * p_b[0],
            w[0] * p_b[2] + w[1] * p_b[2] + w[2] * p_b[1])


def project_aether(projection, p, n, uv):
    """Aether's definitions in Aether axes (README, Texture metadata) - what the shader implements."""
    if projection == UV:
        return uv
    if projection == SPHERE:
        d = normalize(p)
        return (math.atan2(-d[2], d[0]) / (2.0 * math.pi) + 0.5, math.acos(max(-1.0, min(1.0, d[1]))) / math.pi)
    if projection == TUBE:
        d = normalize(p)
        return (math.atan2(-d[2], d[0]) / (2.0 * math.pi) + 0.5, (p[1] + 1.0) * 0.5)
    an = tuple(abs(c) for c in n)
    total = sum(an)
    w = tuple(c / total for c in an)
    return (w[0] * -p[2] + w[1] * p[0] + w[2] * p[0],
            w[0] * p[1] + w[1] * -p[2] + w[2] * p[1])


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
            projected = project_aether(projection, position, normal, uv)
            self.expected = uv if identity else transform(scale, rotation, translation, projected)
        else:
            self.expected = (math.nan, math.nan)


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
        # sphere: the direction from the object origin; Aether Y is the polar axis.
        Case("sphere-plus-x", projection=SPHERE, position=(2.0, 0.0, 0.0)),
        Case("sphere-plus-y", projection=SPHERE, position=(0.0, 3.0, 0.0)),
        Case("sphere-minus-y", projection=SPHERE, position=(0.0, -3.0, 0.0)),
        Case("sphere-minus-z", projection=SPHERE, position=(0.0, 0.0, -1.5)),
        Case("sphere-diagonal", projection=SPHERE, position=diagonal),
        Case("sphere-scaled-point", projection=SPHERE, position=(10.0, 10.0, 10.0)),
        Case("sphere-and-transform", projection=SPHERE, scale=(3.0, 2.0), rotation=20.0, translation=(0.05, 0.4), position=diagonal),
        # tube: the same longitude, the height along the object's Y axis from -1 to 1.
        Case("tube-plus-x-bottom", projection=TUBE, position=(1.0, -1.0, 0.0)),
        Case("tube-minus-z-top", projection=TUBE, position=(0.0, 1.0, -1.0)),
        Case("tube-diagonal", projection=TUBE, position=diagonal),
        Case("tube-out-of-range", projection=TUBE, position=(0.5, 2.5, 0.5)),
        Case("tube-and-transform", projection=TUBE, scale=(1.0, 0.5), rotation=90.0, translation=(0.5, 0.0), position=diagonal),
        # box: the triplanar blend, weights |n| of the object-space normal.
        Case("box-facing-x", projection=BOX, position=(0.7, 0.2, 0.4), normal=(1.0, 0.0, 0.0)),
        Case("box-facing-y", projection=BOX, position=(0.7, 0.2, 0.4), normal=(0.0, 1.0, 0.0)),
        Case("box-facing-z", projection=BOX, position=(0.7, 0.2, 0.4), normal=(0.0, 0.0, 1.0)),
        Case("box-facing-minus-x", projection=BOX, position=(0.7, 0.2, 0.4), normal=(-1.0, 0.0, 0.0)),
        Case("box-diagonal-normal", projection=BOX, position=(0.7, -0.2, 0.4), normal=(0.6, 0.8, 0.0)),
        Case("box-unnormalized-normal", projection=BOX, position=(0.7, 0.2, 0.4), normal=(0.0, 5.0, 5.0)),
        Case("box-and-transform", projection=BOX, scale=(2.0, 2.0), rotation=45.0, translation=(0.25, 0.25), position=(0.3, 0.9, -0.4), normal=diagonal),
        # A site without object-space data: the uv projection is unaffected, any other is NaN.
        Case("box-without-object-space", projection=BOX, uv=(0.25, 0.75), without_object_space=True),
        Case("sphere-without-object-space", projection=SPHERE, uv=(0.25, 0.75), without_object_space=True),
        Case("tube-without-object-space", projection=TUBE, uv=(0.25, 0.75), without_object_space=True),
    ]


def check_axis_conversion():
    """A Blender-space point and its Aether image give the same (u, v): Cycles' formulas on (p_b, n_b)
    equal Aether's definitions on (x, z, -y), for every case and a grid of points and normals."""
    checks = 0
    grid = [(-1.0, 0.3, 0.7), (0.0, 0.0, 2.0), (0.5, -0.5, 0.5), (2.0, -1.0, -3.0), (0.1, 0.0, 0.0)]
    normals = [(1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, -1.0), (0.6, 0.8, 0.0), (-0.2, 0.3, 0.9)]
    points = grid + [c.position for c in cases() if c.position != (0.0, 0.0, 0.0)]
    for projection in (SPHERE, TUBE, BOX):
        for p_b in points:
            for n_b in normals if projection == BOX else [normals[0]]:
                a_p, a_n = blender_to_aether(p_b), blender_to_aether(n_b)
                got = project_aether(projection, a_p, a_n, (0.0, 0.0))
                want = project_blender(projection, p_b, n_b)
                for g, w in zip(got, want):
                    if abs(g - w) > 1.0e-12 * max(1.0, abs(w)):
                        raise AssertionError(f"{projection}: Blender {p_b} -> {want}, Aether {a_p} -> {got}")
                    checks += 1
    return checks


def emit_header():
    lines = [
        "// Generated by tools/texture_coordinates_oracle.py - the independent Python reference of the",
        "// per-map texture coordinates (Aether README, Texture metadata). Do not edit; run the script.",
        "#ifndef TESTS_FIXTURES_TEXTURECOORDINATESORACLE_INC",
        "#define TESTS_FIXTURES_TEXTURECOORDINATESORACLE_INC",
        "",
        "#include <cstddef>",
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
    lines += ["};", "", "#endif // TESTS_FIXTURES_TEXTURECOORDINATESORACLE_INC", ""]
    return "\n".join(lines)


def main() -> int:
    checks = check_axis_conversion()
    text = emit_header()
    if HEADER.exists() and HEADER.read_text(encoding="utf-8") == text:
        print(f"texture_coordinates_oracle: {len(cases())} cases, {checks} axis-conversion checks, header up to date")
        return 0
    if "--check" in sys.argv:
        print(f"texture_coordinates_oracle: {HEADER} differs from the reference (run the script to regenerate)")
        return 1
    HEADER.write_text(text, encoding="utf-8", newline="\n")
    print(f"texture_coordinates_oracle: {len(cases())} cases, {checks} axis-conversion checks, wrote {HEADER.name}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
