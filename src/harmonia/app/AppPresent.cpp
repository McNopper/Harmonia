// AppPresent.cpp - the interactive display path of App: frame acquire,
// present barriers/submit, resize handling, and the main loop. Methods
// of harmonia::app::App split out of App.cpp (TU split, no behavior change).
// The frames themselves are the session's (RenderSession::renderSceneReferred);
// this file presents them.
#include <chrono>
#include <cstdint>
#include <string_view>
#include <thread>

#include "harmonia/app/App.hpp"
#include "harmonia/app/AppDetail.hpp"
#include "harmonia/core/Barrier.hpp"
#include "harmonia/core/Logger.hpp"
#include "harmonia/core/OneShot.hpp"
#include "harmonia/vulkan_init/DeviceFault.hpp"

namespace harmonia::app {
namespace {
/// I6 pacing diagnostic cadence: one log line every kPacingLogInterval rendered
/// frames (low-noise by design; unconditional — no config knob).
constexpr std::uint64_t kPacingLogInterval = 300;
/// The pause of the interactive loop while the window has no drawable (minimized, 0×0):
/// about one 60 Hz frame, so a restore is noticed within the loop's own cadence.
constexpr std::chrono::milliseconds kSuspendedPause{16};
/// The cadence of the device-memory budget guard and of the foreign-pressure warning in
/// the interactive window: every 30 rendered frames.
constexpr std::uint32_t kBudgetCheckInterval = 30;
} // namespace

void App::presentFrame(std::uint32_t slot, std::uint64_t renderValue) {
    auto imageIndex = acquireFrame(slot);
    if (!imageIndex) {
        return;
    }
    const FrameSync& sync = m_session->frameSync();

    recordDisplayBarriers(sync.displayCmd(slot), *imageIndex);

    const pipeline::PassContext displayPassContext{
        .cmd = sync.displayCmd(slot),
        .frameIndex = m_session->frameIndex(),
        .frameSampleIndex = m_session->frameIndex(),
        .rngSeed = m_config.rngSeed,
        .deterministicReplay = m_config.deterministicReplay,
        .extent = m_swapchain.extent(),
        .hdrBuffer = &m_session->hdrImage(),
        .gNormalView = VK_NULL_HANDLE,
        .gDepthView = VK_NULL_HANDLE,
        .denoised = m_session->denoisedOutput(),
        .swapchainView = m_swapchain.imageView(*imageIndex),
        .colorSpace = m_swapchain.outputColorSpace(),
        .tonemapper = m_session->tonemapper(),
        .workingColorSpace = m_session->workingColorSpace(),
    };
    for (const auto& pass : m_displayStages) {
        if (pass) {
            pass->record(displayPassContext);
        }
    }

    bool swapchainInGeneral = false;
    if (!hasTonemapStage() && !m_config.displayOverlay) {
        const std::array toGeneral{
            core::imageBarrier(m_swapchain.image(*imageIndex),
                               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                               VK_IMAGE_LAYOUT_GENERAL,
                               VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                               VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                               VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                               VK_ACCESS_2_TRANSFER_WRITE_BIT),
        };
        core::pipelineBarrier(sync.displayCmd(slot), toGeneral);
        const VkClearColorValue clear{
            .float32 = {0.0F, 0.0F, 0.0F, 1.0F},
        };
        const VkImageSubresourceRange range{
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = 1,
        };
        vkCmdClearColorImage(
            sync.displayCmd(slot), m_swapchain.image(*imageIndex), VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &range);
        swapchainInGeneral = true;
    }

    if (m_config.displayOverlay) {
        if (!m_displayOverlayLogged) {
            core::Logger::info("Display overlay renderer enabled");
            m_displayOverlayLogged = true;
        }
        const std::array displayPreBarriers{
            core::imageBarrier(m_swapchain.image(*imageIndex),
                               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                               VK_IMAGE_LAYOUT_GENERAL,
                               VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                               VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                               VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                               VK_ACCESS_2_TRANSFER_WRITE_BIT),
        };
        core::pipelineBarrier(sync.displayCmd(slot), displayPreBarriers);
        swapchainInGeneral = true;

        const RenderTarget displayTarget{
            .image = m_swapchain.image(*imageIndex),
            .view = m_swapchain.imageView(*imageIndex),
            .extent = m_swapchain.extent(),
            .colorSpace = m_swapchain.outputColorSpace(),
            .workingColorSpace = m_session->workingColorSpace(),
        };
        m_displayRenderer.record(sync.displayCmd(slot), displayTarget);
    }

    const std::array presentBarrier{
        core::imageBarrier(m_swapchain.image(*imageIndex),
                           swapchainInGeneral ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                           VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                           swapchainInGeneral ? VK_PIPELINE_STAGE_2_TRANSFER_BIT
                                              : VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                           swapchainInGeneral ? VK_ACCESS_2_TRANSFER_WRITE_BIT : VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                           VK_PIPELINE_STAGE_2_NONE,
                           0),
    };
    core::pipelineBarrier(sync.displayCmd(slot), presentBarrier);

    if (submitDisplay(slot, *imageIndex, renderValue) != VK_SUCCESS) {
        // The acquired image stays unpresented and the slot's display value is never
        // signalled: a loop that kept acquiring would strand one image per frame.
        stopRun();
        return;
    }

    presentAndHandleResize(*imageIndex);
}

std::optional<std::uint32_t> App::acquireFrame(std::uint32_t slot) noexcept {

    std::uint32_t imageIndex = 0;
    const FrameSync& sync = m_session->frameSync();
    VkResult result = m_swapchain.acquireNextImage(sync.imageAvailable(slot), imageIndex);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        const VkExtent2D extent = windowPixelExtent(m_window);
        handleResize(extent.width, extent.height);
        return std::nullopt;
    }
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        core::Logger::error("presentation::Swapchain acquire failed: VkResult {}", static_cast<int>(result));
        // VK16: device-lost forensics — diagnosability only, never masks the error.
        if (result == VK_ERROR_DEVICE_LOST) {
            vulkan_init::reportDeviceFault(m_session->deviceContext());
        }
        // Only OUT_OF_DATE is recoverable (a resize). Any other error repeats on every
        // frame while the loop keeps rendering: stop the run with exit code 1.
        stopRun();
        return std::nullopt;
    }

    vkResetCommandBuffer(sync.displayCmd(slot), 0);
    const VkCommandBufferBeginInfo beginInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .pNext = nullptr,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        .pInheritanceInfo = nullptr,
    };
    if (vkBeginCommandBuffer(sync.displayCmd(slot), &beginInfo) != VK_SUCCESS) {
        core::Logger::error("Failed to begin display command buffer");
        stopRun();
        return std::nullopt;
    }
    return imageIndex;
}

void App::recordDisplayBarriers(VkCommandBuffer cmd, std::uint32_t imageIndex) noexcept {
    // The acquire wait and the layout transition must use the same stage scope:
    // the layout transition itself must be ordered after the acquire operation.
    const VkPipelineStageFlags2 imageAcquireStage =
        hasTonemapStage() ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT : VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    const std::array preToneMapBarriers{
        core::imageBarrier(m_session->sceneOutputImage().handle(),
                           VK_IMAGE_LAYOUT_GENERAL,
                           VK_IMAGE_LAYOUT_GENERAL,
                           m_session->sceneOutputStageMask(),
                           m_session->sceneOutputAccessMask(),
                           VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                           VK_ACCESS_2_SHADER_READ_BIT),
        core::imageBarrier(m_swapchain.image(imageIndex),
                           m_session->frameSync().swapchainLayout(imageIndex),
                           VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                           imageAcquireStage,
                           0,
                           VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                           VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT),
    };
    core::pipelineBarrier(cmd, preToneMapBarriers);
}

VkResult App::submitDisplay(std::uint32_t slot, std::uint32_t imageIndex, std::uint64_t renderValue) noexcept {
    const FrameSync& sync = m_session->frameSync();

    if (vkEndCommandBuffer(sync.displayCmd(slot)) != VK_SUCCESS) {
        core::Logger::error("Failed to end display command buffer");
        return VK_ERROR_UNKNOWN;
    }

    const std::uint64_t displayValue = m_session->allocateTimelineValue();
    const VkPipelineStageFlags2 sceneReadyWaitStage =
        hasTonemapStage() ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    const VkPipelineStageFlags2 imageAcquireWaitStage =
        hasTonemapStage() ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT : VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    const std::array<VkSemaphoreSubmitInfo, 2> waitInfos{{
        {
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .pNext = nullptr,
            .semaphore = sync.timeline(),
            .value = renderValue,
            .stageMask = sceneReadyWaitStage,
            .deviceIndex = 0,
        },
        {
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .pNext = nullptr,
            .semaphore = sync.imageAvailable(slot),
            .value = 0,
            .stageMask = imageAcquireWaitStage,
            .deviceIndex = 0,
        },
    }};
    const std::array<VkSemaphoreSubmitInfo, 2> signalInfos{{
        {
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .pNext = nullptr,
            .semaphore = sync.renderComplete(imageIndex),
            .value = 0,
            .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .deviceIndex = 0,
        },
        {
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .pNext = nullptr,
            .semaphore = sync.timeline(),
            .value = displayValue,
            .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .deviceIndex = 0,
        },
    }};
    const VkResult result = core::submitOneShot(
        m_session->deviceContext().graphicsQueue, sync.displayCmd(slot), VK_NULL_HANDLE, 0, waitInfos, signalInfos);
    if (result != VK_SUCCESS) {
        core::Logger::error("Display submit failed: VkResult {}", static_cast<int>(result));
        // VK16: device-lost forensics — diagnosability only, never masks the error.
        if (result == VK_ERROR_DEVICE_LOST) {
            vulkan_init::reportDeviceFault(m_session->deviceContext());
        }
        return result;
    }

    // This slot must not be reused until display has also completed.
    m_session->markSlotComplete(slot, displayValue);
    return VK_SUCCESS;
}

void App::presentAndHandleResize(std::uint32_t imageIndex) noexcept {
    const VkResult result = m_swapchain.present(m_session->deviceContext().graphicsQueue,
                                                imageIndex,
                                                m_session->frameSync().renderComplete(imageIndex),
                                                m_presentTimingLog);
    if (!m_firstPresentLogged) {
        m_firstPresentLogged = true;
        core::Logger::info("startup: first_present_returned window_age_ms={:.3f} VkResult={}",
                           windowAgeMilliseconds(),
                           static_cast<int>(result));
    }
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) {
        m_session->setSwapchainImageLayout(imageIndex, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        const VkExtent2D extent = windowPixelExtent(m_window);
        handleResize(extent.width, extent.height);
        return;
    }
    if (result == VK_ERROR_PRESENT_TIMING_QUEUE_FULL_EXT) {
        // The timing request is rejected but its semaphore wait is enqueued.
        // Do not retry the present or acquire more images. Drain completed
        // records, then use the existing bounded failed-present/rebuild path
        // to release the still-acquired image and retire the old swapchain.
        core::Logger::warn("Present timing queue full; draining records and rebuilding the swapchain");
        static_cast<void>(m_swapchain.pollPresentTiming());
        m_session->setSwapchainImageLayout(imageIndex, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        const VkExtent2D extent = windowPixelExtent(m_window);
        handleResize(extent.width, extent.height);
        return;
    }
    if (result != VK_SUCCESS) {
        core::Logger::error("Present failed: VkResult {}", static_cast<int>(result));
        // VK16: device-lost forensics — diagnosability only, never masks the error.
        if (result == VK_ERROR_DEVICE_LOST) {
            vulkan_init::reportDeviceFault(m_session->deviceContext());
        }
        // Only OUT_OF_DATE and SUBOPTIMAL are recoverable (a resize). Any other error
        // repeats on every frame while the loop keeps rendering without presenting:
        // stop the run with exit code 1.
        m_session->setSwapchainImageLayout(imageIndex, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        stopRun();
        return;
    }
    m_session->setSwapchainImageLayout(imageIndex, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);

    // VK18: drain past-presentation timings into rolling cadence statistics.
    // Telemetry only — no pacing, ownership or dispatch decision reads these values.
    if (m_presentTimingLog) {
        for (const auto& sample : m_swapchain.pollPresentTiming()) {
            ++m_presentTimingSamples;
            if (sample.lastStageTime != 0U) {
                if (m_presentTimingLastNs != 0U && sample.lastStageTime > m_presentTimingLastNs) {
                    const std::uint64_t interval = sample.lastStageTime - m_presentTimingLastNs;
                    m_presentTimingIntervalSumNs += interval;
                    m_presentTimingIntervalMaxNs =
                        interval > m_presentTimingIntervalMaxNs ? interval : m_presentTimingIntervalMaxNs;
                }
                m_presentTimingLastNs = sample.lastStageTime;
            }
            if (!sample.complete) {
                ++m_presentTimingIncomplete;
            }
            if (m_presentTimingSamples % 120U == 0U && m_presentTimingIntervalSumNs > 0U) {
                const auto intervals = m_presentTimingSamples > 1U ? m_presentTimingSamples - 1U : 1U;
                const double meanMs =
                    static_cast<double>(m_presentTimingIntervalSumNs) / 1.0e6 / static_cast<double>(intervals);
                const double maxMs = static_cast<double>(m_presentTimingIntervalMaxNs) / 1.0e6;
                core::Logger::info("[present-timing] n={} mean_interval={:.3f} ms max_interval={:.3f} ms incomplete={}",
                                   m_presentTimingSamples,
                                   meanMs,
                                   maxMs,
                                   m_presentTimingIncomplete);
            }
        }
    }
}

int App::mainLoop() {
    core::Logger::info("Interactive render loop");
    std::uint64_t lastTick = SDL_GetTicksNS();

    while (m_session->running()) {
        SDL_Event event{};
        while (m_session->running() && SDL_PollEvent(&event)) {
            if (onEvent(event)) {
                continue;
            }
            if (event.type == SDL_EVENT_QUIT || (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE)) {
                core::Logger::info("Interactive quit requested: {}",
                                   event.type == SDL_EVENT_QUIT ? "SDL_EVENT_QUIT" : "Escape");
                m_session->requestStop();
            } else if (event.type == SDL_EVENT_WINDOW_RESIZED || event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED ||
                       event.type == SDL_EVENT_WINDOW_RESTORED) {
                // Restoring a minimized window can retain the same SDL pixel size,
                // so no RESIZED/PIXEL_SIZE_CHANGED event is emitted. Recreate the
                // suspended surface explicitly on RESTORED.
                const VkExtent2D extent = windowPixelExtent(m_window);
                handleResize(extent.width, extent.height);
            }
        }

        // A fatal rebuild must not process another resize or call client code
        // against a swapchain that the failed recreation may have retired.
        if (!m_session->running())
            break;

        const std::uint64_t now = SDL_GetTicksNS();
        const float dtSeconds = static_cast<float>(now - lastTick) * 1e-9F;
        lastTick = now;
        deviceContext().refreshMemoryBudget(m_session->frameIndex());
        onUpdate(dtSeconds);

        const VkExtent2D currentWindowExtent = windowPixelExtent(m_window);
        if (!m_session->running() || m_windowSuspended || currentWindowExtent.width == 0U ||
            currentWindowExtent.height == 0U) {
            // A minimized window has no drawable. Keep the previous swapchain
            // intact for the restore/resize event instead of recreating 0×0 images.
            // Sleep rather than yield: a bare yield returns at once when no other
            // thread is ready and spun one core at 100 % for as long as the window
            // stayed minimized. One frame's pause keeps restore latency at the
            // loop's own cadence.
            std::this_thread::sleep_for(kSuspendedPause);
            continue;
        }

        // The device-memory budget guard and the foreign-pressure warning of the
        // window (HARMONIA_BUDGET_GUARD_SCOPE=always, HARMONIA_FOREIGN_PRESSURE_WARN_MIB):
        // every 30 rendered frames, before the next one is recorded.
        if (m_session->frameIndex() % kBudgetCheckInterval == 0U) {
            m_session->warnForeignPressure("in the interactive window");
            if (!m_session->enforceBudgetGuard("in the interactive window")) {
                break;
            }
        }

        // Save the frame slot before renderSceneReferred advances it.
        const std::uint32_t slot = m_session->frameSync().currentSlot();
        const auto renderValue = m_session->renderSceneReferred();
        if (!renderValue) {
            core::Logger::error("Scene-referred frame failed: VkResult {} after {} rendered frames / {} flips",
                                static_cast<int>(renderValue.error()),
                                m_pacingRenderedFrames,
                                m_pacingFlippedFrames);
            if (renderValue.error() == VK_ERROR_DEVICE_LOST) {
                vulkan_init::reportDeviceFault(m_session->deviceContext());
            }
            static_cast<void>(core::waitDeviceQuiescent(deviceContext().device));
            return 1;
        }
        ++m_pacingRenderedFrames;
        // I6: --frames-per-flip — N accumulation frames per swapchain flip. The render
        // half runs every iteration; only the display/present half is gated, so N = 1 is
        // exactly the classic render-then-present cadence.
        ++m_framesSinceFlip;
        if (m_framesSinceFlip >= std::max(m_config.framesPerFlip, 1U)) {
            m_framesSinceFlip = 0;
            presentFrame(slot, *renderValue);
            ++m_pacingFlippedFrames;
        }
        // I6 pacing diagnostic: the measurable frames-per-flip oracle — one line per
        // kPacingLogInterval rendered frames, running counters. N=1 must read R≈F;
        // N=4 must read F≈R/4. Window-drag storms legitimately skew F down (acquire
        // failures mid-resize flip nothing).
        if (m_pacingRenderedFrames % kPacingLogInterval == 0U) {
            core::Logger::info("pacing: rendered {} frames, flipped {} flips (frames-per-flip {})",
                               m_pacingRenderedFrames,
                               m_pacingFlippedFrames,
                               std::max(m_config.framesPerFlip, 1U));
        }
        // Courtesy yield, same rationale as the capture loop. `presentFrame` paces this
        // loop under FIFO present, but with MAILBOX/immediate it does not block and the
        // window then pins the CPU exactly like an offscreen capture. Costs ~nothing.
        std::this_thread::yield();
    }

    core::Logger::info("Interactive render loop ended: rendered {} frames, flipped {} flips, stage failure={}",
                       m_pacingRenderedFrames,
                       m_pacingFlippedFrames,
                       m_session->failed());
    if (core::waitDeviceQuiescent(m_session->deviceContext().device) != VK_SUCCESS)
        return 1;
    return m_session->failed() ? 1 : 0;
}

void App::handleResize(std::uint32_t w, std::uint32_t h) {
    if (m_session->deviceContext().device == VK_NULL_HANDLE) {
        return;
    }
    if (w == 0U || h == 0U) {
        m_windowSuspended = true;
        return;
    }

    // ── What syncs on what (MOD4 v1) ──────────────────────────────────────────
    // The resize path used to open with a whole-device vkDeviceWaitIdle. It is
    // narrowed to two targeted quiesce steps:
    //
    // 1. Swapchain retirement (Swapchain::recreate, directly below — first): waits
    //    the VK_KHR_swapchain_maintenance1 per-present fences of queued presents
    //    (bounded) and releases still-acquired images via vkReleaseSwapchainImagesKHR.
    //    A signaled present fence transitively covers that frame's whole submission
    //    chain: the present waits renderComplete, whose display submit waits the frame
    //    timeline, whose render submit everything else chains through (including an
    //    onBeforeSceneStages async-compute split — its semaphore is waited by the
    //    stages submit). No device idle on this path anymore; the extension-absent
    //    fallback inside recreate() keeps the legacy device idle.
    // 2. The rebuild half (frame slots, HDR/denoised images, stage pipeline, renderer
    //    teardown) still runs under the device idle below — deliberately v1: the
    //    IRenderer::onResize contract states no synchronization requirement, so the
    //    host may not yet assume a renderer's teardown (GiPass/MotionVector/TAA/
    //    ForwardRenderer image+pipeline destroys) is internally synchronized; the idle
    //    also makes the command-buffer resets (resetSlots) and renderComplete
    //    semaphore destroys (FrameSync::onResize) legal even if the bounded fence
    //    wait in recreate() timed out. Crucially it no longer gates the swapchain
    //    retirement — the MOD4 v1 goal. Relaxing it needs an onResize sync contract
    //    (e.g. "all frames referencing renderer-owned resources have completed").
    const VkExtent2D newExtent{
        .width = w,
        .height = h,
    };
    const VkResult recreateResult = m_swapchain.recreate(newExtent);
    if (recreateResult == VK_ERROR_OUT_OF_DATE_KHR) {
        if (!m_windowSuspended) {
            core::Logger::info("Interactive window suspended: surface has no drawable extent after {} rendered frames",
                               m_pacingRenderedFrames);
        }
        m_windowSuspended = true;
        return;
    }
    if (recreateResult != VK_SUCCESS) {
        core::Logger::error("presentation::Swapchain recreate failed: VkResult {}", static_cast<int>(recreateResult));
        stopRun();
        return;
    }
    const bool resumed = m_windowSuspended;
    m_windowSuspended = false;

    if (core::waitDeviceQuiescent(m_session->deviceContext().device) != VK_SUCCESS) {
        stopRun();
        return;
    }

    // Reset frame command buffers (to INITIAL) + completion values before destroying any
    // resources they reference. (Timeline signal values stay monotonic across a resize.)
    m_session->resetFrameSlots();

    // Recreate per-image render-complete semaphores + reset layout tracking for the new
    // swapchain image count. The old semaphores are unconsumed here: queued presents
    // completed before their fences fired in recreate() (or the idle above drained
    // everything on the fallback path).
    static_cast<void>(m_session->attachSwapchain(m_swapchain.imageCount()));
    m_session->setOutputColorSpace(m_swapchain.outputColorSpace());

    // The display stages add the session's glare, which the stage rebuild below replaces:
    // they go first and come back at the end.
    m_displayStages.clear();

    // Every step below replaces a resource the loop renders with. A step that fails
    // leaves the new extent half-built (a new swapchain against the old HDR image, a
    // renderer without its G-buffers), so the run stops with exit code 1 instead of
    // rendering on against the mixed state.
    const auto failResize = [this, w, h](std::string_view what) {
        core::Logger::error("Interactive resize to {}×{} could not rebuild {} - stopping the run", w, h, what);
        stopRun();
    };
    using ResizeStep = RenderSession::ResizeStep;
    const ResizeStep images = m_session->resizeImages(m_swapchain.extent());
    if (images != ResizeStep::None) {
        failResize(images == ResizeStep::HdrImage ? "the HDR image" : "the denoised image");
        return;
    }

    // Recreate tone mapper in case the swapchain format changed (HDR10 ↔ SDR). A tone
    // mapper that cannot be recreated leaves the window without display stages (black)
    // while the renderer keeps drawing: a requested tone mapper must be back.
    if (!createToneMapper() || (m_config.stages.tonemapper && !m_toneMapper.isValid())) {
        failResize("the tone mapper");
        return;
    }

    const ResizeStep pipeline = m_session->rebuildForExtent(m_swapchain.extent());
    if (pipeline != ResizeStep::None) {
        failResize(pipeline == ResizeStep::StagePipeline ? "the stage pipeline" : "the renderer's resources");
        return;
    }
    rebuildDisplayStages();

    if (m_config.displayOverlay) {
        m_displayRenderer.onResize(m_swapchain.extent());
    }

    onResized(m_swapchain.extent());
    if (resumed) {
        core::Logger::info("Interactive window resumed after {} rendered frames", m_pacingRenderedFrames);
    }
}

} // namespace harmonia::app
