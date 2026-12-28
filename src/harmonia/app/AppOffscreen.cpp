// AppOffscreen.cpp - the offscreen-capture path of App: scene-referred
// rendering, the offscreen frame loop, and EXR/PNG export. Methods of
// harmonia::app::App split out of App.cpp (TU split, no behavior change).
#include <algorithm>
#include <bit>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "harmonia/app/App.hpp"
#include "harmonia/core/Barrier.hpp"
#include "harmonia/core/Env.hpp"
#include "harmonia/core/FrameThrottle.hpp"
#include "harmonia/core/Logger.hpp"
#include "harmonia/core/OneShot.hpp"
#include "harmonia/core/ProcessPriority.hpp"
#include "harmonia/pipeline/AccumulationPass.hpp"
#include "harmonia/pipeline/PassContext.hpp"
#include "harmonia/pipeline/SceneOutputCopyPass.hpp"
#include "harmonia/presentation/ImageCapture.hpp"
#include "harmonia/utils/ColorSpace.hpp"
#include "harmonia/vulkan_init/DeviceFault.hpp"

namespace harmonia::app {

namespace {

/// ANI7: per-frame output naming for sequence renders - `<stem>_0000<ext>`,
/// `<stem>_0001<ext>`, ... beside the classic single-capture path.
[[nodiscard]] std::filesystem::path sequenceOutputPath(const std::filesystem::path& base, std::uint32_t frame) {
    char suffix[16];
    std::snprintf(suffix, sizeof(suffix), "_%04u", frame);
    std::filesystem::path out = base;
    out.replace_filename(base.stem().string() + suffix + base.extension().string());
    return out;
}

struct DeviceHeapBudget {
    VkDeviceSize usageBytes = 0;
    VkDeviceSize budgetBytes = 0;
    bool known = false;
};

/// Current OS (VK_EXT_memory_budget) usage and budget of the largest device-local heap.
[[nodiscard]] DeviceHeapBudget queryDeviceLocalHeapBudget(const DeviceContext& ctx) noexcept {
    DeviceHeapBudget out{};
    if (!ctx.memoryBudgetSupported || ctx.physicalDevice == VK_NULL_HANDLE) {
        return out;
    }
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budgetProps{};
    budgetProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
    VkPhysicalDeviceMemoryProperties2 memProps2{};
    memProps2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
    memProps2.pNext = &budgetProps;
    vkGetPhysicalDeviceMemoryProperties2(ctx.physicalDevice, &memProps2);
    for (std::uint32_t heap = 0; heap < memProps2.memoryProperties.memoryHeapCount; ++heap) {
        const VkMemoryHeap& hp = memProps2.memoryProperties.memoryHeaps[heap];
        if ((hp.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0U && budgetProps.heapBudget[heap] > out.budgetBytes) {
            out.usageBytes = budgetProps.heapUsage[heap];
            out.budgetBytes = budgetProps.heapBudget[heap];
            out.known = true;
        }
    }
    return out;
}

} // namespace

std::expected<std::uint64_t, VkResult> App::renderSceneReferred() {
    const std::uint32_t slot = m_frameSync.currentSlot();
    const auto reportFailure = [this](std::string_view operation, VkResult result) {
        if (!renderer().reportCaptureFailure(operation, result) && result == VK_ERROR_DEVICE_LOST) {
            vulkan_init::reportDeviceFault(m_context.deviceContext());
        }
    };

    // HARMONIA_FRAME_TIMING diagnostics observe the existing slot wait; they do
    // not add a wait or serialize the ordinary two-slot interactive pipeline.
    const bool traceSlot = m_frameTimingLog && m_frameIndex < 4U;
    const auto countPendingSlots = [this](std::uint64_t completed) {
        std::uint32_t count = 0U;
        for (std::uint32_t i = 0U; i < FrameSync::kFrameSlots; ++i) {
            const std::uint64_t completion = m_frameSync.completionValue(i);
            if (completion != 0U && completion > completed) {
                ++count;
            }
        }
        return count;
    };
    std::uint64_t completedBefore = 0U;
    std::uint32_t pendingBefore = 0U;
    VkResult counterBeforeResult = VK_SUCCESS;
    const std::uint64_t waitStartedNs = traceSlot ? SDL_GetTicksNS() : 0U;
    if (traceSlot) {
        counterBeforeResult =
            vkGetSemaphoreCounterValue(m_context.deviceContext().device, m_frameSync.timeline(), &completedBefore);
        if (counterBeforeResult == VK_SUCCESS) {
            pendingBefore = countPendingSlots(completedBefore);
        }
    }

    // Wait for the previous use of this frame slot to complete.
    const VkResult slotWaitResult = m_frameSync.waitSlotComplete(slot);
    if (traceSlot) {
        const std::uint64_t nowNs = SDL_GetTicksNS();
        std::uint64_t completedAfter = 0U;
        const VkResult counterAfterResult =
            vkGetSemaphoreCounterValue(m_context.deviceContext().device, m_frameSync.timeline(), &completedAfter);
        const std::uint32_t pendingAfter = counterAfterResult == VK_SUCCESS ? countPendingSlots(completedAfter) : 0U;
        const std::uint64_t submittedNs = m_slotSubmittedNs[slot];
        const double priorChainAgeMs = submittedNs != 0U ? static_cast<double>(nowNs - submittedNs) / 1.0e6 : 0.0;
        core::Logger::info("frame_timing: wait current_frame={} slot={} wait_ms={:.3f} "
                           "prior_chain_age_ms={:.3f} pending_before={} pending_after={} wait_result={} "
                           "counter_before_result={} counter_after_result={}",
                           m_frameIndex,
                           slot,
                           static_cast<double>(nowNs - waitStartedNs) / 1.0e6,
                           priorChainAgeMs,
                           pendingBefore,
                           pendingAfter,
                           static_cast<int>(slotWaitResult),
                           static_cast<int>(counterBeforeResult),
                           static_cast<int>(counterAfterResult));
    }
    if (slotWaitResult != VK_SUCCESS) {
        reportFailure("slot_wait", slotWaitResult);
        return std::unexpected(slotWaitResult);
    }

    const VkCommandBuffer renderCmd = m_frameSync.renderCmd(slot);
    if (const VkResult result = vkResetCommandBuffer(renderCmd, 0); result != VK_SUCCESS) {
        reportFailure("reset_render_command_buffer", result);
        return std::unexpected(result);
    }
    const VkCommandBufferBeginInfo beginInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .pNext = nullptr,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        .pInheritanceInfo = nullptr,
    };
    if (const auto result = vkBeginCommandBuffer(renderCmd, &beginInfo); result != VK_SUCCESS) {
        core::Logger::error("Failed to begin render command buffer");
        reportFailure("begin_render_command_buffer", result);
        return std::unexpected(result);
    }

    // The renderer produces a linear image in the scene-referred working
    // color space and leaves it in VK_IMAGE_LAYOUT_GENERAL.
    const RenderTarget target{
        .image = m_hdrImage.handle(),
        .view = m_hdrImage.view(),
        .extent = m_hdrImage.extent(),
        .colorSpace = m_swapchain.outputColorSpace(),
        .workingColorSpace = m_workingColorSpace,
    };
    renderer().record(renderCmd, target);
    if (const VkResult result = renderer().captureDiagnosticError(); result != VK_SUCCESS) {
        return std::unexpected(result);
    }

    // Allow subclasses to split the frame for async compute.
    // Default: {renderCmd, VK_NULL_HANDLE} — single-queue path unchanged.
    auto [stagesCmd, asyncWaitSem] = onBeforeSceneStages(renderCmd);
    if (const VkResult result = renderer().captureDiagnosticError(); result != VK_SUCCESS) {
        return std::unexpected(result);
    }

    if (auto* completion = sceneFrameCompletion()) {
        // Finish the initial producer batch, including async ownership-acquire
        // barriers, BEFORE querying its GPU-written completion status. This path
        // is absent for ordinary one-submission renderers.
        if (const auto result = vkEndCommandBuffer(stagesCmd); result != VK_SUCCESS) {
            reportFailure("end_initial_producer", result);
            return std::unexpected(result);
        }
        VkSemaphore rawTimeline{};
        if (const auto result = core::createTimelineSemaphore(deviceContext().device, &rawTimeline);
            result != VK_SUCCESS) {
            reportFailure("create_producer_timeline", result);
            return std::unexpected(result);
        }
        const core::UniqueSemaphore timeline{deviceContext().device, rawTimeline};
        const VkSemaphoreSubmitInfo waitInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                                             .pNext = nullptr,
                                             .semaphore = asyncWaitSem,
                                             .value = 0,
                                             .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                             .deviceIndex = 0};
        const auto waits = asyncWaitSem == VK_NULL_HANDLE ? std::span<const VkSemaphoreSubmitInfo>{}
                                                          : std::span<const VkSemaphoreSubmitInfo>{&waitInfo, 1};
        if (const auto result = core::submitOneShot(deviceContext().graphicsQueue, stagesCmd, timeline, 1, waits);
            result != VK_SUCCESS) {
            reportFailure("submit_initial_producer", result);
            static_cast<void>(core::waitDeviceQuiescent(deviceContext().device));
            return std::unexpected(result);
        }
        if (const auto result = core::waitTimelineSemaphore(deviceContext().device, timeline, 1);
            result != VK_SUCCESS) {
            reportFailure("wait_initial_producer", result);
            // Retire BEFORE the local timeline owner unwinds, not only in the
            // outer frame loop. A failed wait may leave this submission in flight.
            static_cast<void>(core::waitDeviceQuiescent(deviceContext().device));
            return std::unexpected(result);
        }
        if (const auto result = drainFrameWork(*completion, m_commandPool); result != VK_SUCCESS) {
            core::Logger::error("Renderer frame completion failed: {}", static_cast<int>(result));
            reportFailure("drain_frame_work", result);
            return std::unexpected(result);
        }
        if (const auto result = vkResetCommandBuffer(stagesCmd, 0); result != VK_SUCCESS) {
            reportFailure("reset_post_producer_command_buffer", result);
            return std::unexpected(result);
        }
        if (const auto result = vkBeginCommandBuffer(stagesCmd, &beginInfo); result != VK_SUCCESS) {
            reportFailure("begin_post_producer_command_buffer", result);
            return std::unexpected(result);
        }
        asyncWaitSem = VK_NULL_HANDLE; // The binary semaphore was consumed above.
    }
    onSceneFrameReady(stagesCmd);
    if (const VkResult result = renderer().captureDiagnosticError(); result != VK_SUCCESS) {
        return std::unexpected(result);
    }
    if (auto isolated = renderer().completeCaptureRendererStages(stagesCmd)) {
        stagesCmd = *isolated;
    } else {
        return std::unexpected(isolated.error());
    }
    if (const VkResult result = renderer().captureDiagnosticError(); result != VK_SUCCESS) {
        return std::unexpected(result);
    }

    const pipeline::PassContext passContext{
        .cmd = stagesCmd,
        .frameIndex = m_frameIndex,
        .frameSampleIndex = m_frameIndex,
        .rngSeed = m_config.rngSeed,
        .deterministicReplay = m_config.deterministicReplay,
        .extent = m_hdrImage.extent(),
        .fixedView = !m_config.outputFile.empty() || m_interactiveAccumulation,
        .accumulationResetToken = accumulationResetToken(),
        .denoiserResetToken = denoiserResetToken(),
        .hdrBuffer = &m_hdrImage,
        .gNormalView = renderer().gNormalView(),
        .gDepthView = renderer().gDepthView(),
        .motionVectorView = renderer().motionVectorView(),
        .denoised = m_denoisedImage.isValid() ? &m_denoisedImage : nullptr,
        .swapchainView = VK_NULL_HANDLE,
        .colorSpace = m_swapchain.outputColorSpace(),
        .tonemapper = m_tonemapper,
        .workingColorSpace = m_workingColorSpace,
    };
    for (const auto& pass : m_sceneStages) {
        if (pass) {
            pass->record(passContext);
        }
    }

    renderer().endCaptureFrameDiagnostics(stagesCmd);
    if (const auto result = vkEndCommandBuffer(stagesCmd); result != VK_SUCCESS) {
        core::Logger::error("Failed to end render command buffer");
        reportFailure("end_final_graphics", result);
        return std::unexpected(result);
    }

    const std::uint64_t signalValue = m_frameSync.nextSignalValue();
    const VkSemaphoreSubmitInfo timelineSignal{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .pNext = nullptr,
        .semaphore = m_frameSync.timeline(),
        .value = signalValue,
        .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .deviceIndex = 0,
    };
    const VkSemaphoreSubmitInfo asyncWait{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .pNext = nullptr,
        .semaphore = asyncWaitSem,
        .value = 0,
        .stageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .deviceIndex = 0,
    };
    const std::span<const VkSemaphoreSubmitInfo> waitSemaphores =
        (asyncWaitSem != VK_NULL_HANDLE) ? std::span<const VkSemaphoreSubmitInfo>{&asyncWait, 1}
                                         : std::span<const VkSemaphoreSubmitInfo>{};
    const VkResult submitResult = core::submitOneShot(m_context.deviceContext().graphicsQueue,
                                                      stagesCmd,
                                                      VK_NULL_HANDLE,
                                                      0,
                                                      waitSemaphores,
                                                      std::span<const VkSemaphoreSubmitInfo>{&timelineSignal, 1});
    if (submitResult != VK_SUCCESS) {
        core::Logger::error("Render queue submit failed");
        // VK16: device-lost forensics — diagnosability only, never masks the error.
        reportFailure("submit_final_graphics", submitResult);
        return std::unexpected(submitResult);
    }
    if (const VkResult result = renderer().waitCaptureFrameDiagnostics(m_frameSync.timeline(), signalValue);
        result != VK_SUCCESS) {
        core::Logger::error("Diagnostic final-frame observation failed: VkResult {}", static_cast<int>(result));
        return std::unexpected(result);
    }

    m_frameSync.markSlotComplete(slot, signalValue);
    if (m_frameTimingLog && m_frameIndex < 4U) {
        m_slotSubmittedNs[slot] = SDL_GetTicksNS();
    }
    ++m_frameIndex;
    m_frameSync.rotate();
    return signalValue;
}

namespace {

// SplitMix64 finalizer over the seed, the output frame and the stratum: a
// uniform in [0, 1) that is reproducible from --rng-seed.
[[nodiscard]] double stratumJitter(std::uint32_t seed, std::uint32_t frame, std::uint32_t stratum) noexcept {
    std::uint64_t z = (static_cast<std::uint64_t>(seed) * 0x9E3779B97F4A7C15ULL) ^
                      (static_cast<std::uint64_t>(frame) + 1ULL) * 0xBF58476D1CE4E5B9ULL ^
                      (static_cast<std::uint64_t>(stratum) + 1ULL) * 0x94D049BB133111EBULL;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    z ^= z >> 31;
    return static_cast<double>(z >> 11) * (1.0 / 9007199254740992.0);
}

} // namespace

std::uint32_t App::timeSampleOfFrame(std::uint32_t frame, std::uint32_t count, std::uint32_t timeSamples) noexcept {
    if (timeSamples <= 1U) {
        return frame;
    }
    if (count <= timeSamples) {
        return frame % timeSamples; // fewer accumulation frames than instants: alternate, as before
    }
    const std::uint32_t base = count / timeSamples;
    const std::uint32_t extra = count % timeSamples;
    const std::uint32_t longStrata = extra * (base + 1U); // the first `extra` strata take one frame more
    if (frame < longStrata) {
        return frame / (base + 1U);
    }
    return extra + (frame - longStrata) / base;
}

App::AnimationClock App::sequenceSampleClock(const AppConfig& config,
                                             double fps,
                                             std::uint32_t outputFrame,
                                             std::uint32_t sample,
                                             std::uint32_t accumulationCount) noexcept {
    const double safeFps = fps > 0.0 ? fps : 30.0;
    const std::uint32_t tick = config.animationStartFrame + outputFrame;
    AnimationClock clock;
    double frameInterval;
    if (config.captureIntervalMs > 0.0) {
        frameInterval = config.captureIntervalMs / 1000.0;
        const double start = config.captureStartSeconds >= 0.0
                                 ? config.captureStartSeconds
                                 : static_cast<double>(config.animationStartFrame) / safeFps;
        clock.seconds = start + static_cast<double>(outputFrame) * frameInterval;
        clock.key = static_cast<std::uint64_t>(std::llround(clock.seconds * 1'000'000.0));
    } else {
        frameInterval = 1.0 / safeFps;
        clock.seconds = static_cast<double>(tick) / safeFps;
        clock.key = tick;
    }

    if (config.shutter > 0.0f && config.timeSamples > 1U) {
        const std::uint32_t stratum = sample % config.timeSamples;
        const std::uint32_t count = accumulationCount > 0U ? accumulationCount : std::max(config.offscreenFrames, 1U);
        const double open = static_cast<double>(config.shutter) * frameInterval;
        // A stratum's exposure weight equals its share of accumulation frames. With an exact
        // division this is exactly the former equal-width stratum; the remainder goes to the
        // first strata, which therefore become wider instead of receiving extra weight for free.
        const std::uint32_t base = count / config.timeSamples;
        const std::uint32_t extra = count % config.timeSamples;
        const std::uint32_t frames = base + (stratum < extra ? 1U : 0U);
        const std::uint32_t before =
            stratum < extra ? stratum * (base + 1U) : extra * (base + 1U) + (stratum - extra) * base;
        const double stratumStart = static_cast<double>(before) / static_cast<double>(count);
        const double stratumWidth = static_cast<double>(frames) / static_cast<double>(count);
        clock.seconds += open * (stratumStart + stratumJitter(config.rngSeed, outputFrame, stratum) * stratumWidth);
        clock.key = static_cast<std::uint64_t>(std::llround(clock.seconds * 1'000'000.0));
    }
    return clock;
}

int App::renderOffscreen() {
    if (m_config.captureIntervalMs > 0.0 && m_config.sequenceFrames == 0U) {
        // Time-based capture only makes sense as a SEQUENCE of samples (the
        // classic single capture accumulates one state; the interval would
        // advance it per accumulation sample - the warned anti-pattern).
        core::Logger::error(
            "--capture-every-ms requires --sequence-frames (a time-based capture is a sequence of samples)");
        return 1;
    }
    const std::uint32_t frameCount = offscreenFrameCount();

    // A shutter integrates motion over the exposure: it needs a sequence (a
    // still has no motion to integrate), more than one time sample (one sample
    // is an instant) and an accumulation sample for each time sample.
    if (m_config.shutter > 0.0f) {
        if (m_config.sequenceFrames == 0U) {
            core::Logger::error("--shutter requires --sequence-frames: a still has no motion to integrate");
            return 1;
        }
        if (m_config.timeSamples < 2U) {
            core::Logger::error("--shutter requires --time-samples >= 2: one time sample is an instant");
            return 1;
        }
        if (frameCount < m_config.timeSamples) {
            core::Logger::error("--time-samples ({}) exceeds the accumulation samples per output frame ({}) - each "
                                "time sample needs at least one; raise --offscreen-frames or lower --time-samples",
                                m_config.timeSamples,
                                frameCount);
            return 1;
        }
    } else if (m_config.timeSamples > 1U) {
        core::Logger::error(
            "--time-samples requires --shutter > 0: without a shutter every time sample renders the same instant");
        return 1;
    }
    core::Logger::info("Offscreen render: {} frame(s) -> {}", frameCount, m_config.outputFile.string());

    // VK21 guard: warn when a device-local heap is near its budget before a large
    // capture — the display-GPU DWM demotion scenario (driver pages render targets
    // out and interactive use of the machine degrades while the capture runs).
    // Warn early (>80% of budget, or less than 1.5 GiB budget headroom) so swapping is
    // called out before heavy paging starts.
    if (m_context.deviceContext().memoryBudgetSupported) {
        const auto& ctx = m_context.deviceContext();
        VkPhysicalDeviceMemoryBudgetPropertiesEXT budgetProps{};
        budgetProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
        VkPhysicalDeviceMemoryProperties2 memProps2{};
        memProps2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
        memProps2.pNext = &budgetProps;
        vkGetPhysicalDeviceMemoryProperties2(ctx.physicalDevice, &memProps2);
        constexpr double kOneAndHalfGiB = 1.5 * 1024.0 * 1024.0 * 1024.0;
        for (std::uint32_t heap = 0; heap < memProps2.memoryProperties.memoryHeapCount; ++heap) {
            const VkMemoryHeap& heapProps = memProps2.memoryProperties.memoryHeaps[heap];
            if ((heapProps.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) == 0U || budgetProps.heapBudget[heap] == 0U) {
                continue;
            }
            const auto usage = static_cast<double>(budgetProps.heapUsage[heap]);
            const auto budget = static_cast<double>(budgetProps.heapBudget[heap]);
            const double ratio = usage / budget;
            const double headroom = usage >= budget ? 0.0 : (budget - usage);
            if (ratio > 0.80 || headroom < kOneAndHalfGiB) {
                core::Logger::warn("GPU memory heap {} at {:.0f}% of budget ({} / {} MiB) before capture — "
                                   "expect paging; interactive use may degrade",
                                   heap,
                                   usage * 100.0 / budget,
                                   usage / (1024.0 * 1024.0),
                                   budget / (1024.0 * 1024.0));
                core::Logger::info(
                    "Memory budget advisory detail: usage {:.2f} MiB of OS budget {:.2f} MiB "
                    "(free headroom {:.2f} MiB). Reduce resolution/geometry/settings or close other "
                    "GPU apps to avoid swap paging, or set HARMONIA_FAIL_OVER_BUDGET=1 to refuse cleanly "
                    "instead of rendering over budget.",
                    usage / (1024.0 * 1024.0),
                    budget / (1024.0 * 1024.0),
                    headroom / (1024.0 * 1024.0));
            }
        }
    }

    // Opt-in non-crash budget guard: never let over-budget settings march into swap/demotion
    // spirals. Default off (warn-only, unchanged default behaviour). When enabled via
    // HARMONIA_FAIL_OVER_BUDGET=1 or HARMONIA_MAX_DEVICE_MEMORY_MIB=<MiB>, exceeding the
    // limit refuses cleanly before capture (and between frames), with no partial image.
    const bool failOverBudget = core::getEnvString("HARMONIA_FAIL_OVER_BUDGET") == std::optional<std::string>{"1"};
    std::uint64_t maxDeviceBytes = 0;
    if (const auto capEnv = core::getEnvString("HARMONIA_MAX_DEVICE_MEMORY_MIB");
        capEnv.has_value() && !capEnv->empty()) {
        const unsigned long long parsed = std::strtoull(capEnv->c_str(), nullptr, 10);
        maxDeviceBytes = static_cast<std::uint64_t>(parsed) * (1024ULL * 1024ULL);
    }
    const auto guardExceeded = [&](std::string_view phase) -> bool {
        if (!failOverBudget && maxDeviceBytes == 0U) {
            return false;
        }
        const DeviceHeapBudget hb = queryDeviceLocalHeapBudget(deviceContext());
        if (!hb.known) {
            return false;
        }
        const bool overOsBudget = failOverBudget && hb.budgetBytes > 0U && hb.usageBytes > hb.budgetBytes;
        const bool overCap = maxDeviceBytes > 0U && hb.usageBytes > maxDeviceBytes;
        if (!overOsBudget && !overCap) {
            return false;
        }
        core::Logger::error(
            "Memory budget guard tripped {}: device-local usage {:.2f} MiB, OS budget {:.2f} MiB{} — refusing further "
            "GPU submissions (no swap, no crash, no partial image). Reduce settings or close other GPU processes.",
            phase,
            static_cast<double>(hb.usageBytes) / 1048576.0,
            static_cast<double>(hb.budgetBytes) / 1048576.0,
            maxDeviceBytes > 0U
                ? std::string(" (configured cap ") + std::to_string(maxDeviceBytes / 1048576ULL) + " MiB)"
                : std::string{});
        static_cast<void>(core::waitDeviceQuiescent(deviceContext().device));
        return true;
    };
    if (guardExceeded("before capture")) {
        return 1;
    }

    // HARMONIA_MEMORY_REPORT=1: diagnostic breakdown of physical heap usage vs VMA pool
    // blocks and live suballocated bytes right before capture (memory-usage audits only;
    // logs only, touches no rendering or estimator state).
    if (core::getEnvString("HARMONIA_MEMORY_REPORT") == std::optional<std::string>{"1"}) {
        const auto& ctx = m_context.deviceContext();
        if (ctx.allocator != VK_NULL_HANDLE) {
            VmaTotalStatistics vmaStats{};
            vmaCalculateStatistics(ctx.allocator, &vmaStats);
            VkPhysicalDeviceMemoryProperties memProps{};
            vkGetPhysicalDeviceMemoryProperties(ctx.physicalDevice, &memProps);
            for (std::uint32_t h = 0; h < memProps.memoryHeapCount; ++h) {
                const VmaDetailedStatistics& hs = vmaStats.memoryHeap[h];
                core::Logger::info("Memory report heap {}: blocks={} allocs={} blockMiB={:.2f} allocMiB={:.2f} "
                                   "unusedInBlocksMiB={:.2f} "
                                   "unusedRanges={} maxAllocMiB={:.2f}",
                                   h,
                                   hs.statistics.blockCount,
                                   hs.statistics.allocationCount,
                                   static_cast<double>(hs.statistics.blockBytes) / 1048576.0,
                                   static_cast<double>(hs.statistics.allocationBytes) / 1048576.0,
                                   static_cast<double>(hs.statistics.blockBytes - hs.statistics.allocationBytes) /
                                       1048576.0,
                                   hs.unusedRangeCount,
                                   static_cast<double>(hs.allocationSizeMax) / 1048576.0);
            }
            const VmaDetailedStatistics& ts = vmaStats.total;
            core::Logger::info("Memory report VMA total: blocks={} allocs={} blockMiB={:.2f} allocMiB={:.2f} "
                               "unusedInBlocksMiB={:.2f}",
                               ts.statistics.blockCount,
                               ts.statistics.allocationCount,
                               static_cast<double>(ts.statistics.blockBytes) / 1048576.0,
                               static_cast<double>(ts.statistics.allocationBytes) / 1048576.0,
                               static_cast<double>(ts.statistics.blockBytes - ts.statistics.allocationBytes) /
                                   1048576.0);
        }
    }

    // Headless capture is a batch job: run it BELOW_NORMAL so every other process on the
    // machine preempts it automatically and stays responsive. This is the actual
    // mechanism -- the per-frame yield below is only a hint (see the comment there).
    // Restored to the previous class on return, so an interactive session is unaffected.
    core::ScopedBackgroundPriority backgroundPriority;

    // Courteous desktop GPU profile (server default off = full speed, zero sleeps):
    // - HARMONIA_GPU_THROTTLE_PROFILE=courteous|desktop enables below-normal WDDM GPU process
    //   priority, low queue priorities, and a mild 80% duty-cycle target by default.
    // - HARMONIA_THROTTLE_DUTY_PCT=<1..100> sets duty cycle explicitly (100 = no sleeps).
    // - HARMONIA_THROTTLE_MAX_SLEEP_MS caps idle sleep per frame (default 100 ms).
    // Sleeping happens ONLY after the frame's GPU completion is observed on the timeline,
    // so it never overlaps other GPU work and never changes RNG, frame index or pixels.
    const bool courteousProfile = core::isCourteousGpuProfile(core::getEnvString("HARMONIA_GPU_THROTTLE_PROFILE"));
    const bool lowPriorityRequested =
        courteousProfile || core::getEnvString("HARMONIA_GPU_LOW_PRIORITY") == std::optional<std::string>{"1"};
    core::ScopedGpuProcessPriority gpuProcessPriority(lowPriorityRequested);
    const double dutyPercent = core::parseThrottleDutyPercent(core::getEnvString("HARMONIA_THROTTLE_DUTY_PCT"),
                                                              courteousProfile ? 80.0 : 100.0);
    const double maxThrottleSleepMs =
        core::parseThrottleMs(core::getEnvString("HARMONIA_THROTTLE_MAX_SLEEP_MS"), 100.0, 1.0, 2000.0);
    const bool throttleActive = dutyPercent < 100.0;
    double throttledSleepSec = 0.0;
    if (throttleActive) {
        core::Logger::info("Offscreen GPU duty-cycle throttle active: duty={:.1f}% max_sleep_per_frame={:.1f} ms "
                           "wddm_gpu_priority_lowered={}",
                           dutyPercent,
                           maxThrottleSleepMs,
                           gpuProcessPriority.lowered());
    }

    const bool frameTiming = core::getEnvString("HARMONIA_FRAME_TIMING") == std::optional<std::string>{"1"};

    // One OUTPUT frame: render `count` accumulation frames. Returns 0 = ok, 1 = failed
    // (already logged + device quiesced).
    const auto renderBatch = [&](std::uint32_t count) -> int {
        for (std::uint32_t i = 0; i < count; ++i) {
            // Refresh VMA's cached OS budget once per frame (VMA budget-mode contract) and
            // honour the opt-in over-budget guard before queuing the next frame's work.
            deviceContext().refreshMemoryBudget(static_cast<std::uint32_t>(m_frameIndex));
            if (guardExceeded("during capture")) {
                return 1;
            }
            // With a shutter this places the accumulation frame inside the exposure: the frames
            // of one time sample run consecutively (timeSampleOfFrame), so the scene is stamped
            // with a new time once per time sample and not once per accumulation frame.
            m_sequenceSample = timeSampleOfFrame(i, count, m_config.timeSamples);
            const auto frameStarted = std::chrono::steady_clock::now();
            const auto rendered = renderSceneReferred();
            if (!rendered) {
                core::Logger::error("Offscreen frame failed: VkResult {}; aborting the capture (earlier sequence "
                                    "frames, if any, remain saved)",
                                    static_cast<int>(rendered.error()));
                // Derived renderer resources are destroyed before App's base
                // destructor: retire earlier slots before returning to their owner.
                static_cast<void>(core::waitDeviceQuiescent(deviceContext().device));
                return 1;
            }
            if (frameTiming || throttleActive) {
                // Observe this logical frame's complete steady work on the GPU timeline
                // before logging timing and/or sleeping for duty-cycle throttling.
                // Sleeping AFTER frame completion never overlaps other GPU submissions
                // from this process and makes zero sampling or dispatch decisions.
                if (const auto result =
                        core::waitTimelineSemaphore(deviceContext().device, m_frameSync.timeline(), *rendered);
                    result != VK_SUCCESS) {
                    core::Logger::error("Offscreen timeline wait failed: VkResult {}", static_cast<int>(result));
                    if (!renderer().reportCaptureFailure("offscreen_frame_timing_wait", result) &&
                        result == VK_ERROR_DEVICE_LOST) {
                        vulkan_init::reportDeviceFault(m_context.deviceContext());
                    }
                    static_cast<void>(core::waitDeviceQuiescent(deviceContext().device));
                    return 1;
                }
                const auto elapsed =
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frameStarted).count();
                if (frameTiming) {
                    core::Logger::info("frame_timing_ms:{}:{:.6f}", i, elapsed);
                }
                if (throttleActive) {
                    const double sleepMs = core::computeDutyCycleSleepMs(elapsed, dutyPercent, maxThrottleSleepMs);
                    throttledSleepSec += sleepMs / 1000.0;
                    if (sleepMs > 0.0) {
                        std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(sleepMs));
                    }
                }
            }
            // Courtesy yield between frames, in addition to the priority drop above. It is
            // NOT sufficient on its own: on Windows this is SwitchToThread(), which per
            // Microsoft "will not switch execution to another processor, even if that
            // processor is idle or is running a thread of lower priority", and returns
            // immediately when no thread is ready -- so a yield-only loop still burns 100%
            // CPU. Kept because it is free and helps the CPU-bound stretches between frame
            // slot waits; the priority class is what actually keeps the machine usable.
            //
            // NB: neither of these is licence to run two captures at once. One GPU job at a
            // time -- see AGENTS.md.
            std::this_thread::yield();
        }
        return 0;
    };

    // ANI7 sequence render: one INDEPENDENT accumulation per animation frame. The
    // animation tick is pinned to the OUTPUT frame (animationFrameIndex()), not the
    // accumulation sample index, so all `frameCount` samples of output frame k render
    // the same scene state at t = k / animationFps - unless a shutter is set, in
    // which case the samples are spread over the exposure at their own times
    // (sequenceSampleClock) and still accumulate into the one frame. Each output
    // frame restarts accumulation via resetAccumulation() - static scenes included,
    // the frames are independent captures.
    if (m_config.sequenceFrames > 0U) {
        core::Logger::info("ANI7 sequence: {} animation frame(s) x {} accumulation frame(s) -> '{}_0000{}'",
                           m_config.sequenceFrames,
                           frameCount,
                           m_config.outputFile.stem().string(),
                           m_config.outputFile.extension().string());
        if (m_config.shutter > 0.0f) {
            core::Logger::info("Shutter: {:.2f} of the frame interval, {} time sample(s) per output frame",
                               m_config.shutter,
                               m_config.timeSamples);
        }
        m_sequenceActive = true;
        bool ok = true;
        for (std::uint32_t k = 0U; k < m_config.sequenceFrames; ++k) {
            m_sequenceFrame = k;
            resetAccumulation();
            if (const int failed = renderBatch(frameCount); failed != 0) {
                return failed;
            }
            if (vkDeviceWaitIdle(m_context.deviceContext().device) != VK_SUCCESS) {
                static_cast<void>(core::waitDeviceQuiescent(deviceContext().device));
                return 1;
            }
            ok = saveOffscreenOutputs(sequenceOutputPath(m_config.outputFile, k)) && ok;
        }
        m_sequenceActive = false;
        return ok ? 0 : 1;
    }

    if (const int failed = renderBatch(frameCount); failed != 0) {
        return failed;
    }
    if (vkDeviceWaitIdle(m_context.deviceContext().device) != VK_SUCCESS) {
        static_cast<void>(core::waitDeviceQuiescent(deviceContext().device));
        return 1;
    }
    if (throttleActive && throttledSleepSec > 0.0) {
        core::Logger::info("Offscreen GPU throttle summary: {:.3f} s idle sleep inserted (duty target {:.1f}%)",
                           throttledSleepSec,
                           dutyPercent);
    }
    return saveOffscreenOutputs(m_config.outputFile) ? 0 : 1;
}

bool App::saveOffscreenOutputs(const std::filesystem::path& outputFile) {
    const bool isPng = (outputFile.extension() == ".png");
    bool ok = true;

    const bool presentationDenoise = m_config.denoiseCapture && !m_config.noPostfx;
    if (presentationDenoise && !m_sceneOutputUsesDenoised) {
        core::Logger::error("--denoise-capture requested but the shared denoiser stage is unavailable; refusing to "
                            "export a raw fallback");
        return false;
    }

    const core::Image& estimatorImage = m_config.denoiseCapture ? m_hdrImage : sceneOutputImage();
    if (m_config.denoiseCapture) {
        core::Logger::info("Capture presentation: denoiser={}, primary EXR raw, denoised linear EXR={}",
                           presentationDenoise,
                           presentationDenoise && !isPng);
    }

    // Scene-referred linear EXR (chromaticities-tagged, untonemapped) when not a bare .png.
    if (!isPng) {
        ok = harmonia::presentation::ImageCapture::saveExr(
            m_context.deviceContext(), m_commandPool, estimatorImage, outputFile, m_workingColorSpace);
        if (presentationDenoise) {
            std::filesystem::path denoisedPath = outputFile;
            denoisedPath.replace_filename(outputFile.stem().string() + "_denoised" + outputFile.extension().string());
            // The presentation EXR and the PNG below are two exports of the SAME
            // denoised scene-linear image; neither is generated from the other.
            ok = harmonia::presentation::ImageCapture::saveExr(
                     m_context.deviceContext(), m_commandPool, sceneOutputImage(), denoisedPath, m_workingColorSpace) &&
                 ok;
        }

        // Light-path AOV (LIGHT_PATH_AOV_DESIGN.md): write the eight Cycles-compatible buckets
        // alongside the beauty as `<stem>_aov.exr` so a component split is directly comparable to
        // a Cycles reference. The buckets are the accumulated sum across the capture's frames;
        // divide by the frame count so they average to the beauty (conservation).
        if (m_config.aov) {
            std::filesystem::path aovPath = outputFile;
            aovPath.replace_filename(outputFile.stem().string() + "_aov" + outputFile.extension().string());
            std::vector<float> aovBuckets;
            renderer().aovBuckets(aovBuckets);
            const std::uint32_t frames = offscreenFrameCount();
            if (!aovBuckets.empty() && frames > 0U) {
                const float invFrames = 1.0F / static_cast<float>(frames);
                for (float& f : aovBuckets) {
                    f *= invFrames;
                }
                ok = harmonia::presentation::ImageCapture::saveExrAov(m_context.deviceContext(),
                                                                      m_commandPool,
                                                                      estimatorImage,
                                                                      aovBuckets,
                                                                      aovPath,
                                                                      m_workingColorSpace) &&
                     ok;
            }
        }
    }

    // Tone-mapped PNG. To match the interactive window, run the SAME tone mapper operator
    // (m_tonemapper) into a fixed 8-bit sRGB capture image and read that back - instead of a
    // separate, hardcoded CPU tone map. Falls back to the CPU ACES path only when the tone
    // mapper stage is unavailable.
    std::filesystem::path pngPath = outputFile;
    if (!isPng) {
        pngPath.replace_extension(".png");
    }
    if (m_toneMapper.isValid() && m_offscreen.tonemapToCaptureImage(deviceContext(),
                                                                    commandPool(),
                                                                    m_swapchain.extent(),
                                                                    sceneOutputImage(),
                                                                    sceneOutputStageMask(),
                                                                    sceneOutputAccessMask(),
                                                                    m_tonemapper,
                                                                    m_workingColorSpace,
                                                                    m_glarePass,
                                                                    m_config.glare)) {
        // Capture image is VK_FORMAT_R8G8B8A8_UNORM (RGBA) - no channel swap needed.
        ok = harmonia::presentation::ImageCapture::saveSdrPng(
                 m_context.deviceContext(), m_commandPool, m_offscreen.captureImage(), pngPath, /*swapRB=*/false) &&
             ok;
    } else {
        ok = harmonia::presentation::ImageCapture::savePng(m_context.deviceContext(),
                                                           m_commandPool,
                                                           sceneOutputImage(),
                                                           pngPath,
                                                           m_workingColorSpace,
                                                           static_cast<Tonemapper>(m_tonemapper)) &&
             ok;
    }
    return ok;
}

bool App::saveExr(const std::filesystem::path& path) {
    if (core::waitDeviceQuiescent(m_context.deviceContext().device) != VK_SUCCESS)
        return false;
    const core::Image& estimatorImage = m_config.denoiseCapture ? m_hdrImage : sceneOutputImage();
    return harmonia::presentation::ImageCapture::saveExr(
        m_context.deviceContext(), m_commandPool, estimatorImage, path, m_workingColorSpace);
}

} // namespace harmonia::app
