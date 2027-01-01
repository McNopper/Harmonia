/// gpu_types.slang — shared GPU struct layouts and constants.
///
/// Imported by both Hyperion (path tracer) and Theia (real-time renderer)
/// to guarantee a single authoritative definition of each struct.
/// Renderer-specific types (GpuInstance, GpuMeshlet, ray-payload, bindings)
/// stay in each renderer's own common.slang.

struct GpuVertex {
    float3 position;
    float  tangentX;    ///< Tangent vector X component (world space)
    float3 normal;
    float  tangentY;    ///< Tangent vector Y component (world space)
    float2 uv;
    float  tangentZ;    ///< Tangent vector Z component (world space)
    float  bitangentSign; ///< ±1 handedness: B = sign × (N × T)
};
typedef float GpuVertexSizeCheck[(sizeof(GpuVertex) == 48) ? 1 : -1]; ///< pinned to the CPU assert in harmonia/GpuTypes.hpp

struct GpuMaterial {
    float4 baseColorWeight;
    float4 baseMetalnessDiffRough; // x=metalness, y=diffuse roughness, z=textured-emission hit-only ownership
    float4 specularColorWeight;
    float4 specularRoughAnisoIor;
    float4 transmissionColorWeight;
    float4 transmissionParams;     ///< x = transmission_depth, y = unused (no shader reads it), z = dispersion_scale, w = dispersion_abbe_number
    float4 transmissionScatter;    ///< xyz = transmission_scatter albedo, w = transmission_scatter_anisotropy (g)
    float4 subsurfaceColorWeight;
    float4 subsurfaceRadiusScale; ///< xyz = subsurface_radius_scale, w = subsurface_radius (metres)
    uint4  textureIndices;  ///< bindless indices: [base_color, geometry_normal, orm, emission]; ~0u = none
    float4 thinFilmParams;  ///< x = thin_film_thickness (nanometres), y = thin_film_ior, z = thin_film_weight
    float4 coatColorWeight;
    float4 coatRoughAnisoIorDark;
    float4 fuzzColorWeight;
    /// x = fuzz_roughness; y = the material's row in the texture-metadata table plus one, as a
    /// float-encoded integer (0, the zero-initialized value = no metadata: every map is looked up
    /// with the identity); z = 1 when any map uses a projection other than uv (such a material
    /// needs object-space coordinates wherever it is sampled); w = unused.
    float4 fuzzRoughPad;
    float4 emissionColorLum;
    float4 opacityFlagsPad;  ///< x = opacity, y = flags, z = subsurface_scatter_anisotropy, w = thin_walled
    uint4  textureIndices2;  ///< bindless indices: [geometry_coat_normal, geometry_tangent, geometry_coat_tangent, opacity]; ~0u = none
    uint4  textureIndices3;  ///< [coat_weight, transmission_weight, subsurface_color, subsurface_weight]
    uint4  textureIndices4;  ///< [transmission_color, transmission_scatter, emission_luminance, fuzz_weight]
    uint4  textureIndices5;  ///< [specular_roughness, base_metalness, base_weight, base_diffuse_roughness]
    uint4  textureIndices6;  ///< [specular_weight, specular_color, specular_roughness_anisotropy, specular_ior]
    uint4  textureIndices7;  ///< [transmission_depth, transmission_scatter_anisotropy, transmission_dispersion_scale, transmission_dispersion_abbe_number]
    uint4  textureIndices8;  ///< [subsurface_radius, subsurface_radius_scale, subsurface_scatter_anisotropy, coat_color]
    uint4  textureIndices9;  ///< [coat_roughness, coat_roughness_anisotropy, coat_ior, coat_darkening]
    uint4  textureIndices10; ///< [fuzz_color, fuzz_roughness, thin_film_weight, thin_film_thickness]
    uint4  textureIndices11; ///< [thin_film_ior, unused, unused, unused]
    // OpenPBR's vector3 inputs, world space: geometry_normal, geometry_tangent, geometry_coat_normal,
    // geometry_coat_tangent. The zero vector is OpenPBR's default, the unperturbed normal / tangent.
    float4 geometryNormal;
    float4 geometryTangent;
    float4 geometryCoatNormal;
    float4 geometryCoatTangent;
};
typedef float GpuMaterialSizeCheck[(sizeof(GpuMaterial) == 496) ? 1 : -1]; ///< pinned to the CPU assert in harmonia/GpuTypes.hpp

/// How one map slot of a material is looked up — the per-map texture metadata of the Aether format
/// (`<map>_uv_scale`, `_uv_rotation`, `_uv_translation`, `_projection`), std430, 32 bytes. Rows of
/// kMaterialTextureSlots entries, one per material with any metadata, form the scene's
/// texture-metadata table; GpuMaterial::fuzzRoughPad.y is the material's row plus one (0 = none).
/// Pinned to GpuTextureMeta in harmonia/GpuTypes.hpp.
struct GpuTextureMeta {
    float4 uvScaleRotation;         ///< x, y = uv_scale; z, w = cos, sin of uv_rotation (counter-clockwise, degrees on the host)
    float4 uvTranslationProjection; ///< x, y = uv_translation; z = the projection (kTextureProjection*); w = unused
};
typedef float GpuTextureMetaSizeCheck[(sizeof(GpuTextureMeta) == 32) ? 1 : -1]; ///< pinned to the CPU assert

/// The projection of a map (Aether `<map>_projection`): where its texture coordinates come from, as
/// Blender's Image Texture node projects them (projectTextureCoordinates, below).
static const uint kTextureProjectionUV     = 0u; ///< the mesh texture coordinates (Blender: Flat)
static const uint kTextureProjectionBox    = 1u; ///< one of the three axis planes, by the object-space normal (projection_blend 0)
static const uint kTextureProjectionSphere = 2u; ///< the direction from the object-space point (0.5, 0.5, -0.5)
static const uint kTextureProjectionTube   = 3u; ///< the direction about the axis through that point, plus the height

/// The identity lookup: the mesh texture coordinates, no transform, the uv projection.
GpuTextureMeta identityTextureMeta() {
    GpuTextureMeta meta;
    meta.uvScaleRotation = float4(1.0, 1.0, 1.0, 0.0);
    meta.uvTranslationProjection = float4(0.0, 0.0, float(kTextureProjectionUV), 0.0);
    return meta;
}

/// The texture metadata of map slot `slot` of `mat`: its entry of the material's row of
/// `textureMeta`, or the identity when the material has no row (fuzzRoughPad.y = 0).
GpuTextureMeta materialTextureMeta(GpuMaterial mat, uint slot, StructuredBuffer<GpuTextureMeta> textureMeta) {
    const float rowPlusOne = mat.fuzzRoughPad.y;
    if (rowPlusOne <= 0.0) return identityTextureMeta();
    return textureMeta[(uint(rowPlusOne) - 1u) * kMaterialTextureSlots + slot];
}

/// True when any map slot of `mat` holds a texture. The shader-side twin of harmonia::hasAnyTextureSlot.
bool hasAnyTextureSlot(GpuMaterial mat) {
    for (uint slot = 0u; slot < kMaterialTextureSlots; ++slot) {
        if (materialTextureSlot(mat, slot) != kNoTexture) return true;
    }
    return false;
}

/// Where a map is sampled: the texture coordinates of the mesh at the hit, and the hit's position
/// and geometric normal in the object space of the instance, which the box, sphere and tube
/// projections read. Every field is required: a site that has no object-space data passes
/// textureCoordinatesWithoutObjectSpace (surface.slang), which makes any projection but uv
/// produce NaN — never untransformed mesh coordinates.
struct TextureCoordinates {
    float2 uv;
    float3 objectPosition;
    float3 objectNormal;
};

static const float kInvTwoPi = 0.15915494309;

/// Blender's `texco_remap_square` (Cycles intern/cycles/kernel/svm/image.h:45-48): the vector remapped
/// from the unit box [0, 1]^3 to [-1, 1]^3, `(co - 0.5) * 2`. Blender's object space is Z-up and
/// Aether's Y-up, Blender (x, y, z) is Aether (x, z, -y), so the box is Aether [0, 1] x [0, 1] x [-1, 0],
/// twice its center is (1, 1, -1), and the remapped vector is twice the offset from the center
/// (0.5, 0.5, -0.5).
float3 texcoRemapSquare(float3 p) {
    return 2.0 * p - float3(1.0, 1.0, -1.0);
}

/// 1 when `a` is greater than `b`, else 0 - Cycles' strict `>` as the saturated difference of two
/// steps: exact for every input, NaN included (0). The projections below use only arithmetic (step,
/// lerp, abs, atan2, acos), no select or branch inside: the GI megakernel inlines them at every
/// texture site, and the drivers' JIT time on that kernel is sensitive to control flow there (Theia
/// PLAN.md, the codegen cliff; measured on this machine for this module: the select-based forms
/// exceeded the 600 s creation bound, this form took 512 s, the T1 module 1.1 s).
float strictlyGreater(float a, float b) {
    return saturate(step(b, a) - step(a, b));
}

/// The coordinates the projection `projection` maps `c` to, before the UV transform: Blender's Image
/// Texture node projections as Cycles evaluates them at the default projection_blend of 0 (build
/// c90c5498ec8d), in Aether's Y-up object space, with v counted from the first row of the image (the
/// engine's convention; Blender counts from the last, so Blender's v -> 1 - v, the V flip of the OBJ
/// export). Aether README, Texture metadata. The box projection picks one plane by the object-space
/// normal; sphere and tube take the direction from the object-space point (0.5, 0.5, -0.5). A site
/// without object-space data (NaN) passes through atan2 and stays NaN.
float2 projectTextureCoordinates(uint projection, TextureCoordinates c) {
    float3 p = c.objectPosition;
    if (projection == kTextureProjectionBox) {
        // Cycles svm_node_tex_image_box (image.h:86-187) at blend = 0: the component of |N| that is
        // greater than both others picks the plane, Blender X first, then Y, then Z; when none is
        // (a tie), the "desperate mode" falls back to X. Blender X, Y, Z are Aether x, -z, y.
        float3 n = c.objectNormal;
        float3 an = abs(n);
        float gx = strictlyGreater(an.x, an.z) * strictlyGreater(an.x, an.y);
        float gy = strictlyGreater(an.z, an.x) * strictlyGreater(an.z, an.y);
        float gz = strictlyGreater(an.y, an.x) * strictlyGreater(an.y, an.z);
        float3 w = float3(1.0 - gy - gz, gy, gz);  // X when X wins and when nothing does
        // (N.x < 0 ? 1 - co.y : co.y, co.z) | (N.y > 0 ? 1 - co.x : co.x, co.z) | (N.z > 0 ? 1 - co.y : co.y, co.x),
        // with co.y = -p.z, N.y = -n.z, N.z = n.y and v flipped; the mirror is the strict test on the sign.
        float2 planeX = float2(lerp(-p.z, 1.0 + p.z, strictlyGreater(0.0, n.x)), 1.0 - p.y);
        float2 planeY = float2(lerp(p.x, 1.0 - p.x, strictlyGreater(0.0, n.z)), 1.0 - p.y);
        float2 planeZ = float2(lerp(-p.z, 1.0 + p.z, strictlyGreater(n.y, 0.0)), 1.0 - p.x);
        return w.x * planeX + w.y * planeY + w.z * planeZ;
    }
    if (projection == kTextureProjectionSphere) {
        // map_to_sphere (math_float3.h:808-826) on texco_remap_square(co): (0, 0) at the center, u = 0 on
        // the axis (atan2(0, -1) = pi gives u = 0 there), v = 1 - acos(co.z / |co|) / pi, flipped here.
        float3 d = texcoRemapSquare(p);
        float l = dot(d, d);
        float atCenter = 1.0 - strictlyGreater(l, 0.0);
        float onAxis = (1.0 - strictlyGreater(abs(d.x), 0.0)) * (1.0 - strictlyGreater(abs(d.z), 0.0));
        float u = 0.5 - atan2(d.x, lerp(-d.z, -1.0, onAxis)) * kInvTwoPi;
        float v = acos(clamp(d.y * rsqrt(max(l, 1.0e-30)), -1.0, 1.0)) * kInvPi;
        return lerp(float2(u, v), float2(0.0, 0.0), atCenter);
    }
    if (projection == kTextureProjectionTube) {
        // map_to_tube (math_float3.h:792-806): u from the direction about the axis through the center,
        // (0, 0) on the axis; v = (co.z + 1) / 2 = Blender p.z = p.y, flipped here.
        float3 d = texcoRemapSquare(p);
        float onAxis = (1.0 - strictlyGreater(abs(d.x), 0.0)) * (1.0 - strictlyGreater(abs(d.z), 0.0));
        float u = 0.5 - atan2(d.x, lerp(-d.z, -1.0, onAxis)) * kInvTwoPi;
        return lerp(float2(u, 1.0 - p.y), float2(0.0, 0.0), onAxis);
    }
    return c.uv;
}

/// True when `meta` is the identity lookup (the material's row holds defaults, or there is no row).
bool textureMetaIsIdentity(GpuTextureMeta meta) {
    return meta.uvScaleRotation.x == 1.0 && meta.uvScaleRotation.y == 1.0 &&
           meta.uvScaleRotation.z == 1.0 && meta.uvScaleRotation.w == 0.0 &&
           meta.uvTranslationProjection.x == 0.0 && meta.uvTranslationProjection.y == 0.0 &&
           meta.uvTranslationProjection.z == float(kTextureProjectionUV);
}

/// The texture coordinates a map with metadata `meta` samples at `c`: the projection of `c`, then
/// the UV transform p' = translation + Rot(rotation) * (scale * p), rotation counter-clockwise in
/// UV space. The identity returns the projected coordinates untouched, so a material without
/// metadata samples bit-identically to before the metadata existed.
float2 textureCoordinates(GpuTextureMeta meta, TextureCoordinates c) {
    if (textureMetaIsIdentity(meta)) return c.uv;
    float2 p = projectTextureCoordinates(uint(meta.uvTranslationProjection.z), c);
    float2 s = meta.uvScaleRotation.xy * p;
    const float cs = meta.uvScaleRotation.z;
    const float sn = meta.uvScaleRotation.w;
    return meta.uvTranslationProjection.xy + float2(s.x * cs - s.y * sn, s.x * sn + s.y * cs);
}

/// The bindless map slots of a GpuMaterial: one per `map_*` key of the Aether material format,
/// four per textureIndices* group. Slots 0-17 are the original eighteen; 18-40 are the maps of
/// the inputs that had none, in the order of OpenPBR's parameter reference (TextureSlot in
/// scene/Material.hpp). A shader that builds a GpuMaterial on the stack must set every group to
/// kNoTexture itself: the struct carries no defaults here.
static const uint kMaterialTextureSlots = 41u;
static const uint kSlotBaseColor = 0u;
static const uint kSlotGeometryNormal = 1u;
static const uint kSlotOrm = 2u;
static const uint kSlotEmissionColor = 3u;
static const uint kSlotGeometryCoatNormal = 4u;
static const uint kSlotGeometryTangent = 5u;
static const uint kSlotGeometryCoatTangent = 6u;
static const uint kSlotGeometryOpacity = 7u;
static const uint kSlotCoatWeight = 8u;
static const uint kSlotTransmissionWeight = 9u;
static const uint kSlotSubsurfaceColor = 10u;
static const uint kSlotSubsurfaceWeight = 11u;
static const uint kSlotTransmissionColor = 12u;
static const uint kSlotTransmissionScatter = 13u;
static const uint kSlotEmissionLuminance = 14u;
static const uint kSlotFuzzWeight = 15u;
static const uint kSlotSpecularRoughness = 16u;
static const uint kSlotBaseMetalness = 17u;
static const uint kSlotBaseWeight = 18u;
static const uint kSlotBaseDiffuseRoughness = 19u;
static const uint kSlotSpecularWeight = 20u;
static const uint kSlotSpecularColor = 21u;
static const uint kSlotSpecularRoughnessAnisotropy = 22u;
static const uint kSlotSpecularIor = 23u;
static const uint kSlotTransmissionDepth = 24u;
static const uint kSlotTransmissionScatterAnisotropy = 25u;
static const uint kSlotTransmissionDispersionScale = 26u;
static const uint kSlotTransmissionDispersionAbbeNumber = 27u;
static const uint kSlotSubsurfaceRadius = 28u;
static const uint kSlotSubsurfaceRadiusScale = 29u;
static const uint kSlotSubsurfaceScatterAnisotropy = 30u;
static const uint kSlotCoatColor = 31u;
static const uint kSlotCoatRoughness = 32u;
static const uint kSlotCoatRoughnessAnisotropy = 33u;
static const uint kSlotCoatIor = 34u;
static const uint kSlotCoatDarkening = 35u;
static const uint kSlotFuzzColor = 36u;
static const uint kSlotFuzzRoughness = 37u;
static const uint kSlotThinFilmWeight = 38u;
static const uint kSlotThinFilmThickness = 39u;
static const uint kSlotThinFilmIor = 40u;

/// The group of bindless indices holding slots 4*group .. 4*group+3 (textureIndices, textureIndices2, ...).
uint4 materialTextureSlots(GpuMaterial mat, uint group) {
    switch (group) {
    case 0u: return mat.textureIndices;
    case 1u: return mat.textureIndices2;
    case 2u: return mat.textureIndices3;
    case 3u: return mat.textureIndices4;
    case 4u: return mat.textureIndices5;
    case 5u: return mat.textureIndices6;
    case 6u: return mat.textureIndices7;
    case 7u: return mat.textureIndices8;
    case 8u: return mat.textureIndices9;
    case 9u: return mat.textureIndices10;
    case 10u: return mat.textureIndices11;
    default: return kNoTexture.xxxx;
    }
}

/// The bindless index bound to map slot `slot` (kMaterialTextureSlots of them), kNoTexture when none.
uint materialTextureSlot(GpuMaterial mat, uint slot) {
    if (slot >= kMaterialTextureSlots) return kNoTexture;
    uint4 group = materialTextureSlots(mat, slot >> 2u);
    uint lane = slot & 3u;
    return lane == 0u ? group.x : lane == 1u ? group.y : lane == 2u ? group.z : group.w;
}

void setTextureSlotLane(inout uint4 group, uint lane, uint idx) {
    if (lane == 0u) group.x = idx;
    else if (lane == 1u) group.y = idx;
    else if (lane == 2u) group.z = idx;
    else group.w = idx;
}

/// Bind bindless index `idx` to map slot `slot` (kMaterialTextureSlots of them); a slot out of range
/// is ignored. The shader-side twin of harmonia::scene::Material::setTextureIndex.
void bindTextureSlot(inout GpuMaterial mat, uint slot, uint idx) {
    if (slot >= kMaterialTextureSlots) return;
    switch (slot >> 2u) {
    case 0u: setTextureSlotLane(mat.textureIndices, slot & 3u, idx); return;
    case 1u: setTextureSlotLane(mat.textureIndices2, slot & 3u, idx); return;
    case 2u: setTextureSlotLane(mat.textureIndices3, slot & 3u, idx); return;
    case 3u: setTextureSlotLane(mat.textureIndices4, slot & 3u, idx); return;
    case 4u: setTextureSlotLane(mat.textureIndices5, slot & 3u, idx); return;
    case 5u: setTextureSlotLane(mat.textureIndices6, slot & 3u, idx); return;
    case 6u: setTextureSlotLane(mat.textureIndices7, slot & 3u, idx); return;
    case 7u: setTextureSlotLane(mat.textureIndices8, slot & 3u, idx); return;
    case 8u: setTextureSlotLane(mat.textureIndices9, slot & 3u, idx); return;
    case 9u: setTextureSlotLane(mat.textureIndices10, slot & 3u, idx); return;
    case 10u: setTextureSlotLane(mat.textureIndices11, slot & 3u, idx); return;
    }
}

/// Set every map slot of a material built on the stack to "no texture".
void unbindAllTextureSlots(inout GpuMaterial mat) {
    mat.textureIndices = kNoTexture.xxxx;
    mat.textureIndices2 = kNoTexture.xxxx;
    mat.textureIndices3 = kNoTexture.xxxx;
    mat.textureIndices4 = kNoTexture.xxxx;
    mat.textureIndices5 = kNoTexture.xxxx;
    mat.textureIndices6 = kNoTexture.xxxx;
    mat.textureIndices7 = kNoTexture.xxxx;
    mat.textureIndices8 = kNoTexture.xxxx;
    mat.textureIndices9 = kNoTexture.xxxx;
    mat.textureIndices10 = kNoTexture.xxxx;
    mat.textureIndices11 = kNoTexture.xxxx;
}

/// Tagged-union emissive descriptor for NEE direct sampling (std430, 80 bytes = 5×float4).
/// Edge vectors and emission components share float4 w-channels to avoid padding.
/// kind_pad.x selects the branch (kEmissiveTriangle / kEmissiveSphere): triangles use
/// v0/edge1/edge2/normal; spheres use the world-space center (v0_area.xyz) + radius
/// (v0_area.w) and reuse only the emission w-channels (edge1/edge2/normal xyz unused).
struct GpuEmissiveTriangle {
    float4 v0_area;      ///< tri: xyz=v0, w=area | sphere: xyz=center, w=radius
    float4 edge1_emitR;  ///< tri: xyz=edge1, w=emission.r | sphere: w=emission.r
    float4 edge2_emitG;  ///< tri: xyz=edge2, w=emission.g | sphere: w=emission.g
    float4 normal_emitB; ///< tri: xyz=face normal, w=emission.b | sphere: w=emission.b
    uint4  kind_pad;     ///< kind, material, instance, primitive (collectable light ownership)
};

/// Emissive light kind constants — match the EmissiveKind C++ enum in GpuTypes.hpp.
static const uint kEmissiveTriangle = 0u;
static const uint kEmissiveSphere   = 1u;

/// Per-instance visibility behavior independent of TLAS masks and material opacity.
static const uint kInstanceFlagMatte = 1u; ///< opaque primary-camera-ray black holdout

/// GPU light descriptor.  intensity is the light's photometric value, unchanged from
/// Light::toGpu(): rect / sky luminance [cd/m²], point / spot luminous intensity [cd],
/// directional illuminance [lux] - the same scale as emissive materials and the environment.
struct GpuLight {
    float3 position;  float  typeF;     ///< asuint(typeF) == LightType constant
    float3 direction; float  range;     ///< attenuation cutoff; 0 = infinite
    float3 color;     float  intensity; ///< photometric (cd/m², cd, or lux)
    float  halfWidth;                   ///< rect: half extent along the rolled in-plane axis
    float  halfHeight;                  ///< rect: half extent along the perpendicular in-plane axis
    float  cosInner;                    ///< spot: cos(inner half angle); rect: roll about the normal [rad]
    float  cosOuter;                    ///< spot: cos(outer half angle)
};

/// Light type constants — match the LightType C++ enum in GpuTypes.hpp.
static const uint kLightRect        = 0;
static const uint kLightPoint       = 1;
static const uint kLightSpot        = 2;
static const uint kLightDirectional = 3;
static const uint kLightSky         = 4;

/// Mathematical constants.
static const float kPi       = 3.14159265359;
static const float kInvPi    = 0.31830988618;
static const float kHalfPi   = 1.57079632679; ///< π/2

/// Ray-tracing epsilon for surface self-intersection avoidance.
static const float kRayEpsilon = 0.001;

/// Epsilon for volumetric random-walk segments (much smaller than kRayEpsilon: dense media have
/// free-flight distances below kRayEpsilon). Shared by both renderers' medium walk.
static const float kMediumEpsilon = 1.0e-5;

/// Epsilon for resuming a ray after a NULL interaction — the OpenPBR `geometry_opacity`
/// pass-through, where the ambient-medium side of lerp(ambient, surface, alpha) was selected.
/// Deliberately far below kRayEpsilon: nothing is scattered off a shading normal here, the
/// SAME ray continues, so the only thing to step over is the surface just crossed. Using the
/// scattering epsilon would make the continuation skip every surface within 1 mm of the
/// cut-out — dropping the ray straight through coincident geometry (a cut-out object resting
/// on a floor lands *inside* the floor) and rendering the hole black.
static const float kNullInteractionEpsilon = 1.0e-5;

/// Effective infinity for ray TMax / hit-distance comparisons.
static const float kInf = 1.0e30;

/// Minimum path depth before Russian Roulette path termination is applied.
static const uint kRRMinDepth = 3u;

/// Sentinel: a material texture slot holds no texture (matches the host-side `kNoTexture`).
static const uint kNoTexture = 0xFFFFFFFFu;

/// Rec.2020 luminance coefficients (ITU-R BT.2020).
static const float3 kRec2020Luma = float3(0.2627, 0.6780, 0.0593);

/// TLAS instance mask — all instances visible.
static const uint kInstanceMaskAll = 0xFFu;
