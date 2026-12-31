#ifndef HARMONIA_SCENE_MATERIAL_HPP
#define HARMONIA_SCENE_MATERIAL_HPP

#include <algorithm>
#include <cstdint>
#include <slang-math/slang-math.hpp>

#include "harmonia/GpuTypes.hpp"

namespace harmonia::scene {

/// The bindless map slots of GpuMaterial: one per `map_*` key of the Aether material format.
/// Slots 0-17 are the original eighteen, in their historical order; 18-40 are the maps of the
/// inputs that had none, in the order of OpenPBR's parameter reference. The slots of the format
/// and the shader table (`shaders/surface.slang`) are the same numbers.
enum class TextureSlot : std::uint32_t {
    BaseColor = 0,
    GeometryNormal,
    Orm, ///< packed: specular_roughness (G) and base_metalness (B)
    EmissionColor,
    GeometryCoatNormal,
    GeometryTangent,
    GeometryCoatTangent,
    GeometryOpacity,
    CoatWeight,
    TransmissionWeight,
    SubsurfaceColor,
    SubsurfaceWeight,
    TransmissionColor,
    TransmissionScatter,
    EmissionLuminance,
    FuzzWeight,
    SpecularRoughness,
    BaseMetalness,
    BaseWeight,
    BaseDiffuseRoughness,
    SpecularWeight,
    SpecularColor,
    SpecularRoughnessAnisotropy,
    SpecularIor,
    TransmissionDepth,
    TransmissionScatterAnisotropy,
    TransmissionDispersionScale,
    TransmissionDispersionAbbeNumber,
    SubsurfaceRadius,
    SubsurfaceRadiusScale,
    SubsurfaceScatterAnisotropy,
    CoatColor,
    CoatRoughness,
    CoatRoughnessAnisotropy,
    CoatIor,
    CoatDarkening,
    FuzzColor,
    FuzzRoughness,
    ThinFilmWeight,
    ThinFilmThickness,
    ThinFilmIor,
};
static_assert(static_cast<std::uint32_t>(TextureSlot::ThinFilmIor) + 1 == kMaterialTextureSlots);
static_assert(kMaterialTextureSlotGroups == 12);

class Material {
  public:
    // opacityFlagsPad.y selects the delta-mode of the surface; the values must
    // match the decoder in bsdf_shared.slang.
    inline static constexpr float kDeltaModeNone = 0.0f;   // microfacet opaque
    inline static constexpr float kDeltaModeGlass = 2.0f;  // delta transmission
    inline static constexpr float kDeltaModeMirror = 3.0f; // delta reflection
    [[nodiscard]] static Material diffuse(sm::float3 color, float roughness = 1.0f, float specIor = 1.5f) {
        Material material;
        material.m_gpu.baseColorWeight = sm::float4(sm::max(color, sm::float3{0.0f, 0.0f, 0.0f}), 1.0f);
        material.m_gpu.baseMetalnessDiffRough = sm::float4{0.0f, sm::saturate(roughness), 0.0f, 0.0f};
        material.m_gpu.specularColorWeight = sm::float4{1.0f, 1.0f, 1.0f, 1.0f};
        material.m_gpu.specularRoughAnisoIor = sm::float4{sm::saturate(roughness), 0.0f, std::max(specIor, 1.0f), 0.0f};
        material.m_gpu.transmissionColorWeight = sm::float4{1.0f, 1.0f, 1.0f, 0.0f};
        material.m_gpu.subsurfaceRadiusScale = sm::float4{1.0f, 1.0f, 1.0f, 1.0f};
        material.m_gpu.textureIndices = sm::uint4{kNoTexture, kNoTexture, kNoTexture, kNoTexture};
        material.m_gpu.textureIndices2 = sm::uint4{kNoTexture, kNoTexture, kNoTexture, kNoTexture};
        material.m_gpu.coatColorWeight = sm::float4{1.0f, 1.0f, 1.0f, 0.0f};
        material.m_gpu.coatRoughAnisoIorDark = sm::float4{0.0f, 0.0f, 1.6f, 0.0f};
        material.m_gpu.fuzzColorWeight = sm::float4{1.0f, 1.0f, 1.0f, 0.0f};
        material.m_gpu.fuzzRoughPad = sm::float4{0.5f, 0.0f, 0.0f, 0.0f};
        material.m_gpu.opacityFlagsPad = sm::float4{1.0f, 0.0f, 0.0f, 0.0f};
        return material;
    }

    [[nodiscard]] static Material metal(sm::float3 color, float roughness = 0.0f) {
        Material material = diffuse(color, roughness, 1.5f);
        material.m_gpu.baseMetalnessDiffRough.x = 1.0f;
        material.m_gpu.baseMetalnessDiffRough.y = 0.0f;
        material.m_gpu.specularColorWeight = sm::float4(sm::max(color, sm::float3{0.0f, 0.0f, 0.0f}), 1.0f);
        material.m_gpu.specularRoughAnisoIor.x = sm::saturate(roughness);
        return material;
    }

    [[nodiscard]] static Material mirror(sm::float3 color = {0.99f, 0.99f, 0.99f}) {
        Material material = metal(color, 0.0f);
        material.m_gpu.specularRoughAnisoIor.x = 0.0f;
        material.m_gpu.opacityFlagsPad = sm::float4{1.0f, kDeltaModeMirror, 0.0f, 0.0f}; // mirror (delta reflect)
        return material;
    }

    [[nodiscard]] static Material glass(float ior = 1.52f, float roughness = 0.0f) {
        Material material = diffuse(sm::float3{1.0f, 1.0f, 1.0f}, roughness, ior);
        material.m_gpu.baseColorWeight = sm::float4{1.0f, 1.0f, 1.0f, 1.0f};
        material.m_gpu.baseMetalnessDiffRough = sm::float4{0.0f, 0.0f, 0.0f, 0.0f};
        material.m_gpu.specularColorWeight = sm::float4{1.0f, 1.0f, 1.0f, 1.0f};
        material.m_gpu.specularRoughAnisoIor = sm::float4{sm::saturate(roughness), 0.0f, std::max(ior, 1.0f), 0.0f};
        material.m_gpu.transmissionColorWeight = sm::float4{1.0f, 1.0f, 1.0f, 1.0f};
        material.m_gpu.transmissionParams = sm::float4{0.0f, 0.0f, 0.0f, 0.0f};
        material.m_gpu.opacityFlagsPad = sm::float4{1.0f, kDeltaModeGlass, 0.0f, 0.0f}; // opacity=1, delta transmission
        return material;
    }

    [[nodiscard]] static Material emissive(sm::float3 color, float luminanceNits) {
        Material material = diffuse(color, 1.0f, 1.5f);
        material.m_gpu.emissionColorLum =
            sm::float4(sm::max(color, sm::float3{0.0f, 0.0f, 0.0f}), std::max(luminanceNits, 0.0f));
        return material;
    }

    /// Construct a Material wrapping an already-populated GpuMaterial.
    /// `constantRadiance` states whether the emitter's emission can be sampled as one constant
    /// radiance (next-event estimation, a light synthesized from the mesh). It is false for a
    /// textured emitter, whose emission is carried by the path that hits it. Every emitter is a
    /// light source, as OpenPBR defines it; this is a sampling property, not a material parameter.
    [[nodiscard]] static Material fromGpu(const GpuMaterial& g, bool constantRadiance = true) {
        Material m;
        m.m_gpu = g;
        m.m_constantRadiance = constantRadiance;
        return m;
    }

    Material& baseWeight(float w) {
        m_gpu.baseColorWeight.w = sm::saturate(w);
        return *this;
    }

    Material& coat(float w, sm::float3 color = {1.0f, 1.0f, 1.0f}, float ior = 1.6f, float rough = 0.0f) {
        m_gpu.coatColorWeight = sm::float4(sm::max(color, sm::float3{0.0f, 0.0f, 0.0f}), sm::saturate(w));
        m_gpu.coatRoughAnisoIorDark = sm::float4{sm::saturate(rough), 0.0f, std::max(ior, 1.0f), 0.0f};
        return *this;
    }

    Material& fuzz(float w, sm::float3 color = {1.0f, 1.0f, 1.0f}, float rough = 0.5f) {
        m_gpu.fuzzColorWeight = sm::float4(sm::max(color, sm::float3{0.0f, 0.0f, 0.0f}), sm::saturate(w));
        m_gpu.fuzzRoughPad = sm::float4{sm::saturate(rough), 0.0f, 0.0f, 0.0f};
        return *this;
    }

    Material& subsurface(float w, sm::float3 color, sm::float3 radius, float scale = 1.0f) {
        m_gpu.subsurfaceColorWeight = sm::float4(sm::max(color, sm::float3{0.0f, 0.0f, 0.0f}), sm::saturate(w));
        m_gpu.subsurfaceRadiusScale = sm::float4(sm::max(radius, sm::float3{0.0f, 0.0f, 0.0f}), std::max(scale, 0.0f));
        return *this;
    }

    Material& opacity(float o) {
        m_gpu.opacityFlagsPad.x = sm::saturate(o);
        // flags (y) intentionally NOT touched — caller must set it explicitly
        return *this;
    }

    /// Set a bindless texture index for a map slot (TextureSlot, 0–40). The mapping from a slot
    /// to its `textureIndices*` group and lane is `harmonia::textureSlotGroup`. A slot out of
    /// range is ignored (no write).
    void setTextureIndex(std::uint32_t slot, std::uint32_t idx) noexcept {
        if (sm::uint4* group = textureSlotGroup(m_gpu, slot)) {
            (*group)[static_cast<std::int32_t>(slot & 3U)] = idx;
        }
    }

    /// The bindless texture index bound to map slot @p slot, kNoTexture when none or the slot is
    /// out of range.
    [[nodiscard]] std::uint32_t textureIndex(std::uint32_t slot) const noexcept {
        const sm::uint4* group = textureSlotGroup(m_gpu, slot);
        return group != nullptr ? (*group)[static_cast<std::int32_t>(slot & 3U)] : kNoTexture;
    }

    [[nodiscard]] const GpuMaterial& gpu() const noexcept { return m_gpu; }

    /// True when the emitter's emission is one constant radiance that next-event estimation and
    /// a light synthesized from the mesh can sample; false for a textured emitter.
    [[nodiscard]] bool hasConstantRadiance() const noexcept { return m_constantRadiance; }

  private:
    GpuMaterial m_gpu{};
    bool m_constantRadiance = true;
};

} // namespace harmonia::scene

#endif // HARMONIA_SCENE_MATERIAL_HPP
