#ifndef HARMONIA_CORE_ONESHOT_HPP
#define HARMONIA_CORE_ONESHOT_HPP

#include <volk/volk.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <span>
#include <thread>
#include <utility>

#include "harmonia/core/EnvBounds.hpp"

namespace harmonia::core {

// ── The bounds of the bounded waits ──────────────────────────────────────────────
// Each is a fixed default that its HARMONIA_*_S variable overrides (EnvBounds.hpp);
// an out-of-range or non-numeric value keeps the default and is reported once.

/// Bounded host wait (fail closed, never hang): one-shot submissions are small - uploads,
/// readbacks and test frames; the heaviest measured is ~2 s - and an unbounded wait turns
/// a stuck dispatch (the GI-kernel codegen cliff, Theia/PLAN.md codegen-cliff entry: a
/// wave that never retires) into an infinite silent hang. The default of 60 s is ~30x the
/// measured headroom; HARMONIA_ONE_SHOT_TIMEOUT_S configures it (oneShotTimeoutNs()). On
/// VK_TIMEOUT the submission is STILL IN FLIGHT: never free or destroy its resources,
/// report the timeout as a fatal error and let process teardown retire the device.
inline constexpr std::uint64_t kCompletionWaitTimeoutNs = 60ULL * 1000ULL * 1000ULL * 1000ULL;

/// Bounded pipeline creation (fail closed, never hang). Creations legitimately degrade
/// when the same pipeline is rebuilt within one process - the driver re-JITs without a
/// usable pipeline-binary key and each rebuild is slower: measured 42 ms -> 2380 ms ->
/// minutes for successive `hyperion.rtPipeline` rebuilds (2026-12-18) - and a true driver
/// JIT stall (the codegen cliff, Theia/PLAN.md codegen-cliff entry) can exceed the bound.
/// The default of 1200 s is more than twice a fresh `theia.gi` creation (512 s measured,
/// A26) and several times the worst legitimate rebuild observed, where the former fixed
/// 600 s left 88 s; HARMONIA_PIPELINE_CREATE_TIMEOUT_S configures it
/// (pipelineCreateTimeoutNs()). Past the bound the creation is abandoned and reported as
/// fatal.
inline constexpr std::uint64_t kCreationWaitTimeoutNs = 1200ULL * 1000ULL * 1000ULL * 1000ULL;

/// The one-shot completion bound: kCompletionWaitTimeoutNs unless HARMONIA_ONE_SHOT_TIMEOUT_S
/// overrides it.
HARMONIA_CORE_ENV_ONCE(std::uint64_t,
                       oneShotTimeoutNs,
                       env_bounds::secondsToNs(envSeconds("HARMONIA_ONE_SHOT_TIMEOUT_S",
                                                          static_cast<double>(kCompletionWaitTimeoutNs) / 1.0e9)),
                       kCompletionWaitTimeoutNs)

/// The pipeline-creation bound: kCreationWaitTimeoutNs unless HARMONIA_PIPELINE_CREATE_TIMEOUT_S
/// overrides it.
HARMONIA_CORE_ENV_ONCE(std::uint64_t,
                       pipelineCreateTimeoutNs,
                       env_bounds::secondsToNs(envSeconds("HARMONIA_PIPELINE_CREATE_TIMEOUT_S",
                                                          static_cast<double>(kCreationWaitTimeoutNs) / 1.0e9)),
                       kCreationWaitTimeoutNs)

/// The quiescence budget of QuiesceBackoff: 60 s unless HARMONIA_QUIESCE_TIMEOUT_S overrides it.
HARMONIA_CORE_ENV_ONCE(std::chrono::milliseconds,
                       quiesceTimeout,
                       env_bounds::secondsToMs(envSeconds("HARMONIA_QUIESCE_TIMEOUT_S", 60.0)),
                       std::chrono::milliseconds{60'000})

/// Error-path retirement barrier. An allocation failure from a host wait does
/// NOT establish GPU completion. Keep submitted resources alive until the device
/// is quiescent (or lost); retry transient host/device allocation failures rather
/// than freeing in-flight objects. Callers preserve the initiating error code.
/// A persistent retirement failure blocks safe teardown, never permits a partial
/// successful capture. This is not a render hot-path wait or an estimator cap.
///
/// The retry is bounded (QuiesceBackoff): an error that is not a device loss is
/// retried with growing pauses up to a budget, then the last error is returned and
/// the caller fails like on any other unsuccessful quiesce. The former unbounded
/// retry spun one core at 100 % forever on a persistent error.
struct QuiesceBackoff {
    std::chrono::milliseconds initialPause{1}; ///< the pause before the second attempt
    std::chrono::milliseconds maxPause{100};   ///< the pauses double up to this
    std::chrono::milliseconds budget{60'000};  ///< the pause time after which the last error is returned

    /// The policy as HARMONIA_QUIESCE_TIMEOUT_S configures its budget (default 60 s).
    [[nodiscard]] static QuiesceBackoff fromEnvironment() noexcept {
        return {.initialPause = std::chrono::milliseconds{1},
                .maxPause = std::chrono::milliseconds{100},
                .budget = quiesceTimeout()};
    }
};

/// Retry @p idle under @p policy: an idle that reports VK_SUCCESS or VK_ERROR_DEVICE_LOST
/// ends the retry with that result; any other result pauses through @p pause (which
/// receives the pause and returns the time charged against the budget) and tries
/// again. The charged time is the sum of the reported pauses, so a test can drive
/// the policy with a clock of its own. Once the budget is used up the last error is
/// returned.
template <typename IdleFn, typename PauseFn>
[[nodiscard]] VkResult retryUntilQuiescent(const QuiesceBackoff& policy, IdleFn&& idle, PauseFn&& pause) noexcept {
    std::chrono::milliseconds waited{0};
    std::chrono::milliseconds next = policy.initialPause;
    for (;;) {
        const VkResult result = idle();
        if (result == VK_SUCCESS || result == VK_ERROR_DEVICE_LOST) {
            return result;
        }
        if (waited >= policy.budget) {
            return result;
        }
        const std::chrono::milliseconds pauseFor = std::min(next, policy.budget - waited);
        waited += pause(pauseFor);
        next = std::min(next * 2, policy.maxPause);
    }
}

/// Bounded quiescence: `vkDeviceWaitIdle` under the backoff policy above. Returns
/// VK_SUCCESS or VK_ERROR_DEVICE_LOST when the device is at rest, otherwise the last
/// error once HARMONIA_QUIESCE_TIMEOUT_S (default 60) is used up.
[[nodiscard]] inline VkResult waitDeviceQuiescent(VkDevice device) noexcept {
    return retryUntilQuiescent(
        QuiesceBackoff::fromEnvironment(),
        [device] { return vkDeviceWaitIdle(device); },
        [](std::chrono::milliseconds pauseFor) {
            std::this_thread::sleep_for(pauseFor);
            return pauseFor;
        });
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

/// Host-side wait for a timeline semaphore to reach @p value (replaces vkWaitForFences).
/// Bounded by @p timeoutNs (the one-shot bound, HARMONIA_ONE_SHOT_TIMEOUT_S, by default);
/// returns VK_TIMEOUT when the value is not reached in time.
[[nodiscard]] inline VkResult waitTimelineSemaphore(VkDevice device,
                                                    VkSemaphore semaphore,
                                                    std::uint64_t value,
                                                    std::uint64_t timeoutNs = oneShotTimeoutNs()) noexcept {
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
