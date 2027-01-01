#ifndef HARMONIA_DEVICECONTEXT_HPP
#define HARMONIA_DEVICECONTEXT_HPP

#include <volk/volk.h>

#include <cstdint>
#include <vma/vk_mem_alloc.h>

namespace harmonia {
// Forward declaration: non-owning cache pointer below (definition in core).
namespace core {
class PipelineBinaryCache;
}

/// Minimal Vulkan device state shared across modules.
/// After volkLoadDevice() the codebase calls Vulkan entry points through volk globals,
/// so no per-context pfn fields are stored here.
struct DeviceContext {
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VmaAllocator allocator = VK_NULL_HANDLE;
    VkQueue graphicsQueue = VK_NULL_HANDLE;
    std::uint32_t graphicsFamily = 0;
    bool positionFetchSupported = false; ///< VK_KHR_ray_tracing_position_fetch is enabled.
    bool serSupported = false;           ///< VK_EXT_ray_tracing_invocation_reorder is enabled.
    bool dgcSupported = false;           ///< VK_EXT_device_generated_commands is enabled.
    bool opacityMicromapSupported =
        false; ///< VK_KHR_opacity_micromap is enabled (opacity micromaps on alpha-tested geometry).
    bool pageableMemorySupported = false; ///< VK_EXT_pageable_device_local_memory enabled (driver auto-uses paging).
    bool calibratedTimestampsSupported =
        false;                             ///< VK_KHR_calibrated_timestamps enabled (GPU/CPU timestamp correlation).
    bool presentIdSupported = false;       ///< VK_KHR_present_id enabled (per-present ID tagging).
    bool presentWaitSupported = false;     ///< VK_KHR_present_wait2 enabled (vkWaitForPresent2KHR pacing).
    bool fifoLatestReadySupported = false; ///< VK_KHR_present_mode_fifo_latest_ready enabled (low-latency FIFO).
    bool deviceFaultSupported = false;     ///< VK_KHR_device_fault enabled (VK16 device-lost forensics).
    bool addressBindingReportSupported = false; ///< VK_EXT_device_address_binding_report enabled (VK16).
    bool swapchainMaintenance1Supported =
        false;                            ///< VK_KHR_swapchain_maintenance1 enabled (MOD4 v1: per-present fences +
                                          ///< vkReleaseSwapchainImagesKHR on resize — the fence/release half; present
                                          ///< scaling was probed (0 modes on the reference GPU) and stays out).
    bool memoryBudgetSupported = false;   ///< VK_EXT_memory_budget enabled (VK21 VRAM budget queries).
    bool presentTimingSupported = false;  ///< VK_EXT_present_timing enabled (VK18 present telemetry).
    bool subgroupRotateSupported = false; ///< VK_KHR_shader_subgroup_rotate enabled (VK4; incl. clustered bit).
    bool shaderMaximalReconvergenceSupported = false; ///< VK_KHR_shader_maximal_reconvergence enabled (VK4).
    bool shaderSubgroupUniformControlFlowSupported =
        false;                               ///< VK_KHR_shader_subgroup_uniform_control_flow enabled (VK4).
    bool shaderQuadControlSupported = false; ///< VK_KHR_shader_quad_control enabled (VK4).
    bool pipelineBinarySupported =
        false; ///< VK_KHR_pipeline_binary enabled (VK5 explicit pipeline-binary cache — investigation).
    /// Core shaderStorageImageWriteWithoutFormat was advertised and enabled.
    /// Required by NRD's format-agnostic storage-output shaders.
    bool shaderStorageImageWriteWithoutFormatSupported = false;

    /// VK5: non-owning pointer to the session-owned pipeline-binary cache (RenderSession;
    /// on by default at <exe-dir>/pipeline-cache, HARMONIA_PIPELINE_BINARY_CACHE overrides
    /// the directory or disables it). Pipeline-creation sites call
    /// core::PipelineBinaryCache::computePipeline / graphicsPipeline, which dispatch
    /// through this pointer (null = plain path).
    const core::PipelineBinaryCache* pipelineBinaryCache = nullptr;

    /// Dedicated async compute queue (COMPUTE but not GRAPHICS).
    /// VK_NULL_HANDLE when the device has no dedicated compute queue family.
    VkQueue asyncComputeQueue = VK_NULL_HANDLE;
    std::uint32_t asyncComputeQueueFamily = UINT32_MAX;
    bool lowQueueGlobalPriority = false; ///< Queues created with VK_QUEUE_GLOBAL_PRIORITY_LOW (Vulkan 1.4 core).

    [[nodiscard]] bool isValid() const noexcept { return device != VK_NULL_HANDLE; }
    [[nodiscard]] bool hasAsyncCompute() const noexcept { return asyncComputeQueue != VK_NULL_HANDLE; }

    /// Refresh VMA's cached OS memory budget (VMA best practice with VK_EXT_memory_budget:
    /// call once per frame, or periodically during bulk scene-load uploads, so VMA keeps
    /// new pool blocks within budget). No-op without an allocator or budget extension.
    void refreshMemoryBudget(std::uint32_t frameIndex) const noexcept {
        if (allocator != VK_NULL_HANDLE && memoryBudgetSupported) {
            vmaSetCurrentFrameIndex(allocator, frameIndex);
        }
    }

    template <typename VkHandle>
    void setDebugName(VkObjectType type, VkHandle handle, const char* name) const noexcept {
        setDebugNameImpl(type, reinterpret_cast<std::uint64_t>(handle), name);
    }

  private:
    void setDebugNameImpl(VkObjectType type, std::uint64_t handle, const char* name) const noexcept {
        if (device == VK_NULL_HANDLE || handle == 0U || name == nullptr || name[0] == '\0' ||
            vkSetDebugUtilsObjectNameEXT == nullptr) {
            return;
        }

        const VkDebugUtilsObjectNameInfoEXT info{
            .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
            .pNext = nullptr,
            .objectType = type,
            .objectHandle = handle,
            .pObjectName = name,
        };

        static_cast<void>(vkSetDebugUtilsObjectNameEXT(device, &info));
    }
};

} // namespace harmonia

#endif // HARMONIA_DEVICECONTEXT_HPP
