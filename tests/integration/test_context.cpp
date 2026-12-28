#include <volk/volk.h>

#include <SDL3/SDL.h>

#include <cstring>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <vector>

#include "harmonia/vulkan_init/Capabilities.hpp"
#include "harmonia/vulkan_init/Context.hpp"

namespace {
class SdlVideoScope {
  public:
    SdlVideoScope() noexcept : m_initialized(SDL_Init(SDL_INIT_VIDEO)) {}

    ~SdlVideoScope() {
        if (m_initialized) {
            SDL_Quit();
        }
    }

    [[nodiscard]] bool initialized() const noexcept { return m_initialized; }

  private:
    bool m_initialized = false;
};

struct WindowDeleter {
    void operator()(SDL_Window* window) const noexcept {
        if (window != nullptr) {
            SDL_DestroyWindow(window);
        }
    }
};
} // namespace

TEST(Context, CreateContext) {
    if (const VkResult volkResult = volkInitialize(); volkResult != VK_SUCCESS) {
        GTEST_SKIP() << "Vulkan loader unavailable: VkResult=" << static_cast<int>(volkResult);
    }

    SdlVideoScope sdl;
    if (!sdl.initialized()) {
        GTEST_SKIP() << "SDL video initialization failed: " << SDL_GetError();
    }

    std::unique_ptr<SDL_Window, WindowDeleter> window(SDL_CreateWindow(
        "Harmonia harmonia::vulkan_init::Context Test", 64, 64, SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN));
    if (!window) {
        GTEST_SKIP() << "Failed to create Vulkan test window: " << SDL_GetError();
    }

    harmonia::vulkan_init::Context::Config config{};
    config.appName = "HarmoniaTestContext";
    config.enableValidation = true;
    config.window = window.get();
    ASSERT_FALSE(config.memoryPriority); // default off: no OS eviction-priority tags on device-local memory

    {
        auto context = harmonia::vulkan_init::Context::create(config);
        if (!context) {
            GTEST_SKIP() << "No Vulkan RT-capable device/context available: VkResult="
                         << static_cast<int>(context.error());
        }

        const harmonia::DeviceContext& deviceContext = context->deviceContext();
        EXPECT_NE(deviceContext.device, VK_NULL_HANDLE);
        EXPECT_NE(deviceContext.physicalDevice, VK_NULL_HANDLE);
        EXPECT_NE(deviceContext.graphicsQueue, VK_NULL_HANDLE);
        EXPECT_FALSE(deviceContext.pageableMemorySupported);
        // volk globals are loaded by volkLoadDevice inside harmonia::vulkan_init::Context::create.
        EXPECT_NE(vkCreateAccelerationStructureKHR, nullptr);
        EXPECT_NE(vkCmdTraceRaysKHR, nullptr);
        EXPECT_NE(vkCmdPushDescriptorSet, nullptr);
    }

    // Opt-in (Context::Config::memoryPriority) enables the pair iff the device advertises it.
    const auto hasExtension = [](VkPhysicalDevice phys, const char* name) {
        std::uint32_t count = 0;
        vkEnumerateDeviceExtensionProperties(phys, nullptr, &count, nullptr);
        std::vector<VkExtensionProperties> props(count);
        vkEnumerateDeviceExtensionProperties(phys, nullptr, &count, props.data());
        for (const VkExtensionProperties& prop : props) {
            if (std::strcmp(prop.extensionName, name) == 0) {
                return true;
            }
        }
        return false;
    };
    config.memoryPriority = true;
    config.lowGpuPriority = true;
    {
        auto optIn = harmonia::vulkan_init::Context::create(config);
        if (!optIn) {
            GTEST_SKIP() << "Opt-in context creation failed: VkResult=" << static_cast<int>(optIn.error());
        }
        const harmonia::DeviceContext& dc = optIn->deviceContext();
        const bool expectedPageable = hasExtension(dc.physicalDevice, "VK_EXT_memory_priority") &&
                                      hasExtension(dc.physicalDevice, "VK_EXT_pageable_device_local_memory");
        EXPECT_EQ(dc.pageableMemorySupported, expectedPageable);
        // Low global queue priority reported active iff graphics family supports it.
        const bool lowSupported = harmonia::vulkan_init::queueFamilySupportsGlobalPriority(
            dc.physicalDevice, dc.graphicsFamily, VK_QUEUE_GLOBAL_PRIORITY_LOW);
        EXPECT_EQ(dc.lowQueueGlobalPriority, lowSupported);
    }
}
