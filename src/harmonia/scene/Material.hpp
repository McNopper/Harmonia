#ifndef HARMONIA_SCENE_MATERIAL_HPP
#define HARMONIA_SCENE_MATERIAL_HPP

#include <algorithm>
#include <cstdint>
#include <slang-math/slang-math.hpp>

#include "harmonia/GpuTypes.hpp"

namespace harmonia::scene {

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
        material.m_gpu.transmissionParams = sm::float4{0.0f, sm::saturate(roughness), 0.0f, 0.0f};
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

    /// Set a bindless texture index for a given map slot. Each slot is the texture of one OpenPBR
    /// input: 0 base_color, 1 geometry_normal, 2 orm, 3 emission_color, 4 geometry_coat_normal,
    /// 5 geometry_tangent, 6 geometry_coat_tangent, 7 geometry_opacity, 8 coat_weight,
    /// 9 transmission_weight, 10 subsurface_color, 11 subsurface_weight, 12 transmission_color,
    /// 13 transmission_scatter, 14 emission_luminance, 15 fuzz_weight, 16 specular_roughness,
    /// 17 base_metalness. Out-of-range slots are ignored (no write).
    void setTextureIndex(std::uint32_t slot, std::uint32_t idx) noexcept {
        if (slot > 17U) {
            return;
        }
        sm::uint4& slots = slot < 4U    ? m_gpu.textureIndices
                           : slot < 8U  ? m_gpu.textureIndices2
                           : slot < 12U ? m_gpu.textureIndices3
                           : slot < 16U ? m_gpu.textureIndices4
                                        : m_gpu.textureIndices5;
        slots[static_cast<std::int32_t>(slot & 3U)] = idx;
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
