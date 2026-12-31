import common;
import math;
import surface;

/// Bindless index i returns colors[i]: a constant colour per texture.
struct ConstantTextures : ISurfaceTextureSampler {
    float4 colors[64];
    float4 sampleTex(GpuMaterial mat, uint slot, TextureCoordinates c) { return colors[materialTextureSlot(mat, slot)]; }
};

struct InputMapsPush { float4* outputs; };
[[vk::push_constant]] InputMapsPush pc;

/// The texel of every map of the inputs that had none, by slot 18..40 (the order of OpenPBR's
/// parameter reference). Mode 0 binds all of them with these: in [0, 1], the lengths as HDR floats
/// in the input's OpenPBR unit, and a few that trigger the range treatment of their input.
static const float4 kTexels[23] = {
    float4(0.50, 0.00, 0.00, 1.0),  // 18 base_weight
    float4(0.75, 0.00, 0.00, 1.0),  // 19 base_diffuse_roughness
    float4(0.25, 0.00, 0.00, 1.0),  // 20 specular_weight
    float4(0.90, 0.80, 0.70, 1.0),  // 21 specular_color
    float4(0.60, 0.00, 0.00, 1.0),  // 22 specular_roughness_anisotropy
    float4(0.50, 0.00, 0.00, 1.0),  // 23 specular_ior, below the floor of 1
    float4(2.00, 0.00, 0.00, 1.0),  // 24 transmission_depth, 2 cm
    float4(0.375, 0.00, 0.00, 1.0), // 25 transmission_scatter_anisotropy
    float4(0.125, 0.00, 0.00, 1.0), // 26 transmission_dispersion_scale
    float4(0.25, 0.00, 0.00, 1.0),  // 27 transmission_dispersion_abbe_number, below the floor of 1
    float4(3.00, 0.00, 0.00, 1.0),  // 28 subsurface_radius, 3 cm
    float4(0.25, 0.50, 0.75, 1.0),  // 29 subsurface_radius_scale
    float4(-0.5, 0.00, 0.00, 1.0),  // 30 subsurface_scatter_anisotropy, backward scattering
    float4(0.60, 0.70, 0.80, 1.0),  // 31 coat_color
    float4(0.20, 0.00, 0.00, 1.0),  // 32 coat_roughness
    float4(0.40, 0.00, 0.00, 1.0),  // 33 coat_roughness_anisotropy
    float4(0.75, 0.00, 0.00, 1.0),  // 34 coat_ior, below the floor of 1
    float4(0.90, 0.00, 0.00, 1.0),  // 35 coat_darkening
    float4(0.30, 0.20, 0.10, 1.0),  // 36 fuzz_color
    float4(0.70, 0.00, 0.00, 1.0),  // 37 fuzz_roughness
    float4(1.50, 0.00, 0.00, 1.0),  // 38 thin_film_weight, above 1
    float4(0.50, 0.00, 0.00, 1.0),  // 39 thin_film_thickness, 0.5 um
    float4(0.90, 0.00, 0.00, 1.0),  // 40 thin_film_ior, below the floor of 1
};

/// Mode 2 binds the same maps with texels outside the range of their input: the treatment of the
/// scalar (saturate, max 0, clamp to [-1, 1], max 1, verbatim) is pinned per input.
static const float4 kOutOfRange[23] = {
    float4(1.50, 0.00, 0.00, 1.0),  // 18 base_weight -> 1
    float4(1.50, 0.00, 0.00, 1.0),  // 19 base_diffuse_roughness -> verbatim, the BSDF saturates
    float4(1.50, 0.00, 0.00, 1.0),  // 20 specular_weight -> verbatim, weights above 1 are allowed
    float4(2.00, -1.0, 0.50, 1.0),  // 21 specular_color -> verbatim, the BSDF saturates
    float4(-0.25, 0.00, 0.00, 1.0), // 22 specular_roughness_anisotropy -> 0
    float4(0.20, 0.00, 0.00, 1.0),  // 23 specular_ior -> 1
    float4(2.00, 0.00, 0.00, 1.0),  // 24 transmission_depth -> 0.02 m
    float4(-1.5, 0.00, 0.00, 1.0),  // 25 transmission_scatter_anisotropy -> -1
    float4(-1.0, 0.00, 0.00, 1.0),  // 26 transmission_dispersion_scale -> 0
    float4(0.25, 0.00, 0.00, 1.0),  // 27 transmission_dispersion_abbe_number -> 1
    float4(3.00, 0.00, 0.00, 1.0),  // 28 subsurface_radius -> 0.03 m
    float4(1.00, 0.00, 0.00, 1.0),  // 29 subsurface_radius_scale -> verbatim
    float4(2.00, 0.00, 0.00, 1.0),  // 30 subsurface_scatter_anisotropy -> 1
    float4(0.10, 0.10, 0.10, 1.0),  // 31 coat_color -> verbatim
    float4(1.50, 0.00, 0.00, 1.0),  // 32 coat_roughness -> 1
    float4(-1.0, 0.00, 0.00, 1.0),  // 33 coat_roughness_anisotropy -> 0
    float4(0.20, 0.00, 0.00, 1.0),  // 34 coat_ior -> 1
    float4(-1.0, 0.00, 0.00, 1.0),  // 35 coat_darkening -> 0
    float4(1.00, 1.00, 1.00, 1.0),  // 36 fuzz_color -> verbatim
    float4(2.00, 0.00, 0.00, 1.0),  // 37 fuzz_roughness -> 1
    float4(1.50, 0.00, 0.00, 1.0),  // 38 thin_film_weight -> 1
    float4(-0.5, 0.00, 0.00, 1.0),  // 39 thin_film_thickness -> 0 (raised to 0 when negative)
    float4(0.75, 0.00, 0.00, 1.0),  // 40 thin_film_ior -> 1
};

/// A distinctive material in the units of the shaders: every value differs from the texels, so an
/// input that no map replaced is recognised in the output.
void setBaseline(out GpuMaterial mat) {
    mat.baseColorWeight = float4(0.1, 0.2, 0.3, 1.0);
    mat.baseMetalnessDiffRough = float4(0.0, 0.0, 0.0, 0.0);
    mat.specularColorWeight = float4(1.0, 1.0, 1.0, 1.0);
    mat.specularRoughAnisoIor = float4(0.3, 0.0, 1.5, 0.0);
    mat.transmissionColorWeight = float4(1.0, 1.0, 1.0, 0.0);
    mat.transmissionParams = float4(0.0, 0.0, 0.0, 20.0);
    mat.transmissionScatter = float4(0.0, 0.0, 0.0, 0.0);
    mat.subsurfaceColorWeight = float4(0.8, 0.8, 0.8, 0.0);
    mat.subsurfaceRadiusScale = float4(1.0, 0.5, 0.25, 0.01); // the OpenPBR default: 1 cm in metres
    mat.thinFilmParams = float4(500.0, 1.4, 0.0, 0.0);
    mat.coatColorWeight = float4(1.0, 1.0, 1.0, 0.0);
    mat.coatRoughAnisoIorDark = float4(0.0, 0.0, 1.6, 1.0);
    mat.fuzzColorWeight = float4(1.0, 1.0, 1.0, 0.0);
    mat.fuzzRoughPad = float4(0.5, 0.0, 0.0, 0.0);
    mat.opacityFlagsPad = float4(1.0, 0.0, 0.0, 0.0);
    mat.emissionColorLum = float4(1.0, 1.0, 1.0, 0.0);
    mat.geometryNormal = float4(0.0, 0.0, 0.0, 0.0);
    mat.geometryTangent = float4(0.0, 0.0, 0.0, 0.0);
    mat.geometryCoatNormal = float4(0.0, 0.0, 0.0, 0.0);
    mat.geometryCoatTangent = float4(0.0, 0.0, 0.0, 0.0);
}

/// Per mode, sixteen float4: the value fields of the material after applyOpenPbrTextureMaps.
///
///  0  every map of the inputs that had none is bound (slots 18..40), the texels of kTexels
///  1  no map bound, the control
///  2  the same maps with the out-of-range texels of kOutOfRange
///  3  the packed ORM map alone (slot 2): G roughness, B metalness
///  4  ORM with map_specular_roughness (16) and map_base_metalness (17): the two replace the ORM channel they name
[shader("compute")]
[numthreads(8, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint mode = id.x;
    if (mode >= 5u) return;
    GpuMaterial mat;
    setBaseline(mat);
    unbindAllTextureSlots(mat);
    ConstantTextures tex = {};
    if (mode == 0u || mode == 2u) {
        for (uint i = 0u; i < 23u; ++i) {
            bindTextureSlot(mat, 18u + i, i);
            tex.colors[i] = mode == 0u ? kTexels[i] : kOutOfRange[i];
        }
    }
    if (mode == 3u || mode == 4u) {
        bindTextureSlot(mat, kSlotOrm, 0u);
        tex.colors[0] = float4(1.0, 0.4, 0.6, 1.0);
    }
    if (mode == 4u) {
        bindTextureSlot(mat, kSlotSpecularRoughness, 1u);
        bindTextureSlot(mat, kSlotBaseMetalness, 2u);
        tex.colors[1] = float4(0.1, 0.0, 0.0, 1.0);
        tex.colors[2] = float4(0.2, 0.0, 0.0, 1.0);
    }
    float3 n = float3(0.0, 0.0, 1.0);
    float3 tangent = float3(1.0, 0.0, 0.0);
    applyOpenPbrTextureMaps(mat, tex, n, n, n, tangent, textureCoordinatesWithoutObjectSpace(float2(0.5, 0.5)));
    uint o = mode * 16u;
    pc.outputs[o + 0u] = mat.baseColorWeight;
    pc.outputs[o + 1u] = mat.baseMetalnessDiffRough;
    pc.outputs[o + 2u] = mat.specularColorWeight;
    pc.outputs[o + 3u] = mat.specularRoughAnisoIor;
    pc.outputs[o + 4u] = mat.transmissionColorWeight;
    pc.outputs[o + 5u] = mat.transmissionParams;
    pc.outputs[o + 6u] = mat.transmissionScatter;
    pc.outputs[o + 7u] = mat.subsurfaceColorWeight;
    pc.outputs[o + 8u] = mat.subsurfaceRadiusScale;
    pc.outputs[o + 9u] = mat.thinFilmParams;
    pc.outputs[o + 10u] = mat.coatColorWeight;
    pc.outputs[o + 11u] = mat.coatRoughAnisoIorDark;
    pc.outputs[o + 12u] = mat.fuzzColorWeight;
    pc.outputs[o + 13u] = mat.fuzzRoughPad;
    pc.outputs[o + 14u] = mat.opacityFlagsPad;
    pc.outputs[o + 15u] = mat.emissionColorLum;
}
