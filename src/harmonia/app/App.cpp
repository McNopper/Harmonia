#include "harmonia/app/App.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <thread>
#include <utility>

#include "harmonia/app/AppDetail.hpp"
#include "harmonia/app/StageList.hpp"
#include "harmonia/core/Env.hpp"
#include "harmonia/core/FrameThrottle.hpp"
#include "harmonia/core/HostThreads.hpp"
#include "harmonia/core/Logger.hpp"
#include "harmonia/core/ProcessPriority.hpp"

namespace harmonia::app {

namespace {

class ToneMapStagePass final : public pipeline::IRenderPass {
  public:
    /// glare is the stage recorded before this one, or null for no glare.
    ToneMapStagePass(const presentation::ToneMapper* toneMapper, const pipeline::GlarePass* glare, float glareStrength)
        : m_toneMapper(toneMapper), m_glare(glare), m_glareStrength(glareStrength) {}

    void record(const pipeline::PassContext& ctx) noexcept override;
    void onResize(VkExtent2D /*extent*/) noexcept override {}
    [[nodiscard]] const char* name() const noexcept override { return "ToneMapStagePass"; }

  private:
    const presentation::ToneMapper* m_toneMapper = nullptr;
    const pipeline::GlarePass* m_glare = nullptr;
    float m_glareStrength = 0.0F;
};

void ToneMapStagePass::record(const pipeline::PassContext& ctx) noexcept {
    if (m_toneMapper == nullptr || !m_toneMapper->isValid() || ctx.swapchainView == VK_NULL_HANDLE) {
        return;
    }
    const core::Image* input = ctx.denoised != nullptr ? ctx.denoised : ctx.hdrBuffer;
    if (input == nullptr) {
        return;
    }
    presentation::ToneMapper::GlareInput glare;
    if (m_glare != nullptr && m_glare->isValid()) {
        glare = {.view = m_glare->glareView(), .strength = m_glareStrength};
    }
    m_toneMapper->record(ctx.cmd,
                         input->view(),
                         ctx.swapchainView,
                         ctx.extent,
                         ctx.colorSpace,
                         ctx.tonemapper,
                         ctx.workingColorSpace,
                         glare);
}

} // namespace

App::~App() {
    shutdown();
}

int App::run(Config&& config) {
    m_config = std::move(config);

    // Stage 1 exposes the shared selection, but deliberately has no NRD
    // production adapter. Reject an active request before SDL/Vulkan bootstrap;
    // raw-only capture and --no-postfx never request NRD execution.
    if (m_config.requestsDenoising() && m_config.denoiser.backend == pipeline::DenoiserBackend::NRD) {
        core::Logger::error("NRD denoiser backend requested, but no production NRD adapter is available; "
                            "refusing to render or export a substituted A-SVGF/raw/OIDN result");
        return 1;
    }

    if (!bootstrap()) {
        return 1;
    }
    logStartupProgress("bootstrap_complete");
    if (!m_session->initializeRenderer()) {
        core::Logger::error("Renderer initialization failed");
        return 1;
    }
    logStartupProgress("renderer_initialized");
    core::Logger::info("Renderer: {}", renderer().name());

    if (!loadScene(m_config.sceneFile)) {
        return 1;
    }
    logStartupProgress("scene_ready");

    if (!m_config.outputFile.empty()) {
        return m_session->captureOffscreen();
    }

    m_session->startRun();
    const core::MachineProfile& profile = core::machineProfile();
    if (!profile.backgroundCpuClass) {
        return mainLoop();
    }
    // The shared machine profile: the interactive window runs like a capture on a machine
    // other people and agents work on - at the below-normal CPU class, and at the
    // below-normal WDDM GPU class when the low GPU priority is on - until the loop ends.
    core::ScopedBackgroundPriority backgroundCpu;
    core::ScopedGpuProcessPriority backgroundGpu(profile.lowGpuPriority);
    core::Logger::info("Machine profile 'shared': the interactive window runs at the below-normal CPU class "
                       "(lowered={}) and WDDM GPU class (lowered={})",
                       backgroundCpu.dropped(),
                       backgroundGpu.lowered());
    return mainLoop();
}

bool App::bootstrap() {
    // R6, the CPU headroom cap: once, before any image is opened (the session applies it to
    // OpenImageIO before its context exists). HARMONIA_CPU_THREADS (the shared machine
    // profile resolves the same value; an explicit number wins) caps OpenImageIO's worker
    // threads, which otherwise fan out over every logical CPU. The cap changes no decoded
    // pixel (scene/Texture.cpp).
    const unsigned hostThreads = core::hostThreads();
    const core::MachineProfile& profile = core::machineProfile();
    if (profile.profile != core::GpuThrottleProfile::Off) {
        core::Logger::info("{}", core::describeMachineProfile(profile));
    }
    core::Logger::info("Host threads: {} ({} logical CPUs; HARMONIA_CPU_THREADS, default min(logical CPUs / 2, {}))",
                       hostThreads,
                       std::thread::hardware_concurrency(),
                       core::kHostThreadsCap);

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        core::Logger::error("SDL_Init failed: {}", SDL_GetError());
        return false;
    }

    const bool offscreen = !m_config.outputFile.empty();
    m_window =
        SDL_CreateWindow(m_config.title.c_str(),
                         static_cast<int>(m_config.width),
                         static_cast<int>(m_config.height),
                         SDL_WINDOW_VULKAN | SDL_WINDOW_HIGH_PIXEL_DENSITY |
                             (m_config.resizable ? SDL_WINDOW_RESIZABLE : 0U) | (offscreen ? SDL_WINDOW_HIDDEN : 0U));
    if (m_window == nullptr) {
        core::Logger::error("SDL_CreateWindow failed: {}", SDL_GetError());
        return false;
    }
    m_windowCreatedNs = SDL_GetTicksNS();
    logStartupProgress("window_created");

    const bool memoryPriority = core::getEnvString("HARMONIA_MEMORY_PRIORITY") == std::optional<std::string>{"1"};
    // The low GPU priority of the machine profile: HARMONIA_GPU_LOW_PRIORITY=0|1 wins over
    // HARMONIA_GPU_THROTTLE_PROFILE (core::machineProfile resolves both). One value drives
    // the queue priorities here and the WDDM class of a capture, so `0` turns both off.
    const bool lowGpuPriority = profile.lowGpuPriority;

    // The session: the engine's frame orchestration, with this host as its client. It
    // brings the device up (the surface is the window's), the command pool, the
    // descriptors, the pipeline-binary cache, the HDR and denoised images and the frame
    // slots; the swapchain and the display tone mapper below are the window's own.
    RenderSession::Desc desc;
    desc.appName = m_config.title;
    desc.appVersion = VK_MAKE_VERSION(1, 0, 0);
    desc.enableValidation = m_config.validation;
    desc.window = m_window;
    desc.memoryPriority = memoryPriority;
    desc.lowGpuPriority = lowGpuPriority;
    desc.extent = windowPixelExtent(m_window);
    desc.startupProgress = [this](std::string_view phase) { logStartupProgress(phase); };
    auto session = RenderSession::create(desc, m_config, *this);
    if (!session) {
        return false;
    }
    m_session.emplace(std::move(*session));

    m_presentTimingLog = core::getEnvString("HARMONIA_PRESENT_TIMING") == std::optional<std::string>{"1"};
    if (m_presentTimingLog && m_session->deviceContext().presentTimingSupported) {
        core::Logger::info("Present timing telemetry enabled (HARMONIA_PRESENT_TIMING=1)");
    }

    auto swapchain =
        presentation::Swapchain::create(m_session->deviceContext(), m_session->context().surface(), desc.extent);
    if (!swapchain) {
        core::Logger::error("presentation::Swapchain creation failed: VkResult {}",
                            static_cast<int>(swapchain.error()));
        return false;
    }
    m_swapchain = std::move(*swapchain);

    // The images follow the swapchain: the surface may give the window another extent.
    if (m_swapchain.extent().width != desc.extent.width || m_swapchain.extent().height != desc.extent.height) {
        if (m_session->resizeImages(m_swapchain.extent()) != RenderSession::ResizeStep::None) {
            return false;
        }
    }
    if (!m_session->attachSwapchain(m_swapchain.imageCount())) {
        return false;
    }
    m_session->setOutputColorSpace(m_swapchain.outputColorSpace());

    if (!createToneMapper()) {
        return false;
    }
    if (!m_session->hdrImage().isValid()) {
        return false;
    }

    return true;
}

double App::windowAgeMilliseconds() const noexcept {
    if (m_windowCreatedNs == 0U) {
        return 0.0;
    }
    return static_cast<double>(SDL_GetTicksNS() - m_windowCreatedNs) / 1.0e6;
}

void App::logStartupProgress(std::string_view phase) const noexcept {
    core::Logger::info("startup: {} window_age_ms={:.3f}", phase, windowAgeMilliseconds());
}

bool App::createToneMapper() {
    if (!m_config.stages.tonemapper) {
        m_toneMapper = {};
        return true;
    }

    const std::filesystem::path shaderDir = HARMONIA_SHADER_DIR;
    auto toneMapper = presentation::ToneMapper::create(
        m_session->deviceContext(), m_swapchain.format(), shaderDir / "tonemap_vert.spv", shaderDir / "tonemap.spv");
    if (!toneMapper) {
        core::Logger::warn("Tone mapper creation failed: VkResult {} — disabling tonemapper stage",
                           static_cast<int>(toneMapper.error()));
        m_toneMapper = {};
        return true;
    }
    m_toneMapper = std::move(*toneMapper);
    return true;
}

void App::rebuildDisplayStages() noexcept {
    m_displayStages.clear();
    if (m_config.stages.tonemapper && m_toneMapper.isValid()) {
        // The glare is recorded right before the tone mapper, which adds it.
        m_displayStages.push_back(
            std::make_unique<ToneMapStagePass>(&m_toneMapper, m_session->glarePass(), m_config.glare));
    } else if (m_config.stages.tonemapper) {
        core::Logger::warn("Tonemapper stage enabled but unavailable; display tonemapping disabled");
    }
    for (const auto& pass : m_displayStages) {
        pass->onResize(m_swapchain.extent());
    }
    core::Logger::info("Display stages: {}", stageList(m_displayStages));
}

std::filesystem::path App::resolveScenePath(const std::filesystem::path& sceneFile) const {
    return CliParser::resolveScenePath(m_config, sceneFile);
}

bool App::loadScene(const std::filesystem::path& sceneFile) {
    const std::filesystem::path resolved = resolveScenePath(sceneFile);
    // The session rebuilds its stages, the lens glare with them; the display stage list
    // adds that glare, so it goes before the load and comes back after the display tone
    // mapper was recreated for the scene's stage toggles.
    m_displayStages.clear();
    if (!m_session->loadScene(resolved)) {
        return false;
    }
    if (!createToneMapper()) {
        return false;
    }
    rebuildDisplayStages();
    return true;
}

void App::shutdown() noexcept {
    // The window's resources first: the display stages, the display tone mapper and the
    // swapchain (the surface belongs to the session's context) go while the device is at
    // rest; the session then ends itself the same way.
    if (m_session && m_session->deviceContext().device != VK_NULL_HANDLE) {
        static_cast<void>(core::waitDeviceQuiescent(m_session->deviceContext().device));
    }
    m_displayStages.clear();
    m_toneMapper = {};
    m_swapchain = {};
    if (m_session) {
        m_session->shutdown();
        m_session.reset();
    }

    if (m_window != nullptr) {
        SDL_DestroyWindow(m_window);
        m_window = nullptr;
        SDL_Quit();
    }
}

} // namespace harmonia::app
