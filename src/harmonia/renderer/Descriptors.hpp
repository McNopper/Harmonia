#ifndef HARMONIA_RENDERER_DESCRIPTORS_HPP
#define HARMONIA_RENDERER_DESCRIPTORS_HPP

#include <volk/volk.h>

#include <expected>
#include <span>

#include "harmonia/DeviceContext.hpp"
#include "harmonia/GpuTypes.hpp"
#include "harmonia/core/DescriptorBufferWriter.hpp"
#include "harmonia/core/VulkanHandle.hpp"
#include "harmonia/scene/Texture.hpp"

namespace harmonia::renderer {

class Descriptors {
  public:
    Descriptors() = default;
    ~Descriptors() noexcept = default;

    Descriptors(Descriptors&&) noexcept = default;
    Descriptors& operator=(Descriptors&&) noexcept = default;

    Descriptors(const Descriptors&) = delete;
    Descriptors& operator=(const Descriptors&) = delete;

    [[nodiscard]] static std::expected<Descriptors, VkResult> create(const DeviceContext& ctx);

    /// Populate the path-tracer scene descriptor set (set 1) from raw GPU buffers and
    /// scene textures. Scene-type-agnostic so each renderer can build its own Scene and
    /// still reuse Harmonia's shared descriptor layout. core::Buffer bindings: 0=instances,
    /// 1=materials, 2=vertices, 3=indices, 5=lights, 7=emissive triangles,
    /// 10=emissive power CDF, 11=the texture-metadata table (`textureMeta`, the per-map UV
    /// transform and projection; an empty buffer writes a null descriptor, which a scene without
    /// texture metadata never reads); binding 4 = bindless texture array.
    VkResult updateSceneSet(const DeviceContext& ctx,
                            const core::Buffer& instanceBuffer,
                            const core::Buffer& materialBuffer,
                            const core::Buffer& vertexBuffer,
                            const core::Buffer& indexBuffer,
                            const core::Buffer& lightBuffer,
                            const core::Buffer& emissiveTriangleBuffer,
                            const core::Buffer& emissiveCdfBuffer,
                            std::span<const scene::Texture> textures,
                            const core::Buffer& textureMetadata = {});
    VkResult updateEnvMap(const DeviceContext& ctx, VkImageView view, VkSampler sampler);
    VkResult
    updateEnvImportance(const DeviceContext& ctx, const core::Buffer& marginalCdf, const core::Buffer& conditionalCdf);

    /// MOD1: update set 0 (per-frame AS + images + camera UBO + AOV buffer) via descriptor buffer.
    /// @p aovBuffer is the light-path AOV storage buffer (set-0 binding 6); an empty buffer writes a
    /// null descriptor (renderers/tests without an AOV target keep the old 6-argument call).
    VkResult updateFrameSet(const DeviceContext& ctx,
                            VkAccelerationStructureKHR tlas,
                            VkImageView hdrView,
                            const core::Buffer& cameraBuffer,
                            VkImageView gNormalView,
                            VkImageView gDepthView,
                            const core::Buffer& aovBuffer = {});

    /// MOD1: bind both descriptor buffers (set 0 + set 1). Replaces set1() + vkCmdBindDescriptorSets.
    void bindSceneSet(VkCommandBuffer cmd, VkPipelineBindPoint bindPoint) const;

    [[nodiscard]] VkDescriptorSetLayout set0Layout() const noexcept { return m_set0Layout; }
    [[nodiscard]] VkDescriptorSetLayout set1Layout() const noexcept { return m_set1Layout; }
    [[nodiscard]] VkPipelineLayout pipelineLayout() const noexcept { return m_pipelineLayout; }

  private:
    harmonia::core::UniqueDescriptorSetLayout m_set0Layout;
    harmonia::core::UniqueDescriptorSetLayout m_set1Layout;
    /// MOD1: descriptor buffer writers replace the pool + sets.
    core::DescriptorBufferWriter m_frameWriter; ///< set 0: per-frame AS + images + camera UBO
    core::DescriptorBufferWriter m_sceneWriter; ///< set 1: scene buffers + bindless textures
    harmonia::core::UniquePipelineLayout m_pipelineLayout;
};

} // namespace harmonia::renderer

#endif // HARMONIA_RENDERER_DESCRIPTORS_HPP
