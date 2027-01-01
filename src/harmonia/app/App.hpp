#ifndef HARMONIA_APP_APP_HPP
#define HARMONIA_APP_APP_HPP

#include <volk/volk.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "harmonia/app/AppConfig.hpp"
#include "harmonia/app/CliParser.hpp"
#include "harmonia/app/FrameSync.hpp"
#include "harmonia/app/GreenScreenRenderer.hpp"
#include "harmonia/app/IRenderer.hpp"
#include "harmonia/app/ISessionClient.hpp"
#include "harmonia/app/OffscreenCapture.hpp"
#include "harmonia/app/RenderSession.hpp"
#include "harmonia/core/CommandPool.hpp"
#include "harmonia/core/Image.hpp"
#include "harmonia/core/MemoryBudget.hpp"
#include "harmonia/core/PipelineBinaryCache.hpp"
#include "harmonia/core/VulkanHandle.hpp"
#include "harmonia/pipeline/GlarePass.hpp"
#include "harmonia/pipeline/IRenderPass.hpp"
#include "harmonia/pipeline/SceneOutputCopyPass.hpp"
#include "harmonia/presentation/Swapchain.hpp"
#include "harmonia/presentation/ToneMapper.hpp"
#include "harmonia/renderer/Descriptors.hpp"
#include "harmonia/scene/ISceneBuilder.hpp"
#include "harmonia/scene/IblProbe.hpp"
#include "harmonia/scene/SceneLoader.hpp"
#include "harmonia/utils/ColorSpace.hpp"
#include "harmonia/vulkan_init/Context.hpp"

namespace harmonia::app {

/// The window host of Harmonia-based renderers.
///
/// Owns what a window needs: the SDL window, the swapchain, the display stages (the
/// display tone mapper, the green-screen overlay), the present path, resize handling,
/// window input and the command line (`run()`). The frame orchestration — the Vulkan
/// context, the command pool, the descriptors, the pipeline-binary cache, the HDR and
/// denoised images, the frame slots and their timeline, the scene load with its guards,
/// the scene stages, the capture with its export and the one animation clock — lives in
/// the `RenderSession` the host creates and drives through that class's public API.
///
/// The host is the session's client: `App` implements `ISessionClient` with the hooks
/// below, so a renderer plugs in exactly as before, and the protected services of this
/// class (`hdrImage()`, `commandPool()`, `animationClock()`, `loadScene()`, ...) forward
/// to the session.
///
/// The pipeline contract: the injected IRenderer produces a *linear* image in
/// the scene-referred working color space (Rec.2020 or Rec.709 primaries);
/// the host's shared presentation::ToneMapper is the glue that converts it to the
/// display-referred output (HDR10/HLG/scRGB/P3/SDR). Hyperion and Theia only
/// implement the hooks below and inject their renderer.
class App : public ISessionClient {
  public:
    using Config = AppConfig;
    /// THE animation clock - the ONE source of animation time for EVERY consumer: scene
    /// stamping, deformation, TLAS refit and the scripted camera. Owned by the session
    /// (`RenderSession::AnimationClock`): one call derives the time AND its change key
    /// together, so a key/seconds pair can never disagree.
    using AnimationClock = RenderSession::AnimationClock;

    App() = default;
    App(const App&) = delete;
    App& operator=(const App&) = delete;
    App(App&&) = delete;
    App& operator=(App&&) = delete;
    virtual ~App();

    /// Bootstrap, load the scene, then run offscreen capture or the
    /// interactive loop. Returns the process exit code.
    int run(Config&& config);

  protected:
    // ── Hooks (renderer injection) ──────────────────────────────────────────
    //
    // These hooks are the host's implementation of ISessionClient: the session the host
    // drives calls them through that interface, so their names and defaults are the
    // interface's.

    /// The injected scene-referred renderer (e.g. Hyperion's path tracer,
    /// Theia's forward stack). Valid after onInitialize() succeeded.
    [[nodiscard]] virtual IRenderer& renderer() noexcept override = 0;

    /// The renderer's scene the scene::SceneLoader streams geometry into. Called
    /// during every loadScene(); recreate the scene in onSceneUnload().
    [[nodiscard]] virtual scene::ISceneBuilder& sceneBuilder() noexcept override = 0;

    /// Create renderer-specific resources (pipelines, passes, ...). Called
    /// once after the host bootstrap (context, swapchain, descriptors,
    /// tonemapper and HDR image all exist).
    [[nodiscard]] virtual bool onInitialize() override = 0;

    /// Build renderer-side scene state (acceleration structures, descriptor
    /// updates, camera, IBL wiring via iblProbe()). The scene geometry has
    /// already been streamed into sceneBuilder().
    [[nodiscard]] virtual bool onSceneLoaded(const scene::SceneLoader::SceneConfig& sceneConfig) override = 0;

    /// Tear down scene state before a (re)load. Default: no-op. The host has
    /// already waited for the device to idle.
    virtual void onSceneUnload() override {}

    /// Renderer-specific input. Return true when the event was consumed
    /// (e.g. to override the default ESC-quits behaviour).
    virtual bool onEvent(const SDL_Event& event) {
        static_cast<void>(event);
        return false;
    }

    /// Called after renderer().record() and before the scene stages are recorded.
    /// The default returns {renderCmd, VK_NULL_HANDLE} for the single-queue path.
    /// Subclasses may override to split the frame across an async compute queue:
    ///   - end renderCmd and submit it to the graphics queue (signalling a semaphore)
    ///   - dispatch async compute work on a separate queue
    ///   - begin and return a fresh graphics-family command buffer that the caller
    ///     will use to record the scene stages (denoiser etc.)
    /// @return {stagesCmd, asyncWaitSem}: cmd for scene stages and an optional binary
    ///         semaphore the final stages submit waits on (VK_NULL_HANDLE = no wait)
    [[nodiscard]] virtual std::pair<VkCommandBuffer, VkSemaphore>
    onBeforeSceneStages(VkCommandBuffer renderCmd) noexcept override {
        return {renderCmd, VK_NULL_HANDLE};
    }

    /// A subclass coordinating extra producer passes (e.g. async GI) may supply
    /// their completion adapter instead of the injected renderer's adapter.
    [[nodiscard]] virtual IFrameCompletion* sceneFrameCompletion() noexcept override {
        return renderer().frameCompletion();
    }

    /// Producer work is now complete. Record any dependent renderer-owned post
    /// passes here; the shared scene stages follow. Default preserves old order.
    virtual void onSceneFrameReady(VkCommandBuffer cmd) noexcept override { static_cast<void>(cmd); }

    /// Per-frame update (camera controller, window title, ...).
    virtual void onUpdate(float dtSeconds) { static_cast<void>(dtSeconds); }

    /// Called after the host completed a resize (swapchain, HDR image and
    /// tonemapper recreated, renderer().onResize() returned true).
    virtual void onResized(VkExtent2D extent) { static_cast<void>(extent); }

    /// Number of frames to record for an offscreen capture (--output) before
    /// the image is saved (samples for an accumulating path tracer, warmup
    /// frames for a real-time renderer).
    [[nodiscard]] virtual std::uint32_t offscreenFrameCount() const noexcept override {
        return std::max(m_config.offscreenFrames, 1U);
    }

    // ── Services for subclasses ─────────────────────────────────────────────
    //
    // Forwarders to the session the host drives (unchanged names and signatures).
    // Before `run()` created the session they answer with the empty state.

    [[nodiscard]] const Config& config() const noexcept { return m_config; }

    /// Enable progressive accumulation in the interactive (windowed) path so a
    /// stationary view converges instead of showing each raw, per-frame
    /// stochastic sample (camera jitter, env/shadow sampling, GI). The renderer
    /// must call resetAccumulation() whenever the view changes (camera move,
    /// exposure change, ...) so accumulation restarts. Off by default; the
    /// offscreen capture path always accumulates regardless of this flag.
    void setInteractiveAccumulation(bool enabled) noexcept {
        if (m_session) {
            m_session->setInteractiveAccumulation(enabled);
        }
    }

    /// Restart progressive accumulation from the next frame (drop the converged
    /// history). Call when the camera moves or any view-affecting parameter
    /// changes. No-op cost when interactive accumulation is disabled.
    void resetAccumulation() noexcept {
        if (m_session) {
            m_session->resetAccumulation();
        }
    }

    [[nodiscard]] SDL_Window* window() const noexcept { return m_window; }
    [[nodiscard]] vulkan_init::Context& context() noexcept { return m_session ? m_session->context() : noContext(); }
    [[nodiscard]] const DeviceContext& deviceContext() const noexcept {
        return m_session ? m_session->deviceContext() : noDeviceContext();
    }
    [[nodiscard]] const core::CommandPool& commandPool() const noexcept {
        return m_session ? m_session->commandPool() : noCommandPool();
    }
    [[nodiscard]] presentation::Swapchain& swapchain() noexcept { return m_swapchain; }
    [[nodiscard]] renderer::Descriptors& descriptors() noexcept {
        return m_session ? m_session->descriptors() : noDescriptors();
    }
    [[nodiscard]] core::Image& hdrImage() noexcept { return m_session ? m_session->hdrImage() : noImage(); }
    [[nodiscard]] const std::optional<scene::IblProbe>& iblProbe() const noexcept {
        return m_session ? m_session->iblProbe() : noIblProbe();
    }
    [[nodiscard]] utils::ColorSpace::WorkingColorSpace workingColorSpace() const noexcept {
        return m_session ? m_session->workingColorSpace() : utils::ColorSpace::WorkingColorSpace::LinRec2020;
    }
    [[nodiscard]] std::uint32_t tonemapper() const noexcept { return m_session ? m_session->tonemapper() : 0U; }
    [[nodiscard]] std::uint32_t frameIndex() const noexcept { return m_session ? m_session->frameIndex() : 0U; }

    /// ANI7: the logical ANIMATION tick index the renderer's per-frame animation
    /// update (setAnimationTime = index / animationFps) must use. Sequence render
    /// (--sequence-frames) pins it to the OUTPUT frame index so every accumulation
    /// sample of output frame k renders the same scene state; otherwise it is the
    /// raw per-render-frame index (ANI2's deterministic tick, unchanged).
    /// ANI8 `--frame N`: the whole clock is offset by config.animationStartFrame,
    /// so output frame k renders tick N + k (movie frame generation) and the
    /// interactive window starts at N.
    [[nodiscard]] std::uint32_t animationFrameIndex() const noexcept {
        return m_session ? m_session->animationFrameIndex() : 0U;
    }

  public:
    /// The animation time one accumulation sample of one output frame renders
    /// at in a sequence capture. Pure: the same arguments give the same result,
    /// so a capture is reproducible from --rng-seed (RenderSession::sequenceSampleClock).
    [[nodiscard]] static AnimationClock sequenceSampleClock(const AppConfig& config,
                                                            double fps,
                                                            std::uint32_t outputFrame,
                                                            std::uint32_t sample,
                                                            std::uint32_t accumulationCount = 0U) noexcept {
        return RenderSession::sequenceSampleClock(config, fps, outputFrame, sample, accumulationCount);
    }

    /// The time sample that accumulation frame `frame` renders when `count` accumulation
    /// frames integrate `timeSamples` instants of an output frame
    /// (RenderSession::timeSampleOfFrame).
    [[nodiscard]] static std::uint32_t
    timeSampleOfFrame(std::uint32_t frame, std::uint32_t count, std::uint32_t timeSamples) noexcept {
        return RenderSession::timeSampleOfFrame(frame, count, timeSamples);
    }

    /// The clock for the sample being rendered. Outside a sequence capture it
    /// is the raw per-render-frame tick (deterministic; interactive use).
    [[nodiscard]] AnimationClock animationClock(double fps) const noexcept {
        return m_session ? m_session->animationClock(fps) : AnimationClock{};
    }

    /// True while a sequence capture renders. The capture restarts
    /// accumulation once per output frame and owns that restart, so a renderer
    /// must not restart it again inside one: with a shutter the animation time
    /// and the camera change once per time-sample stratum (not per accumulation
    /// frame, see timeSampleOfFrame), and all of those samples accumulate into
    /// the one exposure.
    [[nodiscard]] bool sequenceCaptureActive() const noexcept {
        return m_session && m_session->sequenceCaptureActive();
    }

  protected:
    /// Resolve + load a scene file (full path or bare name). Reusable at
    /// runtime for scene switching.
    [[nodiscard]] bool loadScene(const std::filesystem::path& sceneFile);

    /// Stop the interactive loop after the current frame.
    void requestQuit() noexcept {
        if (m_session) {
            m_session->requestStop();
        }
    }

    /// Save the current HDR image as a scene-referred EXR (untonemapped,
    /// chromaticities-tagged). The matching tonemapped PNG is written by the
    /// offscreen path only.
    bool saveExr(const std::filesystem::path& path) { return m_session && m_session->saveExr(path); }

    /// A3(b): returns the A-SVGF gradient/variance image view from the shared denoiser pass,
    /// or VK_NULL_HANDLE when the denoiser is disabled or gradient tracking is off.
    /// Renderers can pass this to their GI pass for per-pixel adaptive firefly clamping.
    [[nodiscard]] VkImageView denoiserGradientImageView() const noexcept {
        return m_session ? m_session->denoiserGradientImageView() : VK_NULL_HANDLE;
    }

  private:
    [[nodiscard]] bool bootstrap();
    void shutdown() noexcept;
    int mainLoop();
    /// Acquire, tonemap, present the given completed scene-referred frame.
    void presentFrame(std::uint32_t slot, std::uint64_t renderValue);
    [[nodiscard]] std::optional<std::uint32_t> acquireFrame(std::uint32_t slot) noexcept;
    void recordDisplayBarriers(VkCommandBuffer cmd, std::uint32_t imageIndex) noexcept;
    [[nodiscard]] VkResult
    submitDisplay(std::uint32_t slot, std::uint32_t imageIndex, std::uint64_t renderValue) noexcept;
    void presentAndHandleResize(std::uint32_t imageIndex) noexcept;
    void handleResize(std::uint32_t w, std::uint32_t h);
    /// The display tone mapper for the swapchain's format when the tonemapper stage is on.
    [[nodiscard]] bool createToneMapper();
    /// The display stage list for the current stage configuration: the tone-map stage,
    /// which adds the session's glare. Logs the "Display stages:" line.
    void rebuildDisplayStages() noexcept;
    void logStartupProgress(std::string_view phase) const noexcept;
    [[nodiscard]] double windowAgeMilliseconds() const noexcept;
    [[nodiscard]] bool hasTonemapStage() const noexcept { return !m_displayStages.empty(); }
    [[nodiscard]] std::filesystem::path resolveScenePath(const std::filesystem::path& sceneFile) const;
    /// A failure after which no consistent state is left to continue from (a resize that
    /// could not be completed, a presentation error): the loop ends and the process exits
    /// with code 1 (the session's latch).
    void stopRun() noexcept {
        if (m_session) {
            m_session->stopRun();
        }
    }

    // The empty answers of the forwarders before the session exists.
    [[nodiscard]] static vulkan_init::Context& noContext() noexcept {
        static vulkan_init::Context empty;
        return empty;
    }
    [[nodiscard]] static const DeviceContext& noDeviceContext() noexcept {
        static const DeviceContext empty;
        return empty;
    }
    [[nodiscard]] static const core::CommandPool& noCommandPool() noexcept {
        static const core::CommandPool empty;
        return empty;
    }
    [[nodiscard]] static renderer::Descriptors& noDescriptors() noexcept {
        static renderer::Descriptors empty;
        return empty;
    }
    [[nodiscard]] static core::Image& noImage() noexcept {
        static core::Image empty;
        return empty;
    }
    [[nodiscard]] static const std::optional<scene::IblProbe>& noIblProbe() noexcept {
        static const std::optional<scene::IblProbe> empty;
        return empty;
    }

    // VK18 (VK_EXT_present_timing) rolling cadence statistics — telemetry only.
    std::uint64_t m_presentTimingSamples = 0;
    std::uint64_t m_presentTimingIntervalSumNs = 0;
    std::uint64_t m_presentTimingIntervalMaxNs = 0;
    std::uint64_t m_presentTimingIncomplete = 0;
    std::uint64_t m_presentTimingLastNs = 0;

    SDL_Window* m_window{};
    /// Pacing diagnostic counters (I6 verification, TASK: pacing oracle): every 300
    /// rendered frames mainLoop() logs the rendered/flips ratio — the measurable
    /// frames-per-flip contract check (N=1 → R≈F, N=4 → F≈R/4).
    std::uint64_t m_pacingRenderedFrames = 0;
    std::uint64_t m_pacingFlippedFrames = 0;
    std::uint64_t m_windowCreatedNs = 0;
    std::vector<std::unique_ptr<pipeline::IRenderPass>> m_displayStages;
    GreenScreenRenderer m_displayRenderer{};
    presentation::ToneMapper m_toneMapper{};
    presentation::Swapchain m_swapchain{};
    Config m_config{};
    // Declared after the configuration it holds a pointer into, so it is destroyed
    // first (reverse declaration order); shutdown() ends it before either goes.
    std::optional<RenderSession> m_session;

    std::uint32_t m_framesSinceFlip = 0;
    bool m_presentTimingLog = false;
    bool m_firstPresentLogged = false;
    bool m_windowSuspended = false;
    bool m_displayOverlayLogged = false;
};

} // namespace harmonia::app
#endif // HARMONIA_APP_APP_HPP
