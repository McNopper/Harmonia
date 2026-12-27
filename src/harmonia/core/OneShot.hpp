#ifndef HARMONIA_CORE_ONESHOT_HPP
#define HARMONIA_CORE_ONESHOT_HPP

#include <volk/volk.h>

#include <cstdint>
#include <span>
#include <thread>

namespace harmonia::core {

/// Error-path retirement barrier. An allocation failure from a host wait does
/// NOT establish GPU completion. Keep submitted resources alive until the device
/// is quiescent (or lost); retry transient host/device allocation failures rather
/// than freeing in-flight objects. Callers preserve the initiating error code.
/// A persistent retirement failure blocks safe teardown, never permits a partial
/// successful capture. This is not a render hot-path wait or an estimator cap.
[[nodiscard]] inline VkResult waitDeviceQuiescent(VkDevice device) noexcept {
    for (;;) {
        const auto result = vkDeviceWaitIdle(device);
        if (result == VK_SUCCESS || result == VK_ERROR_DEVICE_LOST)
            return result;
        std::this_thread::yield();
    }
}

/// MOD2: timeline semaphore for one-shot submits (replaces VkFence — unifies all sync
/// on one primitive; the frame path already uses timeline semaphores exclusively).
[[nodiscard]] inline VkResult createTimelineSemaphore(VkDevice device, VkSemaphore* semaphore) noexcept {
    const VkSemaphoreTypeCreateInfo typeInfo{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
        .pNext = nullptr,
        .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
        .initialValue = 0,
    };
    const VkSemaphoreCreateInfo semaphoreInfo{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        .pNext = &typeInfo,
        .flags = 0U,
    };
    return vkCreateSemaphore(device, &semaphoreInfo, nullptr, semaphore);
}

/// Bounded host wait (fail closed, never hang): one-shot submissions are small -
/// uploads, readbacks and test frames; the heaviest measured is ~2 s - and an unbounded
/// wait turns a stuck dispatch (the GI-kernel codegen cliff, Theia/PLAN.md codegen-cliff
/// entry: a wave that never retires) into an infinite silent hang. 60 s is ~30x
/// the measured headroom. On VK_TIMEOUT the submission is STILL IN FLIGHT: never free or
/// destroy its resources, report the timeout as a fatal error and let process teardown
/// retire the device.
inline constexpr std::uint64_t kCompletionWaitTimeoutNs = 60ULL * 1000ULL * 1000ULL * 1000ULL;

/// Bounded pipeline creation (fail closed, never hang). Creations legitimately degrade
/// when the same pipeline is rebuilt within one process - the driver re-JITs without a
/// usable pipeline-binary key and each rebuild is slower: measured 42 ms -> 2380 ms ->
/// minutes for successive `hyperion.rtPipeline` rebuilds (2026-12-18) - and a true driver
/// JIT stall (the codegen cliff, Theia/PLAN.md codegen-cliff entry) can exceed the bound.
/// 600 s is several times the worst legitimate rebuild observed; past it the creation is
/// abandoned and reported as fatal.
inline constexpr std::uint64_t kCreationWaitTimeoutNs = 600ULL * 1000ULL * 1000ULL * 1000ULL;

/// Host-side wait for a timeline semaphore to reach @p value (replaces vkWaitForFences).
/// Bounded by @p timeoutNs (kCompletionWaitTimeoutNs by default); returns VK_TIMEOUT
/// when the value is not reached in time.
[[nodiscard]] inline VkResult waitTimelineSemaphore(VkDevice device,
                                                    VkSemaphore semaphore,
                                                    std::uint64_t value,
                                                    std::uint64_t timeoutNs = kCompletionWaitTimeoutNs) noexcept {
    const VkSemaphoreWaitInfo waitInfo{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
        .pNext = nullptr,
        .flags = 0U,
        .semaphoreCount = 1U,
        .pSemaphores = &semaphore,
        .pValues = &value,
    };
    return vkWaitSemaphores(device, &waitInfo, timeoutNs);
}

/// One-shot submit: @p cmd is submitted to @p queue; @p timelineSemaphore is signalled
/// at @p signalValue on completion (replaces the VkFence parameter — MOD2).
[[nodiscard]] inline VkResult submitOneShot(VkQueue queue,
                                            VkCommandBuffer cmd,
                                            VkSemaphore timelineSemaphore,
                                            std::uint64_t signalValue,
                                            std::span<const VkSemaphoreSubmitInfo> waitSemaphores = {},
                                            std::span<const VkSemaphoreSubmitInfo> signalSemaphores = {}) noexcept {
    const VkCommandBufferSubmitInfo commandBufferInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
        .pNext = nullptr,
        .commandBuffer = cmd,
        .deviceMask = 0U,
    };
    // MOD2: the timeline signal replaces the VkFence.
    VkSemaphoreSubmitInfo signalInfos[9]; // 1 timeline + up to 8 caller signals
    std::uint32_t signalCount = 0;
    if (timelineSemaphore != VK_NULL_HANDLE) {
        signalInfos[signalCount++] = VkSemaphoreSubmitInfo{
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .pNext = nullptr,
            .semaphore = timelineSemaphore,
            .value = signalValue,
            .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .deviceIndex = 0,
        };
    }
    for (const auto& sig : signalSemaphores) {
        signalInfos[signalCount++] = sig;
    }
    const VkSubmitInfo2 submitInfo{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .pNext = nullptr,
        .flags = 0U,
        .waitSemaphoreInfoCount = static_cast<std::uint32_t>(waitSemaphores.size()),
        .pWaitSemaphoreInfos = waitSemaphores.data(),
        .commandBufferInfoCount = 1U,
        .pCommandBufferInfos = &commandBufferInfo,
        .signalSemaphoreInfoCount = signalCount,
        .pSignalSemaphoreInfos = signalInfos,
    };
    return vkQueueSubmit2(queue, 1U, &submitInfo, VK_NULL_HANDLE);
}

} // namespace harmonia::core

#endif // HARMONIA_CORE_ONESHOT_HPP
