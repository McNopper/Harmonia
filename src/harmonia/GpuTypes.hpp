#ifndef HARMONIA_GPUTYPES_HPP
#define HARMONIA_GPUTYPES_HPP

#include <volk/volk.h>

#include <cstddef>
#include <cstdint>
#include <slang-math/slang-math.hpp>
#include <type_traits>

namespace harmonia {

/// Tone mapper selection (matches PushConstants::tonemapper and tonemap.slang switch).
/// Applied only for SDR and Display P3 output; HDR paths (HDR10/HLG/scRGB) use their
/// own transfer functions and ignore this field.
enum class Tonemapper : std::uint32_t {
    eACES = 0,           ///< ACES RRT+ODT (Stephen Hill fit)   — filmic, high contrast
    eAgX = 1,            ///< AgX (Troy Sobotka, 2022)          — wide DR, natural highlight rolloff
    eReinhard = 2,       ///< Luminance-preserving Reinhard      — simple, smooth, no colour shift
    eHable = 3,          ///< Hable / Uncharted-2 filmic         — moderate contrast, reference
    eACES10SDRVideo = 4, ///< Full Academy RRT 1.0.3 + sRGB ODT 1.0.3, not the Hill fit
};

/// Scene light types (matches GpuLight::type field and shader constants).
enum class LightType : std::uint32_t {
    Rect = 0,        ///< Area / rectangular emitter  — intensity in cd/m² (nits)
    Point = 1,       ///< Omnidirectional point light  — intensity in cd or lm
    Spot = 2,        ///< Cone spot light              — intensity in cd or lm
    Directional = 3, ///< Infinitely distant parallel  — intensity in lux
    Sky = 4,         ///< IBL sky dome                 — intensity in cd/m²
};

struct GpuVertex {
    sm::float3 position;
    float tangentX = 0.0f; ///< Tangent vector X component (world space)
    sm::float3 normal;
    float tangentY = 0.0f; ///< Tangent vector Y component (world space)
    sm::float2 uv;
    float tangentZ = 0.0f;      ///< Tangent vector Z component (world space)
    float bitangentSign = 0.0f; ///< ±1 handedness of the bitangent (B = sign × (N × T))
};

struct GpuMaterial {
    sm::float4 baseColorWeight;
    sm::float4
        baseMetalnessDiffRough; ///< x = metalness, y = diffuse roughness, z = textured-emission hit-only ownership
    sm::float4 specularColorWeight;
    sm::float4 specularRoughAnisoIor;
    sm::float4 transmissionColorWeight;
    sm::float4 transmissionParams;  ///< x = transmission_depth in metres (OpenPBR stores centimetres; the
                                    ///< loader converts), y = unused (no shader reads it), z =
                                    ///< dispersion_scale, w = dispersion_abbe_number
    sm::float4 transmissionScatter; ///< xyz = transmission_scatter (single-scatter albedo), w =
                                    ///< transmission_scatter_anisotropy (g)
    sm::float4 subsurfaceColorWeight;
    sm::float4 subsurfaceRadiusScale; ///< xyz = subsurface_radius_scale, w = subsurface_radius in metres (OpenPBR
                                      ///< stores centimetres; the loader converts)
    sm::uint4 textureIndices;  ///< bindless texture indices: [base_color, geometry_normal, orm, emission]; ~0u = none
    sm::float4 thinFilmParams; ///< x = thin_film_thickness in nanometres (OpenPBR stores micrometres; the
                               ///< loader converts), y = thin_film_ior, z = thin_film_weight
    sm::float4 coatColorWeight;
    sm::float4 coatRoughAnisoIorDark;
    sm::float4 fuzzColorWeight;
    /// x = fuzz_roughness; y = the material's row in the texture-metadata table (`textureMeta`)
    /// plus one, as a float-encoded integer — 0, the zero-initialized value, means the material has
    /// no metadata and every map is looked up with the identity; z = 1 when any map of the material
    /// uses a projection other than `uv` (such a material needs object-space coordinates wherever
    /// it is sampled); w = unused.
    sm::float4 fuzzRoughPad;
    sm::float4
        emissionColorLum; ///< xyz = emission_color (linear Rec.2020), w = emission_luminance in cd/m² (OpenPBR spec)
    sm::float4 opacityFlagsPad; ///< x = geometry_opacity, y = flags, z = subsurface_scatter_anisotropy, w =
                                ///< geometry_thin_walled
    sm::uint4 textureIndices2;  ///< bindless indices: [geometry_coat_normal, geometry_tangent, geometry_coat_tangent,
                                ///< opacity]; ~0u = none
    sm::uint4 textureIndices3{~0u,
                              ~0u,
                              ~0u,
                              ~0u}; ///< [coat_weight, transmission_weight, subsurface_color, subsurface_weight]
    sm::uint4 textureIndices4{~0u,
                              ~0u,
                              ~0u,
                              ~0u}; ///< [transmission_color, transmission_scatter, emission_luminance, fuzz_weight]
    sm::uint4 textureIndices5{~0u, ~0u, ~0u, ~0u}; ///< [specular_roughness, base_metalness, base_weight,
                                                   ///< base_diffuse_roughness]
    sm::uint4 textureIndices6{~0u, ~0u, ~0u, ~0u}; ///< [specular_weight, specular_color,
                                                   ///< specular_roughness_anisotropy, specular_ior]
    sm::uint4 textureIndices7{~0u,
                              ~0u,
                              ~0u,
                              ~0u}; ///< [transmission_depth, transmission_scatter_anisotropy,
                                    ///< transmission_dispersion_scale, transmission_dispersion_abbe_number]
    sm::uint4 textureIndices8{~0u, ~0u, ~0u, ~0u};  ///< [subsurface_radius, subsurface_radius_scale,
                                                    ///< subsurface_scatter_anisotropy, coat_color]
    sm::uint4 textureIndices9{~0u, ~0u, ~0u, ~0u};  ///< [coat_roughness, coat_roughness_anisotropy, coat_ior,
                                                    ///< coat_darkening]
    sm::uint4 textureIndices10{~0u, ~0u, ~0u, ~0u}; ///< [fuzz_color, fuzz_roughness, thin_film_weight,
                                                    ///< thin_film_thickness]
    sm::uint4 textureIndices11{~0u, ~0u, ~0u, ~0u}; ///< [thin_film_ior, unused, unused, unused]
    /// OpenPBR's vector3 inputs, world space: geometry_normal, geometry_tangent,
    /// geometry_coat_normal, geometry_coat_tangent. The zero vector is OpenPBR's default, the
    /// unperturbed normal / tangent of the geometry.
    sm::float4 geometryNormal{0.0F, 0.0F, 0.0F, 0.0F};
    sm::float4 geometryTangent{0.0F, 0.0F, 0.0F, 0.0F};
    sm::float4 geometryCoatNormal{0.0F, 0.0F, 0.0F, 0.0F};
    sm::float4 geometryCoatTangent{0.0F, 0.0F, 0.0F, 0.0F};
};

// GpuInstance is renderer-specific (path-tracer index layout vs rasterizer meshlet
// layout) and is defined by each renderer alongside its own Scene.

/// How one map slot of a material is looked up: the per-map texture metadata of the Aether format
/// (`<map>_uv_scale`, `_uv_rotation`, `_uv_translation`, `_projection`), as the shaders apply it
/// (`textureCoordinates` in gpu_types.slang). The wrap modes and the filter of a map live in the
/// VkSampler bound for it (scene::SamplerCache), not here.
///
/// std430, 32 bytes. Rows of `kMaterialTextureSlots` entries, one per material that has any
/// metadata, make up the scene's texture-metadata table; `GpuMaterial::fuzzRoughPad.y` is the
/// material's row plus one (0 = no row).
struct GpuTextureMeta {
    /// x, y = uv_scale; z, w = cos and sin of uv_rotation (degrees counter-clockwise in UV space,
    /// converted once on the host).
    sm::float4 uvScaleRotation{1.0F, 1.0F, 1.0F, 0.0F};
    /// x, y = uv_translation; z = the projection, a TextureProjection value as a float; w = unused.
    sm::float4 uvTranslationProjection{0.0F, 0.0F, 0.0F, 0.0F};

    [[nodiscard]] constexpr bool isIdentity() const noexcept { return *this == GpuTextureMeta{}; }
    [[nodiscard]] constexpr bool operator==(const GpuTextureMeta&) const noexcept = default;
};

/// The projection of a map (`<map>_projection` in Aether): where its texture coordinates come
/// from. The values are the ones the shaders compare `uvTranslationProjection.z` against
/// (`kTextureProjection*` in gpu_types.slang).
enum class TextureProjection : std::uint32_t {
    UV = 0,
    Box = 1,
    Sphere = 2,
    Tube = 3,
};

/// Emissive light kind discriminator (matches the kEmissive* shader constants in
/// gpu_types.slang). Carried in GpuEmissiveTriangle::kind_pad.x so one buffer can hold
/// mixed triangle + analytic-sphere emitters behind a single power-proportional CDF.
enum class EmissiveKind : std::uint32_t {
    Triangle = 0, ///< triangular area emitter (v0/edge1/edge2 + area)
    Sphere = 1,   ///< analytic sphere emitter (center + radius; solid-angle cone sampling)
};

/// Tagged-union emissive descriptor for NEE direct sampling (std430, 80 bytes = 5×float4).
/// Edge vectors and emission components share float4 w-channels to avoid padding.
/// `kind_pad.x` selects the branch: triangles use v0/edge1/edge2/normal; spheres use the
/// world-space center (v0_area.xyz) + radius (v0_area.w) and reuse only the emission
/// w-channels (edge1/edge2/normal xyz are unused for spheres).
struct GpuEmissiveTriangle {
    sm::float4 v0_area;      ///< tri: xyz = v0 world, w = area | sphere: xyz = center, w = radius
    sm::float4 edge1_emitR;  ///< tri: xyz = edge1 (v1-v0) world, w = emission.r | sphere: w = emission.r
    sm::float4 edge2_emitG;  ///< tri: xyz = edge2 (v2-v0) world, w = emission.g | sphere: w = emission.g
    sm::float4 normal_emitB; ///< tri: xyz = face normal (unit) world, w = emission.b | sphere: w = emission.b
    sm::uint4 kind_pad;      ///< kind, material, instance, primitive (collectable light ownership)
};

/// GPU-side light descriptor (std430, 64 bytes).
///
/// `intensity` is the light's photometric value, passed through unchanged by
/// Light::toGpu(). Scene-linear radiance is photometric everywhere (the
/// environment and emissive materials reach the shaders in cd/m² too), so:
///   Rect / Sky   : luminance         [cd/m²]
///   Point / Spot : luminous intensity [cd]     (cd/m² = lux at distance d)
///   Directional  : illuminance       [lux]
///
/// The last four slots depend on `type`:
///   halfWidth, halfHeight  rect: half extents along the rolled axis and the
///                          perpendicular in-plane axis; 0 for the others
///   cosInner, cosOuter     spot: cos(inner half angle), cos(outer half angle)
///   cosInner               rect: roll about the normal in radians, measured
///                          from the canonical in-plane frame the sampling
///                          shaders build from the normal (0 = that frame)
struct GpuLight {
    sm::float3 position;
    float type = 0.0f; ///< reinterpret_cast<std::uint32_t> → LightType
    sm::float3 direction;
    float range = 0.0f; ///< attenuation cutoff; 0 = infinite
    sm::float3 color;
    float intensity = 0.0f;  ///< photometric (see above)
    float halfWidth = 0.0f;  ///< rect half-width  / others 0
    float halfHeight = 0.0f; ///< rect half-height / others 0
    float cosInner = 0.0f;   ///< spot inner cone cos(angle) / rect roll (radians)
    float cosOuter = 0.0f;   ///< spot outer cone cos(angle)
};

struct CameraData {
    sm::float4x4 invView;
    sm::float4x4 invProj;
    sm::float4 position;
    float lensRadius = 0.0f;
    float focusDistance = 0.0f;
    std::uint32_t frameIndex = 0;
    std::uint32_t maxDepth = 0;
    float exposure = 0.0f; ///< pre-computed from EV100: 1 / (1.2 * 2^EV100), see utils::ColorSpace::ev100ToExposure
    float _padCam[3] = {};
};

struct PushConstants {
    std::uint32_t frameIndex = 0;
    std::uint32_t maxDepth = 0;
    std::uint32_t rngSeed = 0;
    float envLuminanceScale = 0.0f;
    std::uint32_t lightCount = 0;            ///< number of active GpuLights in the light buffer
    std::uint32_t analyticLightCount = 0;    ///< analytic prefix, before synthesized emissive lights
    std::uint32_t outputColorSpace = 0;      ///< OutputColorSpace enum value (used by tonemap pass)
    std::uint32_t samplesPerPixel = 0;       ///< samples per pixel this dispatch
    std::uint32_t hasEnvMap = 0;             ///< 1 = IBL env map is bound in set1/binding6, 0 = procedural sky
    std::uint32_t emissiveTriangleCount = 0; ///< number of emissive triangles for NEE area sampling (0 = disabled)
    std::uint32_t envImportanceWidth = 0;    ///< CDF grid width for env importance sampling (0 = disabled)
    std::uint32_t envImportanceHeight = 0;   ///< CDF grid height for env importance sampling
    std::uint32_t tonemapper = 0;            ///< Tonemapper enum value; SDR/P3 only (0 = eACES)
    std::uint32_t workingColorSpace =
        0; ///< harmonia::utils::ColorSpace::WorkingColorSpace (0 = lin Rec.2020, 1 = lin Rec.709)
    std::uint32_t smsPartitionResolution = 0; ///< nonzero enables SMS; N=1 is its unpartitioned limit
    VkDeviceAddress smsWork = 0;              ///< optional per-sample frozen SMS work, same ABI in both renderers
    /// Distance haze of the scene ([haze] in the scene file, `shaders/haze.slang`):
    /// the extinction per metre at height zero, and the height in metres at which
    /// it has fallen to 1/e. 0 = no haze.
    float hazeDensity = 0.0f;
    float hazeHeight = 0.0f;
    /// Lens glare (the tone mapper): the share of the glare texture that is
    /// added to the frame before the tone curve. 0 = no glare.
    float glareStrength = 0.0f;
    /// Light-path AOV (`LIGHT_PATH_AOV_DESIGN.md`): 1 = decompose each path's radiance into
    /// the Cycles-compatible `AovBuckets` alongside the beauty. Pure instrumentation — when 0
    /// the estimator is bit-identical and no bucket is written. Shared so both renderers gate
    /// the same readout. Occupies the block's tail padding (offset 84), so sizeof stays 88.
    std::uint32_t aovEnabled = 0;
};

/// TLAS instance mask bit used in TraceRay InstanceInclusionMask comparisons.
/// All instances use the default mask (all-bits-set); no per-type masking is needed
/// since shadow rays stop just before the emissive surface via a calibrated tMax.
static constexpr std::uint32_t kInstanceMaskAll = 0xFFU; ///< all instances visible

static_assert(std::is_trivially_copyable_v<GpuVertex>);

/// Sentinel texture index: slot holds no texture.
static constexpr std::uint32_t kNoTexture = ~0u;

/// The bindless map slots of a GpuMaterial: one per `map_*` key of the Aether material format,
/// four per `textureIndices*` group, slots 0–3 in `textureIndices` and slots 4·g … 4·g+3 in
/// `textureIndices(g+1)`. Slots 0–17 are the original eighteen; 18–40 are the maps of the inputs
/// that had none, in the order of OpenPBR's parameter reference (the names are the `TextureSlot`
/// enum of `scene/Material.hpp`). The three lanes after the last slot are unused.
static constexpr std::uint32_t kMaterialTextureSlots = 41;
static constexpr std::uint32_t kMaterialTextureSlotGroups = 12;

/// The group of bindless indices that holds map slot @p slot, or nullptr when the slot is out of
/// range. The one place the slot-to-field mapping lives on the host; a const material yields a
/// const group.
template <typename MaterialRef>
[[nodiscard]] auto textureSlotGroup(MaterialRef&& material, std::uint32_t slot) noexcept
    -> decltype(&material.textureIndices) {
    if (slot >= kMaterialTextureSlots) {
        return nullptr;
    }
    switch (slot >> 2) {
    case 0:
        return &material.textureIndices;
    case 1:
        return &material.textureIndices2;
    case 2:
        return &material.textureIndices3;
    case 3:
        return &material.textureIndices4;
    case 4:
        return &material.textureIndices5;
    case 5:
        return &material.textureIndices6;
    case 6:
        return &material.textureIndices7;
    case 7:
        return &material.textureIndices8;
    case 8:
        return &material.textureIndices9;
    case 9:
        return &material.textureIndices10;
    case 10:
        return &material.textureIndices11;
    default:
        return nullptr;
    }
}

/// True when any of the `kMaterialTextureSlots` map slots of @p material holds a texture index:
/// the one host-side predicate over "is this material textured". A const material is fine.
template <typename MaterialRef> [[nodiscard]] bool hasAnyTextureSlot(MaterialRef&& material) noexcept {
    for (std::uint32_t slot = 0; slot < kMaterialTextureSlots; ++slot) {
        if (const auto* group = textureSlotGroup(material, slot);
            group != nullptr && (*group)[static_cast<std::int32_t>(slot & 3U)] != kNoTexture) {
            return true;
        }
    }
    return false;
}

static_assert(std::is_trivially_copyable_v<GpuMaterial>);
static_assert(std::is_trivially_copyable_v<GpuTextureMeta>);
static_assert(std::is_trivially_copyable_v<GpuLight>);
static_assert(std::is_trivially_copyable_v<GpuEmissiveTriangle>);
static_assert(std::is_trivially_copyable_v<CameraData>);
static_assert(std::is_trivially_copyable_v<PushConstants>);

static_assert(sizeof(GpuVertex) == 48);
static_assert(sizeof(GpuMaterial) == 496);
static_assert(sizeof(GpuTextureMeta) == 32);
static_assert(sizeof(GpuLight) == 64);
static_assert(sizeof(GpuEmissiveTriangle) == 80);
static_assert(sizeof(CameraData) == 176);
/// The PushConstants block ends with a float after an 8-byte member, so its
/// size is rounded up to the alignment of that member.
static_assert(sizeof(PushConstants) == 88);
static_assert(offsetof(PushConstants, outputColorSpace) == 24);
static_assert(offsetof(PushConstants, tonemapper) == 48);
static_assert(offsetof(PushConstants, workingColorSpace) == 52);
static_assert(offsetof(PushConstants, glareStrength) == 80);
static_assert(offsetof(PushConstants, aovEnabled) == 84);

} // namespace harmonia

#endif // HARMONIA_GPUTYPES_HPP
