#ifndef HARMONIA_APP_RENDERSESSION_HPP
#define HARMONIA_APP_RENDERSESSION_HPP

#include <volk/volk.h>

#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "harmonia/DeviceContext.hpp"
#include "harmonia/app/FrameSync.hpp"
#include "harmonia/app/ISessionClient.hpp"
#include "harmonia/app/OffscreenCapture.hpp"
#include "harmonia/core/CommandPool.hpp"
#include "harmonia/core/Image.hpp"
#include "harmonia/core/MemoryBudget.hpp"
#include "harmonia/core/PipelineBinaryCache.hpp"
#include "harmonia/pipeline/DenoiserBackend.hpp"
#include "harmonia/pipeline/DenoiserDefaults.hpp"
#include "harmonia/pipeline/GlarePass.hpp"
#include "harmonia/pipeline/IRenderPass.hpp"
#include "harmonia/pipeline/PassContext.hpp"
#include "harmonia/renderer/Descriptors.hpp"
#include "harmonia/scene/IblProbe.hpp"
#include "harmonia/scene/SceneLoader.hpp"
#include "harmonia/utils/ColorSpace.hpp"
#include "harmonia/utils/OutputColorSpace.hpp"

namespace harmonia::vulkan_init {
class Context; // defined in a header that includes SDL; this header includes none of it
} // namespace harmonia::vulkan_init

struct SDL_Window; // the window host's window; the session never dereferences it

namespace harmonia::app {

/// The engine's frame orchestration, independent of any window: the render interface's
/// engine side (ARCHITECTURE.md, the two major interfaces).
///
/// A session owns the Vulkan context, the command pool, the shared descriptors, the
/// pipeline-binary cache, the HDR and denoised images, the frame slots (`FrameSync`) with
/// their timeline, the scene load with its guards, the scene stages (accumulation, denoiser,
/// the lens glare), the completion drain of a frame, the capture loop and its export, and the
/// one animation clock. What it renders comes from its client (`ISessionClient`): the
/// renderer, the scene builder and the frame hooks. A host drives it through this class:
///
///   - the window host `App`: creates the session with its window, attaches its swapchain
///     (`attachSwapchain()`), presents the session's scene output through its own display
///     stages, and is itself the client (its hooks are the interface);
///   - a headless host: `window == nullptr`, no SDL anywhere on the path; it creates the
///     session, initializes the renderer, loads a scene and either captures
///     (`captureOffscreen()`) or renders frames directly (`renderSceneReferred()`) and reads
///     them back (`saveExr()`).
///
/// What a capture's EXR or PNG needs lives here; what only a window shows (the swapchain,
/// the display tone mapper, the overlay, the present path) stays in the window host. This
/// header includes no SDL header.
class RenderSession {
  public:
    /// What the host knows and the session cannot.
    struct Desc {
        std::string appName = "harmonia"; ///< the Vulkan application name
        std::uint32_t appVersion = VK_MAKE_VERSION(1, 0, 0);
        bool enableValidation = true; ///< VK_LAYER_KHRONOS_validation (the family default)
        /// The window whose surface the context creates (a window host), or null: a headless
        /// context without surface. The device and its extension list are the same either way.
        SDL_Window* window = nullptr;
        bool memoryPriority = false; ///< VK_EXT_memory_priority + pageable device-local memory
        bool lowGpuPriority = false; ///< low global and per-queue GPU queue priority
        VkExtent2D extent{};         ///< of the HDR and denoised images
        /// The display-referred encoding the render target names (`RenderTarget::colorSpace`):
        /// a window host passes its swapchain's, a headless host the default.
        utils::OutputColorSpace outputColorSpace = utils::OutputColorSpace::eSDR;
        /// Directory of the pipeline-binary cache; empty means `<executable directory>/
        /// pipeline-cache`. HARMONIA_PIPELINE_BINARY_CACHE overrides it or disables the cache
        /// (`off`, `0`), as before.
        std::filesystem::path pipelineBinaryCacheDirectory{};
        /// Called with the session's start-up phases (`scene_load_begin`,
        /// `scene_geometry_loaded`, `renderer_scene_ready`). A window host logs them with its
        /// window age; a headless host needs none.
        std::function<void(std::string_view phase)> startupProgress;
    };

    /// The render-related settings the session reads. `AppConfig` extends this with the
    /// settings of a window; the session holds the object it was given, so the stage toggles
    /// a scene load applies are seen by the host through its own configuration.
    struct Config {
        struct StagePipeline {
            bool accumulation = true;
            bool denoiser = true;
            bool tonemapper = true;
        };
        struct DenoiserOptions {
            /// Startup-only backend selection. A-SVGF remains the safe default while
            /// NRD's production adapter and real renderer guides are unavailable.
            pipeline::DenoiserBackend backend = pipeline::DenoiserBackend::ASVGF;
            float strength = pipeline::kDenoiserStrength;
            std::uint32_t iterations = pipeline::kDenoiserIterations;
            bool useHistory = true;
            float historyBlend = pipeline::kDenoiserHistoryBlend;
            bool useGradient = true; ///< A-SVGF adaptive temporal filtering (gradient-driven)
            float gradientAlpha = pipeline::kDenoiserGradientAlpha;
        };

        std::filesystem::path assetsDir;  ///< canonical Aether asset collection
        std::filesystem::path outputFile; ///< non-empty: offscreen render (EXR + PNG), then exit
        /// Opt in to the shared denoiser for offline presentation outputs. The PNG and
        /// <stem>_denoised.exr share the denoised linear source; the primary EXR remains
        /// the raw scene-referred estimator result; --no-postfx wins over this.
        bool denoiseCapture = false;
        /// Light-path AOV (LIGHT_PATH_AOV_DESIGN.md): decompose each path's radiance into the
        /// Cycles-compatible buckets alongside the beauty and write them to `<stem>_aov.exr` on
        /// capture. Instrumentation only; the estimator is bit-identical when off.
        bool aov = false;
        /// Force off all post-processing stages (the shared denoiser/A-SVGF stage,
        /// the lens glare and renderer-side TAA) so the displayed image is the raw
        /// estimator result — the same identity --output enforces for offscreen
        /// capture, available in the interactive window.
        bool noPostfx = false;
        /// Number of scene-referred frames to render before saving in offscreen mode.
        /// For stochastic pipelines, increase this to improve convergence.
        std::uint32_t offscreenFrames = 4;
        /// ANI7 sequence render: >0 renders that many ANIMATION frames to disk instead of
        /// one accumulated capture - per output frame k the animation tick is pinned to k
        /// (t = k / animationFps; constant across the output frame's accumulation samples
        /// unless --shutter spreads them over the frame interval), accumulation restarts,
        /// and EXR+PNG are written as `<output-stem>_0000<ext>` ... `<output-stem>_<k><ext>`.
        /// 0 (default) = the classic single capture. Requires --output.
        std::uint32_t sequenceFrames = 0;
        /// ANI8 `--frame N`: animation START frame - animationFrameIndex() adds this
        /// offset, so sequence output frame k renders tick N + k, the interactive
        /// window starts at N and runs in real time, and a classic single capture
        /// 0 (default) = unchanged behavior.
        std::uint32_t animationStartFrame = 0;
        /// ANI7 timing extension: capture every N milliseconds of ANIMATION TIME
        /// (requires --sequence-frames). Output frame k then samples
        /// start + k * interval SECONDS instead of the integer tick grid, so
        /// sub-frame intervals (every 10 ms at 30 fps) and multi-frame intervals
        /// (every 1000 ms) are both expressible. 0 (default) = the tick grid
        /// (t = tick / fps), unchanged. The range is start + count * interval;
        /// count stays --sequence-frames.
        double captureIntervalMs = 0.0;
        /// Explicit capture start in SECONDS (>= 0); negative (default) = derive
        /// it from --frame / fps as before.
        double captureStartSeconds = -1.0;
        /// `--shutter`: how long the shutter is open for one output frame of a
        /// sequence capture, as a fraction of the frame interval (0.5 = a 180
        /// degree shutter). The frame's accumulation samples are spread over the
        /// open shutter and each renders at its own jittered time, so motion is
        /// integrated over the exposure instead of sampled at one instant. 0
        /// (default) = every sample renders the frame-start instant, as before.
        /// Requires --sequence-frames and --time-samples >= 2.
        float shutter = 0.0f;
        /// `--time-samples`: times per output frame the accumulation samples are
        /// distributed over when --shutter is set; each needs at least one
        /// accumulation sample (--offscreen-frames). 1 (default) = off.
        std::uint32_t timeSamples = 1;
        /// Optional post-tonemap display-referred overlay renderer: a scene load sets it
        /// when the scene names the `green_screen` post-tonemap renderer, or the host's flag
        /// does; the window host shows the overlay.
        bool displayOverlay = false;
        /// Config-driven stage toggles (scene/render preset overrides may update
        /// these when a scene is loaded).
        StagePipeline stages{};
        /// Shared denoiser controls for the scene-output stage.
        DenoiserOptions denoiser{};
        /// Lens glare (`--glare`): the share of the scattered light that the tone
        /// mapper adds to the frame before its curve. 0 = none. A presentation
        /// stage like the denoiser: `--no-postfx` turns it off, and the scene-referred
        /// EXR of a capture never contains it. A capture asked for it gets it in
        /// its PNG.
        float glare = 0.0F;
        /// `--glare-threshold`: the scene-linear luminance above which the frame's
        /// light is scattered. 1.0 is the frame's reference white.
        float glareThreshold = 1.0F;
        /// Enables replayable frame/sample RNG sequencing for stochastic stages.
        bool deterministicReplay = false;
        /// Base seed used by renderer RNG composition (pixel + frame/sample + bounce).
        std::uint32_t rngSeed = pipeline::kDefaultRngSeed;

        /// True when the current options request execution of the selected denoiser.
        /// Backend selection alone does not opt a raw capture into presentation
        /// denoising, and --no-postfx dominates every denoising request.
        [[nodiscard]] bool requestsDenoising() const noexcept {
            return stages.denoiser && !noPostfx && (outputFile.empty() || denoiseCapture);
        }
    };

    /// THE animation clock - the ONE source of animation time for EVERY consumer:
    /// scene stamping, deformation, TLAS refit and the scripted camera. One call derives
    /// the time AND its change key together, so a key/seconds pair can never disagree.
    struct AnimationClock {
        double seconds = 0.0;  ///< animation time this output frame renders at
        std::uint64_t key = 0; ///< monotonic change key for the guards
    };

    /// The step of a resize that could not be completed (`None`: none of them).
    enum class ResizeStep : std::uint8_t {
        None,
        HdrImage,      ///< the HDR image could not be recreated for the new extent
        DenoisedImage, ///< the denoised image could not
        StagePipeline, ///< a scene stage or the glare could not be rebuilt
        Renderer,      ///< the client's renderer could not rebuild its resources (onResize)
    };

    /// The animation time one accumulation sample of one output frame renders
    /// at in a sequence capture. Pure: the same arguments give the same result,
    /// so a capture is reproducible from --rng-seed.
    ///
    /// The output frame's own time comes from the capture mode:
    ///   * interval capture (--capture-every-ms, sequence mode only):
    ///     start + outputFrame * interval, start = --start-seconds else
    ///     --frame / fps - sub-frame and multi-frame sampling alike;
    ///   * otherwise the tick grid: (--frame + outputFrame) / fps.
    ///
    /// With a shutter (--shutter > 0 and at least two --time-samples) the
    /// frame's samples are spread over the open shutter: sample i falls in the
    /// i-th of timeSamples equal strata of [frame time, frame time + shutter x
    /// frame interval), at a jittered position inside its stratum. Stratified
    /// and jittered, so the exposure integral is unbiased for any motion and
    /// better distributed than white noise. The frame interval is the capture
    /// interval, or 1 / fps on the tick grid. The jitter depends on the RNG
    /// seed, the output frame index and the stratum: two captures with the
    /// same seed, in either renderer, integrate the same instants.
    ///
    /// `key` changes iff the sampled time changes (microsecond-quantized in
    /// interval and shutter mode, the tick index otherwise).
    [[nodiscard]] static AnimationClock sequenceSampleClock(const Config& config,
                                                            double fps,
                                                            std::uint32_t outputFrame,
                                                            std::uint32_t sample,
                                                            std::uint32_t accumulationCount = 0U) noexcept;

    /// The time sample that accumulation frame `frame` renders when `count` accumulation
    /// frames integrate `timeSamples` instants of an output frame. The frames of one instant
    /// run consecutively, so the scene is stamped with a new time once per instant and not
    /// once per accumulation frame: on a scene of 110,000 draw instances a tick costs the
    /// host about 100 ms (the stamp and the acceleration-structure update) and a frame with
    /// a moving scene four times a frame of a standing one, on every accumulation frame.
    /// Every instant keeps the number of accumulation frames it had while the strata
    /// alternated (`frame % timeSamples`): the remainder goes to the first strata, whose
    /// width in the exposure is proportionally larger. Without a shutter (`timeSamples`
    /// below 2) the index is the frame.
    [[nodiscard]] static std::uint32_t
    timeSampleOfFrame(std::uint32_t frame, std::uint32_t count, std::uint32_t timeSamples) noexcept;

    /// Brings the device up and creates the session's resources in the host's name. The
    /// host-thread cap is applied first (nothing is opened before it). Every failure is
    /// logged as before and returned as the VkResult of the failing step; the client's
    /// renderer is initialized by `initializeRenderer()`, not here.
    [[nodiscard]] static std::expected<RenderSession, VkResult>
    create(const Desc& desc, Config& config, ISessionClient& client);

    ~RenderSession();
    RenderSession(RenderSession&& other) noexcept;
    RenderSession& operator=(RenderSession&& other) noexcept;
    RenderSession(const RenderSession&) = delete;
    RenderSession& operator=(const RenderSession&) = delete;

    /// Ends the session: the device is brought to rest, then the session's resources go in
    /// reverse order of creation. A window host destroys its swapchain first (the surface
    /// is the context's). Idempotent.
    void shutdown() noexcept;

    /// Calls the client's `onInitialize()` once its renderer resources can exist: a window
    /// host does so after its swapchain, every host before the first `loadScene()`.
    [[nodiscard]] bool initializeRenderer();

    /// A window host, after it created or recreated its swapchain: the per-image half of the
    /// frame synchronization (one render-complete semaphore per swapchain image, the layout
    /// tracking). The device must be at rest. False when a semaphore could not be created.
    [[nodiscard]] bool attachSwapchain(std::uint32_t imageCount) noexcept;

    /// Brings the frame slots' command buffers back to their initial state: after the device
    /// rested and before any resource they reference is replaced (a window host: after its
    /// swapchain was recreated, before `resizeImages()`).
    void resetFrameSlots() noexcept;

    /// The display-referred encoding the render target names, after a swapchain negotiated
    /// another one (HDR10 <-> SDR).
    void setOutputColorSpace(utils::OutputColorSpace colorSpace) noexcept { m_outputColorSpace = colorSpace; }

    /// Recreates everything extent-dependent for @p extent: the images, then the pipeline
    /// (`resizeImages()` and `rebuildForExtent()`, in that order). A host that owns
    /// resources depending on its swapchain's format calls the two halves instead and
    /// recreates its own between them. A step that fails calls `stopRun()`: the run ends.
    [[nodiscard]] ResizeStep resize(VkExtent2D extent);

    /// The first half of a resize: the HDR and denoised images of @p extent. A step that
    /// fails calls `stopRun()`.
    [[nodiscard]] ResizeStep resizeImages(VkExtent2D extent);

    /// The second half: the extent epoch, the scene stages with the glare, then the client's
    /// renderer (`IRenderer::onResize`). A step that fails calls `stopRun()`.
    [[nodiscard]] ResizeStep rebuildForExtent(VkExtent2D extent);

    /// Loads the scene at the already resolved path @p resolved (full path): the guards, the
    /// working color space, the tonemapper, the IBL probe and the stage configuration, the
    /// client's `onSceneUnload()` and `onSceneLoaded()`, and the scene stages. Reusable at
    /// runtime for scene switching. False when the load is refused or fails.
    [[nodiscard]] bool loadScene(const std::filesystem::path& resolved);

    [[nodiscard]] const std::optional<scene::IblProbe>& iblProbe() const noexcept { return m_iblProbe; }

    /// Records one scene-referred frame: the client's renderer, the completion drain when
    /// the client provides an adapter, its post passes and the scene stages; submits it on
    /// the graphics queue, signals the frame timeline and advances the frame slot. Returns
    /// the timeline value signalled on completion.
    [[nodiscard]] std::expected<std::uint64_t, VkResult> renderSceneReferred();

    /// The frame slots and the timeline: read-only. The display path of a window host
    /// records into `displayCmd(slot)` of a slot and waits on `imageAvailable(slot)`.
    [[nodiscard]] const FrameSync& frameSync() const noexcept { return m_frameSync; }

    /// The next value of the frame timeline (the window host's display submission signals
    /// one; the render submission of a frame signals the value `renderSceneReferred()`
    /// returns).
    [[nodiscard]] std::uint64_t allocateTimelineValue() noexcept { return m_frameSync.nextSignalValue(); }

    /// Records that slot @p slot is in use until the timeline reaches @p value (the window
    /// host does so with the value of the display submission it just queued).
    void markSlotComplete(std::uint32_t slot, std::uint64_t value) noexcept {
        m_frameSync.markSlotComplete(slot, value);
    }

    /// The layout the window host left swapchain image @p imageIndex in (the next frame's
    /// barrier starts from it).
    void setSwapchainImageLayout(std::uint32_t imageIndex, VkImageLayout layout) noexcept {
        m_frameSync.setSwapchainLayout(imageIndex, layout);
    }

    /// Current scene-output source for presentation/capture (HDR fallback when
    /// denoiser stage is disabled or unavailable).
    [[nodiscard]] const core::Image& sceneOutputImage() const noexcept {
        return m_sceneOutputUsesDenoised ? m_denoisedImage : m_hdrImage;
    }

    /// The denoised image when the denoiser stage ran, else null: what a display stage
    /// reads in place of the HDR image (`PassContext::denoised`).
    [[nodiscard]] const core::Image* denoisedOutput() const noexcept {
        return m_sceneOutputUsesDenoised ? &m_denoisedImage : nullptr;
    }

    [[nodiscard]] VkPipelineStageFlags2 sceneOutputStageMask() const noexcept {
        return m_sceneOutputUsesDenoised ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT
                                         : m_client->renderer().outputStageMask();
    }

    [[nodiscard]] VkAccessFlags2 sceneOutputAccessMask() const noexcept {
        return m_sceneOutputUsesDenoised ? VK_ACCESS_2_SHADER_WRITE_BIT : m_client->renderer().outputAccessMask();
    }

    /// A3(b): returns the A-SVGF gradient/variance image view from the shared denoiser pass,
    /// or VK_NULL_HANDLE when the denoiser is disabled or gradient tracking is off.
    /// Renderers can pass this to their GI pass for per-pixel adaptive firefly clamping.
    [[nodiscard]] VkImageView denoiserGradientImageView() const noexcept;

    /// Reset token of the accumulation: constant while a capture or an interactive
    /// accumulation converges, changed by a scene, an extent, a stage configuration or the
    /// view (`resetAccumulation()`), and by the frame when nothing accumulates.
    [[nodiscard]] std::uint64_t accumulationResetToken() const noexcept;

    /// Reset token for the A-SVGF temporal denoiser. Changes only on scene/resize/config
    /// changes — NOT on camera movement — so the denoiser can reproject history via motion
    /// vectors across camera motion (A-SVGF / SVGF design). The accumulation uses the
    /// separate accumulationResetToken which does change on camera movement.
    [[nodiscard]] std::uint64_t denoiserResetToken() const noexcept;

    [[nodiscard]] std::uint32_t frameIndex() const noexcept { return m_frameIndex; }

    /// ANI7: the logical ANIMATION tick index the renderer's per-frame animation
    /// update (setAnimationTime = index / animationFps) must use. Sequence render
    /// (--sequence-frames) pins it to the OUTPUT frame index so every accumulation
    /// sample of output frame k renders the same scene state; otherwise it is the
    /// raw per-render-frame index (ANI2's deterministic tick, unchanged).
    /// ANI8 `--frame N`: the whole clock is offset by config.animationStartFrame,
    /// so output frame k renders tick N + k (movie frame generation) and the
    /// interactive window starts at N.
    [[nodiscard]] std::uint32_t animationFrameIndex() const noexcept {
        return m_config->animationStartFrame + (m_sequenceActive ? m_sequenceFrame : m_frameIndex);
    }

    /// The clock for the sample being rendered. Outside a sequence capture it
    /// is the raw per-render-frame tick (deterministic; interactive use).
    [[nodiscard]] AnimationClock animationClock(double fps) const noexcept {
        if (m_sequenceActive) {
            return sequenceSampleClock(
                *m_config, fps, m_sequenceFrame, m_sequenceSample, m_client->offscreenFrameCount());
        }
        const double safeFps = fps > 0.0 ? fps : 30.0;
        return AnimationClock{.seconds = static_cast<double>(animationFrameIndex()) / safeFps,
                              .key = animationFrameIndex()};
    }

    /// True while a sequence capture renders. The capture restarts
    /// accumulation once per output frame and owns that restart, so a renderer
    /// must not restart it again inside one: with a shutter the animation time
    /// and the camera change once per time-sample stratum (not per accumulation
    /// frame, see timeSampleOfFrame), and all of those samples accumulate into
    /// the one exposure.
    [[nodiscard]] bool sequenceCaptureActive() const noexcept { return m_sequenceActive; }

    /// Enable progressive accumulation in the interactive (windowed) path so a
    /// stationary view converges instead of showing each raw, per-frame
    /// stochastic sample (camera jitter, env/shadow sampling, GI). The renderer
    /// must call resetAccumulation() whenever the view changes (camera move,
    /// exposure change, ...) so accumulation restarts. Off by default; the
    /// offscreen capture path always accumulates regardless of this flag.
    void setInteractiveAccumulation(bool enabled) noexcept { m_interactiveAccumulation = enabled; }

    /// Restart progressive accumulation from the next frame (drop the converged
    /// history). Call when the camera moves or any view-affecting parameter
    /// changes. No-op cost when interactive accumulation is disabled.
    void resetAccumulation() noexcept { ++m_accumViewEpoch; }

    /// The epochs a reset token is built from: bumped by a scene load, a resize and a stage
    /// rebuild.
    [[nodiscard]] std::uint64_t sceneEpoch() const noexcept { return m_sceneEpoch; }
    [[nodiscard]] std::uint64_t extentEpoch() const noexcept { return m_extentEpoch; }
    [[nodiscard]] std::uint64_t stageEpoch() const noexcept { return m_stageEpoch; }

    /// The capture of `--output` (today's renderOffscreen): the capture loop of the
    /// client's `offscreenFrameCount()` accumulation frames per output frame, the guards
    /// and the throttle, and the EXR + PNG export. Returns the process exit code.
    [[nodiscard]] int captureOffscreen();

    /// Save the current HDR image as a scene-referred EXR (untonemapped,
    /// chromaticities-tagged). The matching tonemapped PNG is written by the
    /// capture only.
    bool saveExr(const std::filesystem::path& path);

    /// The interactive loop of a window host begins: `running()` stays true until
    /// `requestStop()` or `stopRun()`.
    void startRun() noexcept { m_running = true; }

    /// Stop the interactive loop after the current frame (a quit request: exit code 0).
    void requestStop() noexcept { m_running = false; }

    /// A failure after which no consistent state is left to continue from (a resize that
    /// could not be completed, a presentation error, a refused budget): the loop ends and
    /// the process exits with code 1.
    void stopRun() noexcept {
        m_failed = true;
        m_running = false;
    }

    [[nodiscard]] bool running() const noexcept { return m_running; }

    /// True once `stopRun()` was called: the host exits with code 1.
    [[nodiscard]] bool failed() const noexcept { return m_failed; }

    /// The device-memory budget guard where HARMONIA_BUDGET_GUARD_SCOPE=always places it:
    /// the scene load (inside `loadScene()`) and every 30 frames of the interactive window
    /// (the window host's call). False when the guard refused - the device is quiesced and
    /// the run stops with exit code 1.
    [[nodiscard]] bool enforceBudgetGuard(std::string_view phase);

    /// The foreign-pressure warning of the device-local heaps (`memory pressure:`): one
    /// line per pressure level for the rest of the run.
    void warnForeignPressure(std::string_view when);

    [[nodiscard]] vulkan_init::Context& context() noexcept;
    [[nodiscard]] const DeviceContext& deviceContext() const noexcept;
    [[nodiscard]] const core::CommandPool& commandPool() const noexcept { return m_commandPool; }
    [[nodiscard]] renderer::Descriptors& descriptors() noexcept { return m_descriptors; }
    [[nodiscard]] core::Image& hdrImage() noexcept { return m_hdrImage; }
    [[nodiscard]] utils::ColorSpace::WorkingColorSpace workingColorSpace() const noexcept {
        return m_workingColorSpace;
    }
    /// The scene's tone-mapper operator (the value the tone mappers select), set by the load.
    [[nodiscard]] std::uint32_t tonemapper() const noexcept { return m_tonemapper; }
    /// The lens glare of the scene output, or null: created with the scene stages when the
    /// tonemapper stage is on and `--glare` is above zero. A capture's PNG records it; a
    /// window host's tone-map stage adds it.
    [[nodiscard]] pipeline::GlarePass* glarePass() const noexcept { return m_glarePass.get(); }
    [[nodiscard]] const Config& config() const noexcept { return *m_config; }

  private:
    /// Only create() makes a session.
    RenderSession();
    /// VK_SUCCESS, or the creation error of the HDR image (logged).
    [[nodiscard]] VkResult createHdrImage();
    [[nodiscard]] bool createDenoisedImage();
    /// The scene stages for the current stage configuration and extent: accumulation,
    /// the denoiser, the lens glare. False (with a precise diagnostic) on a stage that
    /// was requested and cannot be built - the run ends.
    [[nodiscard]] bool rebuildStagePipeline();
    /// Applies the scene's stage toggles on top of the defaults; enforces the two-tier
    /// output contract (no denoiser for --output / --no-postfx). Returns false on a
    /// contract violation - the scene load is aborted.
    [[nodiscard]] bool applySceneStageConfig(const scene::SceneLoader::SceneConfig& sceneConfig);
    /// The host-commit guard before a scene load (HARMONIA_HOST_BUDGET_MIB,
    /// HARMONIA_HOST_COMMIT_FLOOR_MIB, HARMONIA_FAIL_OVER_HOST_BUDGET). False when the
    /// load is refused.
    [[nodiscard]] bool enforceHostBudget();
    void logGpuClockCalibration() noexcept;
    void logGpuMemoryBudget() noexcept;
    /// ANI7: write the EXR + tone-mapped PNG pair for one captured output frame to
    /// @p outputFile (the classic single-capture path passes config().outputFile;
    /// sequence render passes the per-frame path).
    bool saveOffscreenOutputs(const std::filesystem::path& outputFile);
    void progress(std::string_view phase) const {
        if (m_progress) {
            m_progress(phase);
        }
    }

    // Field order is destruction order in reverse. The cache precedes the context so
    // that it outlives the DeviceContext whose non-owning pointer the pipeline-creation
    // sites dispatch through; it is held on the heap because that pointer must survive
    // the session's own moves (the context already lives on the heap for the same reason).
    std::unique_ptr<core::PipelineBinaryCache> m_pipelineBinaryCache;
    std::unique_ptr<vulkan_init::Context> m_context;
    core::CommandPool m_commandPool{};
    renderer::Descriptors m_descriptors{};
    core::Image m_hdrImage{};
    core::Image m_denoisedImage{};
    FrameSync m_frameSync;
    OffscreenCapture m_offscreen; // capture-only: SDR capture (presentation::ToneMapper + 8-bit image)
    std::vector<std::unique_ptr<pipeline::IRenderPass>> m_sceneStages;
    std::unique_ptr<pipeline::GlarePass> m_glarePass;
    std::optional<scene::IblProbe> m_iblProbe;

    Config* m_config = nullptr;
    ISessionClient* m_client = nullptr;
    std::function<void(std::string_view phase)> m_progress;
    Config::StagePipeline m_defaultStages{};
    VkExtent2D m_extent{};
    utils::OutputColorSpace m_outputColorSpace = utils::OutputColorSpace::eSDR;

    utils::ColorSpace::WorkingColorSpace m_workingColorSpace = utils::ColorSpace::WorkingColorSpace::LinRec2020;
    std::uint32_t m_tonemapper = 0;

    std::uint64_t m_sceneEpoch = 1;
    std::uint64_t m_extentEpoch = 1;
    std::uint64_t m_stageEpoch = 1;
    std::uint64_t m_accumViewEpoch = 0;
    std::array<std::uint64_t, FrameSync::kFrameSlots> m_slotSubmittedNs{};

    std::uint32_t m_frameIndex = 0;
    /// ANI7 sequence render state (set by captureOffscreen, read by
    /// animationFrameIndex): the current OUTPUT frame + active flag.
    std::uint32_t m_sequenceFrame = 0;
    /// Accumulation sample of the output frame being rendered (0..count-1);
    /// with a shutter it selects the sample's time inside the frame.
    std::uint32_t m_sequenceSample = 0;

    /// The foreign-pressure levels already reported (one warning per level).
    core::ForeignPressureTracker m_foreignPressure;
    bool m_frameTimingLog = false;
    bool m_interactiveAccumulation = false;
    bool m_sequenceActive = false;
    bool m_sceneOutputUsesDenoised = false;
    bool m_running = false;
    bool m_failed = false;
};

} // namespace harmonia::app

#endif // HARMONIA_APP_RENDERSESSION_HPP
