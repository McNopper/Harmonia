// surface.slang — shared OpenPBR surface-frame (texture-map) population.
//
// Both renderers reconstruct a hit (Hyperion via RT builtins in closesthit.slang, Theia via
// RayQuery in gi.comp.slang), then apply the SAME OpenPBR texture-map slot convention and the
// C7 raw-geoNormal backface logic to build the shading frame. That logic lives here, once, so
// it cannot drift — it already did: Theia was missing the base `geometry_tangent` [5]
// anisotropy-frame reorientation that Hyperion applies.
//
// Texture slot convention (matches the host MaterialLibrary / GpuMaterial::textureIndices*): the
// kSlot* constants in gpu_types.slang, one bindless slot per `map_*` key of the Aether format.
//   [0] base_color   [1] normal            [2] ORM (G=roughness, B=metalness)   [3] emission
//   [4] coat_normal  [5] geometry_tangent  [6] coat_tangent                     [7] map_geometry_opacity
//   [8..40] the value maps of the remaining inputs (applyOpenPbrValueMaps).
//
// Texture sampling is abstracted behind ISurfaceTextureSampler because the renderers bind
// bindless textures differently (Hyperion: combined-image-sampler arrays in RT stages; Theia:
// Sampler2D arrays in compute). A sample is taken per map slot of the material, at a
// TextureCoordinates: the implementation resolves the slot's bindless index and its per-map
// texture metadata (the UV transform and the projection, gpu_types.slang) and samples there, so
// every renderer applies the Aether `<map>_uv_*` / `<map>_projection` keys the same way.
// Position / shadowPos / mat / wo stay renderer-supplied (the caller maps the returned
// SurfaceFrame onto its SurfaceHit).

import common;       // GpuMaterial, kNoTexture, GpuTextureMeta, TextureCoordinates, textureCoordinates
import math;         // buildTBN

/// Map-slot texture fetch abstraction (mip 0; secondary/GI hits carry no pixel footprint).
/// Samples map slot `slot` of `mat` at the texture coordinates `c`: the slot's bindless index
/// (`materialTextureSlot`), the slot's metadata (`materialTextureMeta`), the lookup coordinates
/// (`textureCoordinates`), then the fetch.
interface ISurfaceTextureSampler {
    float4 sampleTex(GpuMaterial mat, uint slot, TextureCoordinates c);
}

/// The texture coordinates of a site that has no object-space data (the SMS work record). The uv
/// projection needs none and is unaffected; any other projection then yields NaN coordinates — a
/// material with such a map is never handed a site like this (smsCapturePathReceiver keeps it
/// PT-owned) — never its mesh coordinates untransformed.
TextureCoordinates textureCoordinatesWithoutObjectSpace(float2 uv) {
    TextureCoordinates c;
    c.uv = uv;
    c.objectPosition = asfloat(0x7FC00000u).xxx; // quiet NaN
    c.objectNormal = asfloat(0x7FC00000u).xxx;
    return c;
}

/// Triangle geometry in the object space of the instance, shared by both renderers' hit shaders:
/// the hit position and the outward geometric normal, from the object-space triangle positions
/// and the barycentric weights. The box, sphere and tube projections read these.
struct TriangleObjectGeometry {
    float3 position;
    float3 normal;
};

TriangleObjectGeometry reconstructTriangleObjectGeometry(float3 p0, float3 p1, float3 p2, float3 bary)
{
    TriangleObjectGeometry g;
    g.position = p0 * bary.x + p1 * bary.y + p2 * bary.z;
    g.normal = normalize(cross(p1 - p0, p2 - p0));
    return g;
}

/// The texture coordinates of a triangle hit from its object-space geometry and its mesh UV.
TextureCoordinates triangleTextureCoordinates(TriangleObjectGeometry object, float2 uv)
{
    TextureCoordinates c;
    c.uv = uv;
    c.objectPosition = object.position;
    c.objectNormal = object.normal;
    return c;
}

/// Triangle-geometry reconstruction shared by both renderers' hit shaders. Given the
/// world-space triangle (positions/normals/UVs) and barycentric weights, computes the
/// geometric normal, the (degeneracy-guarded, geo-normal-flipped) shading normal, the
/// UV-aligned Lengyel tangent and the interpolated UV. The vertex DATA SOURCES differ
/// (Hyperion: RT builtins + ObjectToWorld3x4; Theia: RayQuery Committed* + instanceTransforms),
/// so each renderer fetches world-space v0/v1/v2 then calls this — the geometry math itself
/// (which already produced subtly different robustness — Theia guarded degenerate normals,
/// Hyperion did not) is now shared and lives once. `bary` packs the weights as (p0,p1,p2).
struct TriangleGeometry {
    float3 geoNormal;
    float3 shadingNormal;
    float3 tangent;
    float2 uv;
};

TriangleGeometry reconstructTriangleGeometry(float3 p0, float3 p1, float3 p2,
                                             float3 n0, float3 n1, float3 n2,
                                             float2 uv0, float2 uv1, float2 uv2,
                                             float3 bary)
{
    TriangleGeometry g;
    g.geoNormal = normalize(cross(p1 - p0, p2 - p0));

    float3 Ns = n0 * bary.x + n1 * bary.y + n2 * bary.z;
    if (dot(Ns, Ns) > 1.0e-8) {
        Ns = normalize(Ns);
    } else {
        Ns = g.geoNormal; // degenerate (zero) vertex normals -> fall back to the geometric normal
    }
    if (dot(Ns, g.geoNormal) < 0.0) {
        Ns = -Ns;
    }
    g.shadingNormal = Ns;

    g.uv = uv0 * bary.x + uv1 * bary.y + uv2 * bary.z;

    // UV-aligned tangent from triangle position/UV deltas (Lengyel's method); computed per-hit
    // so normal mapping does not depend on baked vertex tangents.
    float2 duv1 = uv1 - uv0;
    float2 duv2 = uv2 - uv0;
    float3 dp1  = p1 - p0;
    float3 dp2  = p2 - p0;
    float  det  = duv1.x * duv2.y - duv2.x * duv1.y;
    g.tangent = abs(det) > 1.0e-8 ? (dp1 * duv2.y - dp2 * duv1.y) / det : float3(1.0, 0.0, 0.0);
    return g;
}

/// Resolved OpenPBR shading frame after the texture maps are applied.
struct SurfaceFrame {
    float3 normal;     ///< shading normal flipped to face wo (+ normal-mapped)
    float3 meshNormal; ///< unperturbed smooth mesh shading normal (pre normal/bump map) flipped to face wo (Cycles sd->N)
    float3 geoNormal;  ///< geometric normal flipped to face wo
    float3 T, B;       ///< anisotropy frame: the texture tangent in the plane of the normal, turned by [5] when bound
    float3 coatN;
    float3 coatT, coatB;
    bool   backface;   ///< C7: ray hit the back side (inside the dielectric) -> BSDF exit branch
};

/// True when the resolved OpenPBR surface has positive front-face EDF. Reconnection shifts
/// conservatively reject these vertices and use full replay unless they explicitly reconstruct
/// the target-side emission and its MIS ownership.
bool hasPositiveFrontFaceEmission(GpuMaterial mat, float3 wo, float3 geoNormal)
{
    float3 emission = max(mat.emissionColorLum.xyz, 0.0.xxx) * max(mat.emissionColorLum.w, 0.0);
    return max(emission.x, max(emission.y, emission.z)) > 0.0 && dot(wo, geoNormal) > 0.0;
}

/// OpenPBR presence weight α at a hit point: `geometry_opacity × map_geometry_opacity.a`
/// (texture slot [7], a Data-space alpha mask).
///
/// This is the ONE definition of "is the surface here?" — OpenPBR's
/// `mix(S_ambient-medium, M_surface, α)`. Every consumer resolves the same
/// number: the estimator's stochastic pass-through gate for camera/indirect
/// rays, the shadow-ray transmittance `1 - α` (spec §Opacity/Transparency), and
/// the rasterizer's alpha cutout. An opacity micromap only lets traversal skip
/// re-deriving it where the answer is provably uniform over a microtriangle —
/// it never replaces this function.
float evalGeometryOpacity(GpuMaterial mat, ISurfaceTextureSampler tex, TextureCoordinates c)
{
    float alpha = saturate(mat.opacityFlagsPad.x);
    if (mat.textureIndices2.w != kNoTexture) {
        alpha *= saturate(tex.sampleTex(mat, kSlotGeometryOpacity, c).a);
    }
    return alpha;
}

/// Apply the two OpenPBR emission maps in place. Shared by camera hits and photon source points.
void applyOpenPbrEmissionMaps(inout GpuMaterial mat, ISurfaceTextureSampler tex, TextureCoordinates c)
{
    if (mat.textureIndices.w != kNoTexture) {
        mat.emissionColorLum.xyz *= tex.sampleTex(mat, kSlotEmissionColor, c).rgb;
    }
    if (mat.textureIndices4.z != kNoTexture) {
        mat.emissionColorLum.w *= max(tex.sampleTex(mat, kSlotEmissionLuminance, c).r, 0.0);
    }
}

/// Resolve the OpenPBR emission distribution at a texture coordinate without requiring a surface
/// hit. Photon source sampling uses this for both constant and textured geometry.
float3 evalOpenPbrEmission(GpuMaterial mat, ISurfaceTextureSampler tex, TextureCoordinates c)
{
    applyOpenPbrEmissionMaps(mat, tex, c);
    return max(mat.emissionColorLum.xyz, 0.0.xxx) * max(mat.emissionColorLum.w, 0.0);
}

/// The frame of the anisotropy of a shading normal. OpenPBR's reference implementation binds
/// `geometry_tangent` to the tangent of the geometry (Tworld in open_pbr_surface.mtlx): the
/// direction of increasing u, projected into the plane of the normal (Gram-Schmidt, spec
/// "Normal maps and tangents"). A tangent that is zero or parallel to the normal is degenerate;
/// the spec then allows any unit vector orthogonal to the normal, and the frame is built from
/// the normal alone.
void buildAnisotropyFrame(float3 N, float3 uvTangent, out float3 T, out float3 B)
{
    float3 Tt = uvTangent - N * dot(N, uvTangent);
    T = dot(Tt, Tt) > 1.0e-12 ? normalize(Tt) : buildTBN(N)[0];
    B = cross(N, T);
}

// ── Value maps: one table-driven code path ─────────────────────────────────
// A value map replaces its input's value at the hit: RGB for a color3 input, the red channel for
// a float input, sampled with the hit UV. Data maps are not decoded; a colour map is decoded from
// its declared colour space by the sampler, like every other texture. The tables list the slot of
// every value map (kSlot*, gpu_types.slang): a new value map is a slot in a table and one line in
// the apply switch, nothing else. The first eighteen slots keep their maths.

/// How the red channel of a float map reaches its input: the treatment the scalar of the same
/// input gets from the format parser and the loader (MaterialKwTables.hpp, scene/MaterialLibrary.cpp),
/// applied after the unit conversion.
enum MapRange : uint {
    MapVerbatim = 0, ///< as read; the BSDF applies the input's OpenPBR range itself
    MapUnit,          ///< saturate: the inputs of the OpenPBR range [0, 1]
    MapNonNegative,   ///< max(0): specular_weight and transmission_dispersion_scale, range [0, inf)
    MapPhase,         ///< clamp to [-1, 1]: the two scatter anisotropies
    MapAtLeastOne     ///< max(1): the three IORs and the Abbe number, the loader's floor
};

/// The loader's unit conversions of OpenPBR's lengths (aether::kMetresPerOpenPbrLength and
/// aether::kNanometresPerOpenPbrThickness): a length map stores the texel in the input's OpenPBR unit.
static const float kMetresPerCentimetre = 0.01;
static const float kNanometresPerMicrometre = 1000.0;

static const uint kColorMapCount = 8u;
static const uint kColorMapSlots[kColorMapCount] = {
    kSlotBaseColor, kSlotSubsurfaceColor, kSlotTransmissionColor, kSlotTransmissionScatter,
    kSlotSpecularColor, kSlotSubsurfaceRadiusScale, kSlotCoatColor, kSlotFuzzColor};

static const uint kFloatMapCount = 25u;
/// In slot order. The two legacy roughness/metalness maps are read verbatim, as they always were
/// (the ORM convention); the weights are saturated, as they always were.
static const uint kFloatMapSlots[kFloatMapCount] = {
    kSlotCoatWeight, kSlotTransmissionWeight, kSlotSubsurfaceWeight, kSlotFuzzWeight,
    kSlotSpecularRoughness, kSlotBaseMetalness,
    kSlotBaseWeight, kSlotBaseDiffuseRoughness, kSlotSpecularWeight, kSlotSpecularRoughnessAnisotropy,
    kSlotSpecularIor, kSlotTransmissionDepth, kSlotTransmissionScatterAnisotropy, kSlotTransmissionDispersionScale,
    kSlotTransmissionDispersionAbbeNumber, kSlotSubsurfaceRadius, kSlotSubsurfaceScatterAnisotropy,
    kSlotCoatRoughness, kSlotCoatRoughnessAnisotropy, kSlotCoatIor, kSlotCoatDarkening,
    kSlotFuzzRoughness, kSlotThinFilmWeight, kSlotThinFilmThickness, kSlotThinFilmIor};
static const uint kFloatMapRanges[kFloatMapCount] = {
    MapRange.MapUnit, MapRange.MapUnit, MapRange.MapUnit, MapRange.MapUnit,
    MapRange.MapVerbatim, MapRange.MapVerbatim,
    MapRange.MapUnit, MapRange.MapVerbatim, MapRange.MapNonNegative, MapRange.MapUnit,
    MapRange.MapAtLeastOne, MapRange.MapVerbatim, MapRange.MapPhase, MapRange.MapNonNegative,
    MapRange.MapAtLeastOne, MapRange.MapVerbatim, MapRange.MapPhase,
    MapRange.MapUnit, MapRange.MapUnit, MapRange.MapAtLeastOne, MapRange.MapUnit,
    MapRange.MapUnit, MapRange.MapUnit, MapRange.MapNonNegative, MapRange.MapAtLeastOne};
static const float kFloatMapScales[kFloatMapCount] = {
    1.0, 1.0, 1.0, 1.0, 1.0, 1.0,
    1.0, 1.0, 1.0, 1.0,
    1.0, kMetresPerCentimetre, 1.0, 1.0,
    1.0, kMetresPerCentimetre, 1.0,
    1.0, 1.0, 1.0, 1.0,
    1.0, 1.0, kNanometresPerMicrometre, 1.0};

/// Replace the value of the color3 input a colour map is bound to.
void applyOpenPbrColorMap(inout GpuMaterial mat, uint slot, float3 rgb)
{
    switch (slot) {
    case kSlotBaseColor:             mat.baseColorWeight.xyz = rgb; return;
    case kSlotSubsurfaceColor:       mat.subsurfaceColorWeight.xyz = rgb; return;
    case kSlotTransmissionColor:     mat.transmissionColorWeight.xyz = rgb; return;
    case kSlotTransmissionScatter:   mat.transmissionScatter.xyz = rgb; return;
    case kSlotSpecularColor:         mat.specularColorWeight.xyz = rgb; return;
    case kSlotSubsurfaceRadiusScale: mat.subsurfaceRadiusScale.xyz = rgb; return;
    case kSlotCoatColor:             mat.coatColorWeight.xyz = rgb; return;
    case kSlotFuzzColor:             mat.fuzzColorWeight.xyz = rgb; return;
    }
}

/// The red channel of a float map after its unit conversion and range treatment.
float openPbrMapScalar(float red, uint range, float scale)
{
    float v = red * scale;
    if (range == MapRange.MapUnit) return saturate(v);
    if (range == MapRange.MapNonNegative) return max(v, 0.0);
    if (range == MapRange.MapPhase) return clamp(v, -1.0, 1.0);
    if (range == MapRange.MapAtLeastOne) return max(v, 1.0);
    return v;
}

/// Replace the value of the float input a map is bound to.
void applyOpenPbrFloatMap(inout GpuMaterial mat, uint slot, float v)
{
    switch (slot) {
    case kSlotCoatWeight:                    mat.coatColorWeight.w = v; return;
    case kSlotTransmissionWeight:            mat.transmissionColorWeight.w = v; return;
    case kSlotSubsurfaceWeight:              mat.subsurfaceColorWeight.w = v; return;
    case kSlotFuzzWeight:                    mat.fuzzColorWeight.w = v; return;
    case kSlotSpecularRoughness:             mat.specularRoughAnisoIor.x = v; return;
    case kSlotBaseMetalness:                 mat.baseMetalnessDiffRough.x = v; return;
    case kSlotBaseWeight:                    mat.baseColorWeight.w = v; return;
    case kSlotBaseDiffuseRoughness:          mat.baseMetalnessDiffRough.y = v; return;
    case kSlotSpecularWeight:                mat.specularColorWeight.w = v; return;
    case kSlotSpecularRoughnessAnisotropy:   mat.specularRoughAnisoIor.y = v; return;
    case kSlotSpecularIor:                   mat.specularRoughAnisoIor.z = v; return;
    case kSlotTransmissionDepth:             mat.transmissionParams.x = v; return;
    case kSlotTransmissionScatterAnisotropy: mat.transmissionScatter.w = v; return;
    case kSlotTransmissionDispersionScale:   mat.transmissionParams.z = v; return;
    case kSlotTransmissionDispersionAbbeNumber: mat.transmissionParams.w = v; return;
    case kSlotSubsurfaceRadius:              mat.subsurfaceRadiusScale.w = v; return;
    case kSlotSubsurfaceScatterAnisotropy:   mat.opacityFlagsPad.z = v; return;
    case kSlotCoatRoughness:                 mat.coatRoughAnisoIorDark.x = v; return;
    case kSlotCoatRoughnessAnisotropy:       mat.coatRoughAnisoIorDark.y = v; return;
    case kSlotCoatIor:                       mat.coatRoughAnisoIorDark.z = v; return;
    case kSlotCoatDarkening:                 mat.coatRoughAnisoIorDark.w = v; return;
    case kSlotFuzzRoughness:                 mat.fuzzRoughPad.x = v; return;
    case kSlotThinFilmWeight:                mat.thinFilmParams.z = v; return;
    case kSlotThinFilmThickness:             mat.thinFilmParams.x = v; return;
    case kSlotThinFilmIor:                   mat.thinFilmParams.y = v; return;
    }
}

/// Apply every colour map and float map bound to the material. The colour maps go first, then the
/// packed ORM map, then the float maps in slot order, so map_specular_roughness and
/// map_base_metalness (slots 16, 17) still replace the ORM channel they name when both are bound.
/// The emission maps are a product and stay in applyOpenPbrEmissionMaps (shared with the photon
/// sources); the frame maps and the opacity mask are resolved by applyOpenPbrTextureMaps.
void applyOpenPbrValueMaps(inout GpuMaterial mat, ISurfaceTextureSampler tex, TextureCoordinates c)
{
    for (uint i = 0u; i < kColorMapCount; ++i) {
        uint slot = kColorMapSlots[i];
        if (materialTextureSlot(mat, slot) != kNoTexture) {
            applyOpenPbrColorMap(mat, slot, tex.sampleTex(mat, slot, c).rgb);
        }
    }
    // [2] ORM: G = specular_roughness, B = base_metalness.
    if (mat.textureIndices.z != kNoTexture) {
        float3 orm = tex.sampleTex(mat, kSlotOrm, c).rgb;
        mat.specularRoughAnisoIor.x = orm.g;   // specular_roughness
        mat.baseMetalnessDiffRough.x = orm.b;  // base_metalness
    }
    for (uint i = 0u; i < kFloatMapCount; ++i) {
        uint slot = kFloatMapSlots[i];
        if (materialTextureSlot(mat, slot) != kNoTexture) {
            applyOpenPbrFloatMap(mat, slot, openPbrMapScalar(tex.sampleTex(mat, slot, c).r, kFloatMapRanges[i], kFloatMapScales[i]));
        }
    }
}

/// Apply the OpenPBR texture maps to @p mat and the raw hit normals/tangent, returning the
/// resolved shading frame. `wo` is the outgoing direction (toward the camera/previous vertex);
/// `rawShadingNormal` / `rawGeoNormal` are the pre-flip hit normals; `tangent` is the UV-aligned
/// surface tangent; `c` the texture coordinates of the hit (mesh UV and object-space data). The
/// material is mutated in place (every value map, emission, opacity).
SurfaceFrame applyOpenPbrTextureMaps(inout GpuMaterial mat,
                                     ISurfaceTextureSampler tex,
                                     float3 wo,
                                     float3 rawShadingNormal,
                                     float3 rawGeoNormal,
                                     float3 tangent,
                                     TextureCoordinates c)
{
    applyOpenPbrValueMaps(mat, tex, c);
    applyOpenPbrEmissionMaps(mat, tex, c);
    // [7] map_geometry_opacity — fold the textured mask into the material's presence
    // weight so every downstream reader of opacityFlagsPad.x (the estimator's
    // pass-through gate) sees the resolved α.
    mat.opacityFlagsPad.x = evalGeometryOpacity(mat, tex, c);

    // OpenPBR's geometry_normal (world space) replaces the shading normal when it is authored; the
    // zero vector is the specification's default, the unperturbed normal. Like the mesh normal, an
    // authored normal is turned to face the incoming ray (two-sided shading).
    const bool authoredNormal = dot(mat.geometryNormal.xyz, mat.geometryNormal.xyz) > 0.0;
    float3 N = authoredNormal ? normalize(mat.geometryNormal.xyz) : rawShadingNormal;
    if (dot(wo, N) < 0.0) {
        N = -N;
    }
    float3 geoN = dot(wo, rawGeoNormal) >= 0.0 ? rawGeoNormal : -rawGeoNormal;

    // [1] normal map — perturb the shading normal in a UV-aligned tangent frame.
    if (mat.textureIndices.y != kNoTexture) {
        float3 nTex = tex.sampleTex(mat, kSlotGeometryNormal, c).xyz * 2.0 - 1.0;
        float3 Tt = tangent - N * dot(N, tangent);
        if (dot(Tt, Tt) > 1.0e-12) {
            Tt = normalize(Tt);
            float3 Bt = cross(N, Tt);
            float3 Np = normalize(Tt * nTex.x + Bt * nTex.y + N * nTex.z);
            N = dot(wo, Np) >= 0.0 ? Np : N; // keep the perturbed normal on the visible side
        }
    }

    // Anisotropy frame: OpenPBR's geometry_tangent when it is authored (world space), else the
    // tangent of the texture coordinates in the plane of the shading normal, the default of the
    // reference implementation.
    float3 T;
    float3 B;
    const bool authoredTangent = dot(mat.geometryTangent.xyz, mat.geometryTangent.xyz) > 0.0;
    buildAnisotropyFrame(N, authoredTangent ? mat.geometryTangent.xyz : tangent, T, B);

    // [5] geometry_tangent — reorient the anisotropy frame. The map stores a tangent
    // direction (xy) in the UV-aligned tangent plane; rotate T/B accordingly.
    if (mat.textureIndices2.y != kNoTexture) {
        float2 tDir = tex.sampleTex(mat, kSlotGeometryTangent, c).xy * 2.0 - 1.0;
        float3 Tuv = tangent - N * dot(N, tangent);
        if (dot(Tuv, Tuv) > 1.0e-12 && dot(tDir, tDir) > 1.0e-12) {
            Tuv = normalize(Tuv);
            float3 Buv = cross(N, Tuv);
            float3 Tn = normalize(Tuv * tDir.x + Buv * tDir.y);
            T = Tn - N * dot(N, Tn);
            if (dot(T, T) > 1.0e-12) {
                T = normalize(T);
                B = cross(N, T);
            }
        }
    }

    // ── Coat frame ([4] coat_normal, [6] coat_tangent). `geometry_coat_tangent` is bound to
    //    the tangent of the geometry as well: the coat keeps the texture tangent in the plane
    //    of its normal until a coat tangent map turns it. A bound [5] turns the base only. ──
    // An authored geometry_coat_normal / geometry_coat_tangent (world space) is the frame's start
    // instead of the base normal / the UV tangent.
    const bool authoredCoatNormal = dot(mat.geometryCoatNormal.xyz, mat.geometryCoatNormal.xyz) > 0.0;
    float3 coatN = authoredCoatNormal ? normalize(mat.geometryCoatNormal.xyz) : N;
    if (dot(wo, coatN) < 0.0) {
        coatN = -coatN;
    }
    if (mat.textureIndices2.x != kNoTexture) {
        float3 nTex = tex.sampleTex(mat, kSlotGeometryCoatNormal, c).xyz * 2.0 - 1.0;
        float3 Tt = tangent - N * dot(N, tangent);
        if (dot(Tt, Tt) > 1.0e-12) {
            Tt = normalize(Tt);
            float3 Bt = cross(N, Tt);
            float3 Np = normalize(Tt * nTex.x + Bt * nTex.y + N * nTex.z);
            coatN = dot(wo, Np) >= 0.0 ? Np : N;
        }
    }
    float3 coatT;
    float3 coatB;
    const bool authoredCoatTangent = dot(mat.geometryCoatTangent.xyz, mat.geometryCoatTangent.xyz) > 0.0;
    buildAnisotropyFrame(coatN, authoredCoatTangent ? mat.geometryCoatTangent.xyz : tangent, coatT, coatB);
    if (mat.textureIndices2.z != kNoTexture) {
        float2 tDir = tex.sampleTex(mat, kSlotGeometryCoatTangent, c).xy * 2.0 - 1.0;
        float3 Tuv = tangent - coatN * dot(coatN, tangent);
        if (dot(Tuv, Tuv) > 1.0e-12 && dot(tDir, tDir) > 1.0e-12) {
            Tuv = normalize(Tuv);
            float3 Buv = cross(coatN, Tuv);
            float3 Tn = normalize(Tuv * tDir.x + Buv * tDir.y);
            float3 cT = Tn - coatN * dot(coatN, Tn);
            if (dot(cT, cT) > 1.0e-12) {
                coatT = normalize(cT);
                coatB = cross(coatN, coatT);
            }
        }
    }

    SurfaceFrame f;
    float3 meshN = normalize(rawShadingNormal);
    if (dot(wo, meshN) < 0.0) meshN = -meshN;
    f.normal    = N;
    f.meshNormal = meshN;
    f.geoNormal = geoN;
    f.T = T; f.B = B;
    f.coatN = coatN; f.coatT = coatT; f.coatB = coatB;
    // C7: side flag from the RAW (outward-winding, pre-flip) geometric normal — true when the
    // ray hit the back side (it is inside the dielectric), so the BSDF takes the exit branch.
    f.backface  = dot(wo, rawGeoNormal) < 0.0;
    return f;
}
