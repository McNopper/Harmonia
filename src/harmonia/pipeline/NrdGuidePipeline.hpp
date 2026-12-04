#ifndef HARMONIA_PIPELINE_NRDGUIDEPIPELINE_HPP
#define HARMONIA_PIPELINE_NRDGUIDEPIPELINE_HPP

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>

#include "harmonia/pipeline/DenoisingResources.hpp"
#include "harmonia/pipeline/NrdVulkanAdapter.hpp"

namespace harmonia::core {
class CommandPool;
} // namespace harmonia::core

namespace harmonia::pipeline {

/// Isolated, synchronous shared NRD packing/composition pipeline. It does not
/// generate renderer data, execute NRD itself, or enable production NRD.
/// Every execute call retires its submission before returning; GPU validation
/// errors are read back before a success receipt is possible.
class NrdGuidePipeline {
  public:
    [[nodiscard]] static std::expected<NrdGuidePipeline, VkResult>
    create(const DeviceContext& ctx, VkExtent2D extent, const std::filesystem::path& shaderDirectory);

    NrdGuidePipeline() = default;
    NrdGuidePipeline(const NrdGuidePipeline&) = delete;
    NrdGuidePipeline& operator=(const NrdGuidePipeline&) = delete;
    NrdGuidePipeline(NrdGuidePipeline&&) noexcept;
    NrdGuidePipeline& operator=(NrdGuidePipeline&&) noexcept;
    ~NrdGuidePipeline() noexcept;

    /// Validate and pack physical inputs using the pinned NRD helpers. Owned
    /// packed images are complete on success and can feed NrdVulkanAdapter's
    /// input slots. No NRD dispatch or renderer presentation is performed.
    [[nodiscard]] std::expected<DenoisingStatus, VkResult>
    pack(const core::CommandPool& pool, const DenoisingResources& resources, const DenoisingFrame& frame) noexcept;

    /// Validate physical inputs and synthetic/real ReLAX outputs, remodulate and
    /// compose into an owned scene-linear output. Raw HDR is not an input/output.
    [[nodiscard]] std::expected<DenoisingStatus, VkResult> compose(const core::CommandPool& pool,
                                                                   const DenoisingResources& resources,
                                                                   const DenoisingFrame& frame,
                                                                   const NrdCompositionInputs& nrdOutputs) noexcept;

    /// Quiesce and clear both host-visible status/error states. Existing images
    /// are fully rewritten by the next operation; reset does not fabricate data.
    void reset() noexcept;

    [[nodiscard]] NrdVulkanImages packedInputs() const noexcept;
    [[nodiscard]] const core::Image* composedOutput() const noexcept;
    [[nodiscard]] DenoisingStatus packStatus() const noexcept;
    [[nodiscard]] DenoisingStatus compositionStatus() const noexcept;
    [[nodiscard]] std::uint64_t packExecutionCount() const noexcept;
    [[nodiscard]] std::uint64_t compositionExecutionCount() const noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace harmonia::pipeline

#endif // HARMONIA_PIPELINE_NRDGUIDEPIPELINE_HPP
