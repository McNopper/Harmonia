#ifndef HARMONIA_PIPELINE_NRDADAPTER_HPP
#define HARMONIA_PIPELINE_NRDADAPTER_HPP

#include <NRD.h>
#include <cstdint>
#include <expected>

#include "harmonia/DeviceContext.hpp"

namespace harmonia::pipeline {

/// Non-owning view of NRD's dispatch memory. The pointed-to descriptors belong
/// to NRD's instance and are overwritten by the next planFrame() call. They are
/// invalidated by adapter reset/destruction and must be consumed before either.
struct NrdDispatchPlan {
    const nrd::DispatchDesc* dispatches = nullptr;
    std::uint32_t dispatchCount = 0;
};

enum class NrdAdapterStatus : std::uint8_t {
    /// Native NRD host planning is functional. Vulkan resource creation,
    /// command recording, guide production and presentation output are not.
    HostPlanningOnly,
};

/// Vulkan's packed spelling for NRD's logical R10_G10_B10_A2_UNORM guide.
/// NRI v191's ConversionVK.hpp uses this same mapping.
inline constexpr VkFormat kNrdNormalRoughnessVulkanFormat = VK_FORMAT_A2B10G10R10_UNORM_PACK32;

/// RAII owner and checked host-planning wrapper for one native NRD instance.
/// This is deliberately not a Vulkan execution backend yet; App's unavailable
/// NRD production guards remain responsible for refusing active NRD rendering.
class NrdAdapter {
  public:
    static constexpr nrd::Identifier kRelaxDiffuseSpecular = 0U;

    [[nodiscard]] static std::expected<NrdAdapter, nrd::Result> create() noexcept;

    NrdAdapter(const NrdAdapter&) = delete;
    NrdAdapter& operator=(const NrdAdapter&) = delete;
    NrdAdapter(NrdAdapter&& other) noexcept;
    NrdAdapter& operator=(NrdAdapter&& other) noexcept;
    ~NrdAdapter() noexcept;

    /// Destroy the native instance early. Safe to call repeatedly.
    void reset() noexcept;

    [[nodiscard]] bool isValid() const noexcept;
    [[nodiscard]] NrdAdapterStatus status() const noexcept { return NrdAdapterStatus::HostPlanningOnly; }
    [[nodiscard]] const nrd::InstanceDesc* instanceDesc() const noexcept;
    [[nodiscard]] const nrd::RelaxSettings& relaxSettings() const noexcept { return m_relaxSettings; }
    [[nodiscard]] static const nrd::LibraryDesc* libraryDesc() noexcept;

    /// Validate settings and compute the native ReLAX diffuse+specular dispatch
    /// schedule. No Vulkan resource or command is created or executed.
    [[nodiscard]] std::expected<NrdDispatchPlan, nrd::Result>
    planFrame(const nrd::CommonSettings& settings, nrd::Identifier identifier = kRelaxDiffuseSpecular) noexcept;

    /// Side-effect-free preflight shared with execution adapters. A false result
    /// must be rejected before planFrame so malformed input cannot advance NRD.
    [[nodiscard]] static bool validCommonSettings(const nrd::CommonSettings& settings) noexcept;

    /// Check the core feature and R10 sampled/storage format requirements of the
    /// selected native configuration. A valid initialized device is queried only
    /// when supplied; default/invalid contexts return false without a Vulkan call.
    /// This predicate does not claim that the execution adapter is implemented.
    [[nodiscard]] static bool hasRequiredVulkanCapabilities(const DeviceContext& ctx) noexcept;

  private:
    NrdAdapter() = default;

    nrd::Instance* m_instance = nullptr;
    nrd::RelaxSettings m_relaxSettings{};
    std::uint32_t m_lastFrameIndex = 0;
    bool m_hasPlannedFrame = false;
    bool m_failed = false;
};

} // namespace harmonia::pipeline

#endif // HARMONIA_PIPELINE_NRDADAPTER_HPP
