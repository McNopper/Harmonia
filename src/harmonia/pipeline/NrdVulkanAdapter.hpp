#ifndef HARMONIA_PIPELINE_NRDVULKANADAPTER_HPP
#define HARMONIA_PIPELINE_NRDVULKANADAPTER_HPP

#include <cstdint>
#include <expected>
#include <memory>

#include "harmonia/pipeline/NrdAdapter.hpp"

namespace harmonia::core {
class CommandPool;
class Image;
} // namespace harmonia::core

namespace harmonia::pipeline {

/// This stage proves native Vulkan execution in isolation. It does not provide
/// renderer guides, composition, export, asynchronous frame integration or
/// production availability. App's active-NRD refusal remains in force.
enum class NrdVulkanAdapterStatus : std::uint8_t {
    IsolatedSynchronousExecution,
};

/// Full-resolution external image contract for RELAX_DIFFUSE_SPECULAR. Every
/// non-null image must have the adapter extent, its documented format, a valid
/// view, and VK_IMAGE_LAYOUT_GENERAL on entry. Outputs remain in GENERAL.
/// Motion is 2.5D (xy=previous-current, z=viewZPrev-viewZ); CommonSettings must
/// keep motionVectorScale.z nonzero. The caller owns these images and must keep
/// them alive until execute returns.
struct NrdVulkanImages {
    const core::Image* motion = nullptr;          ///< RGBA16_SFLOAT, 2.5D screen motion xyz
    const core::Image* normalRoughness = nullptr; ///< A2B10G10R10_UNORM_PACK32
    const core::Image* viewZ = nullptr;           ///< R32_SFLOAT
    const core::Image* diffuseInput = nullptr;    ///< RGBA16_SFLOAT radiance/hit distance
    const core::Image* specularInput = nullptr;   ///< RGBA16_SFLOAT radiance/hit distance
    const core::Image* diffuseOutput = nullptr;   ///< RGBA16_SFLOAT, written through Vulkan
    const core::Image* specularOutput = nullptr;  ///< RGBA16_SFLOAT, written through Vulkan
};

class NrdVulkanAdapter {
  public:
    using Images = NrdVulkanImages;

    struct ResourceReceipt {
        std::uint32_t pipelineCount = 0;
        std::uint32_t permanentImageCount = 0;
        std::uint32_t transientImageCount = 0;
        std::uint32_t samplerCount = 0;
        std::uint32_t descriptorSetCapacity = 0;
        VkDeviceSize constantBufferSize = 0;
        VkDeviceSize constantStride = 0;
    };

    struct ExecutionReceipt {
        /// Native memory remains owned by the host adapter and is invalidated by
        /// the next execute/reset/destruction, exactly as NrdDispatchPlan specifies.
        NrdDispatchPlan plan{};
        std::uint32_t constantUploadCount = 0;
        std::uint32_t constantBytesUploaded = 0;
        std::uint32_t imageBarrierCount = 0;
        std::uint64_t executionIndex = 0;
    };

    [[nodiscard]] static std::expected<NrdVulkanAdapter, VkResult> create(const DeviceContext& ctx, VkExtent2D extent);

    NrdVulkanAdapter() = default;
    NrdVulkanAdapter(const NrdVulkanAdapter&) = delete;
    NrdVulkanAdapter& operator=(const NrdVulkanAdapter&) = delete;
    NrdVulkanAdapter(NrdVulkanAdapter&& other) noexcept;
    NrdVulkanAdapter& operator=(NrdVulkanAdapter&& other) noexcept;
    ~NrdVulkanAdapter() noexcept;

    /// Plan, record and synchronously submit one real NRD frame. The supplied
    /// CommandPool owns queue submission and timeline retirement. Descriptor and
    /// constant storage is reused only after that retirement. Native planning,
    /// recording, submission or wait failure poisons this adapter until reset;
    /// malformed caller inputs are rejected before planning or submission.
    [[nodiscard]] std::expected<ExecutionReceipt, VkResult>
    execute(const core::CommandPool& pool, const Images& images, const nrd::CommonSettings& settings) noexcept;

    /// Bring the device to rest, then release native and Vulkan ownership. Safe
    /// to call repeatedly. The caller must still keep external images alive.
    void reset() noexcept;

    [[nodiscard]] bool isValid() const noexcept;
    [[nodiscard]] NrdVulkanAdapterStatus status() const noexcept {
        return NrdVulkanAdapterStatus::IsolatedSynchronousExecution;
    }
    [[nodiscard]] const NrdAdapter* hostAdapter() const noexcept;
    [[nodiscard]] ResourceReceipt resourceReceipt() const noexcept;
    [[nodiscard]] std::uint64_t executionCount() const noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace harmonia::pipeline

#endif // HARMONIA_PIPELINE_NRDVULKANADAPTER_HPP
