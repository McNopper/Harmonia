#ifndef HARMONIA_VULKAN_INIT_CONTEXT_HPP
#define HARMONIA_VULKAN_INIT_CONTEXT_HPP

#include <volk/volk.h>

#include <SDL3/SDL.h>

#include <cstdint>
#include <expected>
#include <string>

#include "harmonia/DeviceContext.hpp"
#include "harmonia/vulkan_init/DebugUtils.hpp"
#include "harmonia/vulkan_init/PhysicalDevice.hpp"

namespace harmonia::vulkan_init {

class Context {
  public:
    struct Config {
        std::string appName = "harmonia";
        std::uint32_t appVersion = VK_MAKE_VERSION(1, 0, 0);
        bool enableValidation = true;
        /// The window the surface is created on. Null for a headless context: no surface
        /// and no SDL call; the device is created with the same extension list either way.
        SDL_Window* window = nullptr;
        /// Opt-in VK_EXT_memory_priority + VK_EXT_pageable_device_local_memory (or
        /// HARMONIA_MEMORY_PRIORITY=1 through App). Off by default so device-local
        /// allocations carry no OS eviction-priority tags: on shared Windows/WDDM GPUs
        /// priority-tagged VMA memory is marked for eviction/paging under pressure.
        /// Residency hint only; never changes images, layouts or sampling.
        bool memoryPriority = false;
        /// Request LOW system-wide GPU queue priority (core Vulkan 1.4
        /// VkDeviceQueueGlobalPriorityCreateInfo with VK_QUEUE_GLOBAL_PRIORITY_LOW, probed
        /// against supported family priorities and falling back cleanly on denial) plus
        /// low per-queue pQueuePriorities (0.0). Default false = server/full-speed default.
        bool lowGpuPriority = false;
    };

    [[nodiscard]] static std::expected<Context, VkResult> create(const Config& config);

    Context() = default;
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    Context(Context&& other) noexcept;
    Context& operator=(Context&& other) noexcept;
    ~Context();

    [[nodiscard]] DeviceContext& deviceContext() noexcept;
    [[nodiscard]] const DeviceContext& deviceContext() const noexcept;
    [[nodiscard]] VkInstance instance() const noexcept;
    [[nodiscard]] VkSurfaceKHR surface() const noexcept;
    [[nodiscard]] const PhysicalDeviceInfo& physicalDeviceInfo() const noexcept;

  private:
    void destroy() noexcept;

    VkInstance m_instance{};
    VkSurfaceKHR m_surface{};
    DebugUtils m_debugUtils{};
    DebugUtils m_addressBinding{}; ///< VK16: records VK_EXT_device_address_binding_report events.
    PhysicalDeviceInfo m_physicalDeviceInfo{};
    DeviceContext m_deviceContext{};
    bool m_validationEnabled = false;
};

} // namespace harmonia::vulkan_init

#endif // HARMONIA_VULKAN_INIT_CONTEXT_HPP
