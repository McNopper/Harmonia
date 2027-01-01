// RenderSessionCapture.cpp - the capture of a render session: the offscreen
// frame loop of --output (guards, throttle, the animation clock's sequence
// state) and the EXR/PNG export. Methods of harmonia::app::RenderSession split
// out of RenderSession.cpp (TU split, no behavior change).
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "harmonia/app/RenderSession.hpp"
#include "harmonia/core/Env.hpp"
#include "harmonia/core/FrameThrottle.hpp"
#include "harmonia/core/Logger.hpp"
#include "harmonia/core/MemoryBudget.hpp"
#include "harmonia/core/OneShot.hpp"
#include "harmonia/core/ProcessPriority.hpp"
#include "harmonia/presentation/ImageCapture.hpp"
#include "harmonia/vulkan_init/Context.hpp"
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

} // namespace

int RenderSession::captureOffscreen() {
    if (m_config->captureIntervalMs > 0.0 && m_config->sequenceFrames == 0U) {
        // Time-based capture only makes sense as a SEQUENCE of samples (the
        // classic single capture accumulates one state; the interval would
        // advance it per accumulation sample - the warned anti-pattern).
        core::Logger::error(
            "--capture-every-ms requires --sequence-frames (a time-based capture is a sequence of samples)");
        return 1;
    }
    const std::uint32_t frameCount = m_client->offscreenFrameCount();

    // A shutter integrates motion over the exposure: it needs a sequence (a
    // still has no motion to integrate), more than one time sample (one sample
    // is an instant) and an accumulation sample for each time sample.
    if (m_config->shutter > 0.0f) {
        if (m_config->sequenceFrames == 0U) {
            core::Logger::error("--shutter requires --sequence-frames: a still has no motion to integrate");
            return 1;
        }
        if (m_config->timeSamples < 2U) {
            core::Logger::error("--shutter requires --time-samples >= 2: one time sample is an instant");
            return 1;
        }
        if (frameCount < m_config->timeSamples) {
            core::Logger::error("--time-samples ({}) exceeds the accumulation samples per output frame ({}) - each "
                                "time sample needs at least one; raise --offscreen-frames or lower --time-samples",
                                m_config->timeSamples,
                                frameCount);
            return 1;
        }
    } else if (m_config->timeSamples > 1U) {
        core::Logger::error(
            "--time-samples requires --shutter > 0: without a shutter every time sample renders the same instant");
        return 1;
    }
    core::Logger::info("Offscreen render: {} frame(s) -> {}", frameCount, m_config->outputFile.string());

    // VK21 advisory: warn when a device-local heap is near its budget before a large
    // capture — the display-GPU DWM demotion scenario (driver pages render targets
    // out and interactive use of the machine degrades while the capture runs).
    // Warn early (>80% of budget, or less than 1.5 GiB budget headroom) so swapping is
    // called out before heavy paging starts. The line carries the own/foreign split of
    // the usage: what this process holds and what the other processes on the machine do
    // (core::MemoryBudget).
    if (deviceContext().memoryBudgetSupported) {
        core::logBudgetAdvisory(deviceContext(), core::queryDeviceHeapBudgets(deviceContext()));
    }

    // Opt-in non-crash budget guard: never let over-budget settings march into swap/demotion
    // spirals. Default off (warn-only, unchanged default behavior). When enabled via
    // HARMONIA_FAIL_OVER_BUDGET=1 or HARMONIA_MAX_DEVICE_MEMORY_MIB=<MiB>, exceeding the
    // limit refuses cleanly before capture (and between frames), with no partial image.
    // The decision itself is core::evaluateBudget (core::MemoryBudget), shared with the
    // scene-load and window checks of HARMONIA_BUDGET_GUARD_SCOPE=always; a capture is in
    // the scope unless the variable is `off`.
    const bool guardInScope = core::budgetGuardScope() != core::BudgetGuardScope::Off;
    const auto guardExceeded = [&](std::string_view phase) {
        if (!guardInScope) {
            return false;
        }
        const core::BudgetCheck check = core::checkDeviceBudget(deviceContext(), core::budgetGuardPolicy());
        if (check.verdict != core::BudgetVerdict::Refuse) {
            return false;
        }
        core::logBudgetRefusal(phase, check, core::budgetGuardPolicy());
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
        const auto& ctx = m_context->deviceContext();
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

    // The machine profile resolves the three knobs once (core::machineProfile):
    // - HARMONIA_GPU_THROTTLE_PROFILE=courteous|desktop|shared: below-normal WDDM GPU process
    //   priority and a mild 80% duty-cycle target by default.
    // - HARMONIA_GPU_LOW_PRIORITY=0|1 and HARMONIA_THROTTLE_DUTY_PCT=<1..100> win over the
    //   profile (100 = no sleeps).
    // - HARMONIA_THROTTLE_MAX_SLEEP_MS caps idle sleep per frame (default 100 ms).
    // Sleeping happens ONLY after the frame's GPU completion is observed on the timeline,
    // so it never overlaps other GPU work and never changes RNG, frame index or pixels.
    const core::MachineProfile& profile = core::machineProfile();
    core::ScopedGpuProcessPriority gpuProcessPriority(profile.lowGpuPriority);
    const double dutyPercent = profile.dutyPercent;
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
            m_sequenceSample = timeSampleOfFrame(i, count, m_config->timeSamples);
            const auto frameStarted = std::chrono::steady_clock::now();
            const auto rendered = renderSceneReferred();
            if (!rendered) {
                core::Logger::error("Offscreen frame failed: VkResult {}; aborting the capture (earlier sequence "
                                    "frames, if any, remain saved)",
                                    static_cast<int>(rendered.error()));
                // Derived renderer resources are destroyed before the session's
                // shutdown: retire earlier slots before returning to their owner.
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
                    if (!m_client->renderer().reportCaptureFailure("offscreen_frame_timing_wait", result) &&
                        result == VK_ERROR_DEVICE_LOST) {
                        vulkan_init::reportDeviceFault(m_context->deviceContext());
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
    if (m_config->sequenceFrames > 0U) {
        core::Logger::info("ANI7 sequence: {} animation frame(s) x {} accumulation frame(s) -> '{}_0000{}'",
                           m_config->sequenceFrames,
                           frameCount,
                           m_config->outputFile.stem().string(),
                           m_config->outputFile.extension().string());
        if (m_config->shutter > 0.0f) {
            core::Logger::info("Shutter: {:.2f} of the frame interval, {} time sample(s) per output frame",
                               m_config->shutter,
                               m_config->timeSamples);
        }
        m_sequenceActive = true;
        bool ok = true;
        for (std::uint32_t k = 0U; k < m_config->sequenceFrames; ++k) {
            m_sequenceFrame = k;
            resetAccumulation();
            if (const int failed = renderBatch(frameCount); failed != 0) {
                return failed;
            }
            if (vkDeviceWaitIdle(m_context->deviceContext().device) != VK_SUCCESS) {
                static_cast<void>(core::waitDeviceQuiescent(deviceContext().device));
                return 1;
            }
            ok = saveOffscreenOutputs(sequenceOutputPath(m_config->outputFile, k)) && ok;
        }
        m_sequenceActive = false;
        return ok ? 0 : 1;
    }

    if (const int failed = renderBatch(frameCount); failed != 0) {
        return failed;
    }
    if (vkDeviceWaitIdle(m_context->deviceContext().device) != VK_SUCCESS) {
        static_cast<void>(core::waitDeviceQuiescent(deviceContext().device));
        return 1;
    }
    if (throttleActive && throttledSleepSec > 0.0) {
        core::Logger::info("Offscreen GPU throttle summary: {:.3f} s idle sleep inserted (duty target {:.1f}%)",
                           throttledSleepSec,
                           dutyPercent);
    }
    return saveOffscreenOutputs(m_config->outputFile) ? 0 : 1;
}

bool RenderSession::saveOffscreenOutputs(const std::filesystem::path& outputFile) {
    const bool isPng = (outputFile.extension() == ".png");
    bool ok = true;

    const bool presentationDenoise = m_config->denoiseCapture && !m_config->noPostfx;
    if (presentationDenoise && !m_sceneOutputUsesDenoised) {
        core::Logger::error("--denoise-capture requested but the shared denoiser stage is unavailable; refusing to "
                            "export a raw fallback");
        return false;
    }

    const core::Image& estimatorImage = m_config->denoiseCapture ? m_hdrImage : sceneOutputImage();
    if (m_config->denoiseCapture) {
        core::Logger::info("Capture presentation: denoiser={}, primary EXR raw, denoised linear EXR={}",
                           presentationDenoise,
                           presentationDenoise && !isPng);
    }

    // Scene-referred linear EXR (chromaticities-tagged, untonemapped) when not a bare .png.
    if (!isPng) {
        ok = harmonia::presentation::ImageCapture::saveExr(
            m_context->deviceContext(), m_commandPool, estimatorImage, outputFile, m_workingColorSpace);
        if (presentationDenoise) {
            std::filesystem::path denoisedPath = outputFile;
            denoisedPath.replace_filename(outputFile.stem().string() + "_denoised" + outputFile.extension().string());
            // The presentation EXR and the PNG below are two exports of the SAME
            // denoised scene-linear image; neither is generated from the other.
            ok =
                harmonia::presentation::ImageCapture::saveExr(
                    m_context->deviceContext(), m_commandPool, sceneOutputImage(), denoisedPath, m_workingColorSpace) &&
                ok;
        }

        // Light-path AOV (LIGHT_PATH_AOV_DESIGN.md): write the eight Cycles-compatible buckets
        // alongside the beauty as `<stem>_aov.exr` so a component split is directly comparable to
        // a Cycles reference. The buckets are the accumulated sum across the capture's frames;
        // divide by the frame count so they average to the beauty (conservation).
        if (m_config->aov) {
            std::filesystem::path aovPath = outputFile;
            aovPath.replace_filename(outputFile.stem().string() + "_aov" + outputFile.extension().string());
            std::vector<float> aovBuckets;
            m_client->renderer().aovBuckets(aovBuckets);
            const std::uint32_t frames = m_client->offscreenFrameCount();
            if (!aovBuckets.empty() && frames > 0U) {
                const float invFrames = 1.0F / static_cast<float>(frames);
                for (float& f : aovBuckets) {
                    f *= invFrames;
                }
                ok = harmonia::presentation::ImageCapture::saveExrAov(m_context->deviceContext(),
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
    // (the scene's tonemapper) into a fixed 8-bit sRGB capture image and read that back -
    // instead of a separate, hardcoded CPU tone map. The gate is the tonemapper stage of
    // the session's configuration (the capture tone mapper is the session's own): a window's
    // display tone mapper has no part in it. Falls back to the CPU path when the stage is
    // off or the capture tone mapper cannot be created.
    std::filesystem::path pngPath = outputFile;
    if (!isPng) {
        pngPath.replace_extension(".png");
    }
    if (m_config->stages.tonemapper && m_offscreen.tonemapToCaptureImage(deviceContext(),
                                                                         m_commandPool,
                                                                         m_hdrImage.extent(),
                                                                         sceneOutputImage(),
                                                                         sceneOutputStageMask(),
                                                                         sceneOutputAccessMask(),
                                                                         m_tonemapper,
                                                                         m_workingColorSpace,
                                                                         m_glarePass.get(),
                                                                         m_config->glare)) {
        // Capture image is VK_FORMAT_R8G8B8A8_UNORM (RGBA) - no channel swap needed.
        ok = harmonia::presentation::ImageCapture::saveSdrPng(
                 m_context->deviceContext(), m_commandPool, m_offscreen.captureImage(), pngPath, /*swapRB=*/false) &&
             ok;
    } else {
        ok = harmonia::presentation::ImageCapture::savePng(m_context->deviceContext(),
                                                           m_commandPool,
                                                           sceneOutputImage(),
                                                           pngPath,
                                                           m_workingColorSpace,
                                                           static_cast<Tonemapper>(m_tonemapper)) &&
             ok;
    }
    return ok;
}

} // namespace harmonia::app
