#ifndef HARMONIA_VULKAN_INIT_PHYSICALDEVICE_HPP
#define HARMONIA_VULKAN_INIT_PHYSICALDEVICE_HPP

#include <volk/volk.h>

#include <cstdint>
#include <expected>

namespace harmonia::vulkan_init {

struct PhysicalDeviceInfo {
    VkPhysicalDevice device{};
    VkPhysicalDeviceProperties2 properties{};
    VkPhysicalDeviceMemoryProperties memProperties{};
    std::uint32_t graphicsFamily{};
    VkPhysicalDeviceRayTracingPipelinePropertiesKHR rtProps{};
    bool serSupported = false;                  ///< VK_EXT_ray_tracing_invocation_reorder is available.
    bool dgcSupported = false;                  ///< VK_EXT_device_generated_commands is available.
    bool opacityMicromapSupported = false;      ///< VK_KHR_opacity_micromap is available.
    bool pageableMemorySupported = false;       ///< VK_EXT_pageable_device_local_memory is available.
    bool calibratedTimestampsSupported = false; ///< VK_KHR_calibrated_timestamps is available.
    bool presentIdSupported = false;            ///< VK_KHR_present_id is available.
    bool presentWaitSupported = false;          ///< VK_KHR_present_wait is available.
    bool fifoLatestReadySupported = false;      ///< VK_KHR_present_mode_fifo_latest_ready is available.
    bool deviceFaultSupported = false;          ///< VK_KHR_device_fault is available (VK16 device-lost forensics).
    bool addressBindingReportSupported = false; ///< VK_EXT_device_address_binding_report is available (VK16).
    bool swapchainMaintenance1Supported =
        false;                           ///< VK_KHR_swapchain_maintenance1 is available (MOD4 v1 fence/release half).
    bool memoryBudgetSupported = false;  ///< VK_EXT_memory_budget is available (VK21 VRAM budget queries).
    bool presentTimingSupported = false; ///< VK_EXT_present_timing is available (VK18; feature gated in Context).
};

/// The push-constant range the renderers push in their main pass: the GI stage of
/// Theia and the ray generation of Hyperion each carry a 256-byte block, twice the
/// minimum Vulkan guarantees (128). A device whose limit is below it is not selected:
/// its pipeline layouts could not be created, after the window and the device were.
constexpr std::uint32_t kRequiredPushConstantsSize = 256;

/// Whether the limits of a device cover the push constants of the renderers.
[[nodiscard]] constexpr bool supportsPushConstants(const VkPhysicalDeviceLimits& limits) noexcept {
    return limits.maxPushConstantsSize >= kRequiredPushConstantsSize;
}

class PhysicalDevice {
  public:
    /// Select the device and its graphics queue family. With a surface, the family must
    /// present to it; with `VK_NULL_HANDLE` (a headless context) the first graphics
    /// family is taken and present support is not queried.
    [[nodiscard]] static std::expected<PhysicalDeviceInfo, VkResult> select(VkInstance instance, VkSurfaceKHR surface);

  private:
    [[nodiscard]] static bool hasRayTracingSupport(VkPhysicalDevice device);
    [[nodiscard]] static bool hasRequiredExtensions(VkPhysicalDevice device);
    [[nodiscard]] static bool hasExtension(VkPhysicalDevice device, const char* name);
    [[nodiscard]] static bool hasSerSupport(VkPhysicalDevice device);
    [[nodiscard]] static bool hasRayTracingMaintenance1Support(VkPhysicalDevice device);
    [[nodiscard]] static bool hasDgcSupport(VkPhysicalDevice device);
    [[nodiscard]] static bool hasOpacityMicromapSupport(VkPhysicalDevice device);
};

} // namespace harmonia::vulkan_init

#endif // HARMONIA_VULKAN_INIT_PHYSICALDEVICE_HPP
