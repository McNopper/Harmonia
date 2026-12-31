// texture_coordinates_test.slang — the shipped per-map texture coordinates (gpu_types.slang:
// textureCoordinates, the projections and the UV transform) on the cases of
// tests/fixtures/texture_coordinates_oracle.inc. One dispatch per case: the push constants carry
// the map's GpuTextureMeta and the site's TextureCoordinates; the thread writes the (u, v) the
// map is sampled at, and whether they are finite (a projection without object-space data is NaN).
// The expected values come from tools/texture_coordinates_oracle.py, an independent Python
// reference written from Cycles' Blender-space formulas.

import common;
import surface;

struct Push {
    float4* outputs;
    float4 scaleRotation;         ///< x, y = uv_scale; z, w = cos, sin of uv_rotation
    float4 translationProjection; ///< x, y = uv_translation; z = the projection
    float4 uv;                    ///< xy = the mesh UV
    float4 objectPosition;
    float4 objectNormal;
};
[[vk::push_constant]] Push pc;

[shader("compute")]
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    GpuTextureMeta meta;
    meta.uvScaleRotation = pc.scaleRotation;
    meta.uvTranslationProjection = pc.translationProjection;
    TextureCoordinates c;
    c.uv = pc.uv.xy;
    c.objectPosition = pc.objectPosition.xyz;
    c.objectNormal = pc.objectNormal.xyz;
    float2 uv = textureCoordinates(meta, c);
    pc.outputs[0] = float4(uv, all(isfinite(uv)) ? 1.0 : 0.0, 0.0);
}
