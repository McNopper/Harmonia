#include "harmonia/app/App.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <limits>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "harmonia/app/AppDetail.hpp"
#include "harmonia/core/Barrier.hpp"
#include "harmonia/core/Env.hpp"
#include "harmonia/core/FrameThrottle.hpp"
#include "harmonia/core/HostMemoryBudget.hpp"
#include "harmonia/core/Logger.hpp"
#include "harmonia/core/OneShot.hpp"
#include "harmonia/core/ProcessPriority.hpp"
#include "harmonia/pipeline/AccumulationPass.hpp"
#include "harmonia/pipeline/PassContext.hpp"
#include "harmonia/pipeline/SceneOutputCopyPass.hpp"
#include "harmonia/presentation/ImageCapture.hpp"
#include "harmonia/utils/ColorSpace.hpp"

namespace harmonia::app {

constexpr std::uint64_t kHashSeed = 1469598103934665603ULL;
constexpr std::uint64_t kHashPrime = 1099511628211ULL;

void hashCombineU64(std::uint64_t& hash, std::uint64_t value) noexcept {
    hash ^= value;
    hash *= kHashPrime;
}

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

[[nodiscard]] std::string stageList(const std::vector<std::unique_ptr<pipeline::IRenderPass>>& stages) {
    if (stages.empty()) {
        return "none";
    }
    std::ostringstream out;
    for (std::size_t i = 0; i < stages.size(); ++i) {
        if (i > 0) {
            out << " -> ";
        }
        out << stages[i]->name();
    }
    return out.str();
}

App::~App() {
    shutdown();
}

int App::run(Config&& config) {
    m_stagePipelineFailed = false;
    m_config = std::move(config);
    m_defaultStages = m_config.stages;
    m_frameTimingLog = core::getEnvString("HARMONIA_FRAME_TIMING") == std::optional<std::string>{"1"};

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
    if (!onInitialize()) {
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
        return renderOffscreen();
    }

    m_running = true;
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
    // R6, the CPU headroom cap: once, before any image is opened. HARMONIA_CPU_THREADS (the
    // shared machine profile resolves the same value; an explicit number wins) caps
    // OpenImageIO's worker threads, which otherwise fan out over every logical CPU. The cap
    // changes no decoded pixel (scene/Texture.cpp).
    const unsigned hostThreads = core::hostThreads();
    scene::configureImageIoThreads(hostThreads);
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
    auto context = vulkan_init::Context::create(vulkan_init::Context::Config{
        .appName = m_config.title,
        .appVersion = VK_MAKE_VERSION(1, 0, 0),
        .enableValidation = m_config.validation,
        .window = m_window,
        .memoryPriority = memoryPriority,
        .lowGpuPriority = lowGpuPriority,
    });
    if (!context) {
        core::Logger::error("vulkan_init::Context creation failed: VkResult {}", static_cast<int>(context.error()));
        return false;
    }
    m_context = std::move(*context);
    if (lowGpuPriority) {
        core::Logger::info("Courteous GPU priority requested: global_queue_priority_low_active={}",
                           m_context.deviceContext().lowQueueGlobalPriority);
    }
    logGpuClockCalibration();
    logGpuMemoryBudget();
    warnForeignPressure("at startup");
    m_presentTimingLog = core::getEnvString("HARMONIA_PRESENT_TIMING") == std::optional<std::string>{"1"};
    if (m_presentTimingLog && m_context.deviceContext().presentTimingSupported) {
        core::Logger::info("Present timing telemetry enabled (HARMONIA_PRESENT_TIMING=1)");
    }

    // VK5: explicit pipeline-binary cache — DEFAULT ON at <exe-dir>/pipeline-cache
    // (deterministic across launch CWDs; per-renderer separation for free since each
    // renderer's executable lives in its own directory). HARMONIA_PIPELINE_BINARY_CACHE
    // overrides the directory; "off"/"0" disables the cache entirely.
    std::filesystem::path cacheDirectory = core::executableDirectory() / "pipeline-cache";
    bool cacheEnabled = true;
    if (const auto overrideDir = core::getEnvString("HARMONIA_PIPELINE_BINARY_CACHE");
        overrideDir.has_value() && (*overrideDir == "off" || *overrideDir == "0")) {
        cacheEnabled = false;
    } else if (overrideDir.has_value() && !overrideDir->empty()) {
        cacheDirectory = *overrideDir;
    }
    if (cacheEnabled) {
        auto cache = core::PipelineBinaryCache::create(m_context.deviceContext(), cacheDirectory);
        if (cache.has_value()) {
            m_pipelineBinaryCache.emplace(std::move(*cache));
            m_context.deviceContext().pipelineBinaryCache = &*m_pipelineBinaryCache;
            core::Logger::info("Pipeline binary cache enabled at '{}'", cacheDirectory.string());
        } else {
            core::Logger::error("Pipeline binary cache creation failed: {}", cache.error());
        }
    } else {
        core::Logger::info("Pipeline binary cache disabled (HARMONIA_PIPELINE_BINARY_CACHE=off)");
    }

    auto pool = core::CommandPool::create(m_context.deviceContext(), m_context.physicalDeviceInfo().graphicsFamily);
    if (!pool) {
        core::Logger::error("core::CommandPool creation failed: VkResult {}", static_cast<int>(pool.error()));
        return false;
    }
    m_commandPool = std::move(*pool);

    auto swapchain =
        presentation::Swapchain::create(m_context.deviceContext(), m_context.surface(), windowPixelExtent(m_window));
    if (!swapchain) {
        core::Logger::error("presentation::Swapchain creation failed: VkResult {}",
                            static_cast<int>(swapchain.error()));
        return false;
    }
    m_swapchain = std::move(*swapchain);

    auto descriptors = renderer::Descriptors::create(m_context.deviceContext());
    if (!descriptors) {
        core::Logger::error("Descriptor creation failed: VkResult {}", static_cast<int>(descriptors.error()));
        return false;
    }
    m_descriptors = std::move(*descriptors);

    if (!createHdrImage() || !createDenoisedImage() || !createToneMapper()) {
        return false;
    }
    // Scene stages are created only after applying the scene's overrides in
    // loadScene. An ultimately disabled accumulation stage must not be required.
    if (!m_hdrImage.isValid()) {
        return false;
    }

    if (!m_frameSync.create(m_context.deviceContext(), m_commandPool, m_swapchain.imageCount())) {
        return false;
    }

    return true;
}

void App::logGpuClockCalibration() noexcept {
    const auto& ctx = m_context.deviceContext();
    if (!ctx.calibratedTimestampsSupported) {
        return;
    }

    // VK_KHR_calibrated_timestamps: correlate the GPU timestamp clock with a host clock.
    std::uint32_t domainCount = 0;
    if (vkGetPhysicalDeviceCalibrateableTimeDomainsKHR(ctx.physicalDevice, &domainCount, nullptr) != VK_SUCCESS ||
        domainCount == 0U) {
        return;
    }
    std::vector<VkTimeDomainEXT> domains(domainCount);
    if (vkGetPhysicalDeviceCalibrateableTimeDomainsKHR(ctx.physicalDevice, &domainCount, domains.data()) !=
        VK_SUCCESS) {
        return;
    }

    VkTimeDomainEXT hostDomain = VK_TIME_DOMAIN_DEVICE_EXT;
    for (const VkTimeDomainEXT d : domains) {
        if (d == VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_EXT || d == VK_TIME_DOMAIN_CLOCK_MONOTONIC_EXT) {
            hostDomain = d;
            break;
        }
    }
    if (hostDomain == VK_TIME_DOMAIN_DEVICE_EXT) {
        return; // no usable host clock domain advertised
    }

    const std::array<VkCalibratedTimestampInfoEXT, 2> infos{{
        {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT, nullptr, VK_TIME_DOMAIN_DEVICE_EXT},
        {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT, nullptr, hostDomain},
    }};
    std::array<std::uint64_t, 2> timestamps{0, 0};
    std::uint64_t maxDeviation = 0;
    if (vkGetCalibratedTimestampsKHR(
            ctx.device, static_cast<std::uint32_t>(infos.size()), infos.data(), timestamps.data(), &maxDeviation) !=
        VK_SUCCESS) {
        return;
    }

    const double periodNs = m_context.physicalDeviceInfo().properties.properties.limits.timestampPeriod;
    core::Logger::info("Calibrated GPU clock: {:.4f} ns/tick, GPU<->host max deviation {} ns", periodNs, maxDeviation);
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

void App::logGpuMemoryBudget() noexcept {
    // VK21 (VK_EXT_memory_budget): per-heap VRAM budget vs current usage at startup —
    // the grounding for the offscreen-capture guard in renderOffscreen().
    const auto& ctx = m_context.deviceContext();
    if (!ctx.memoryBudgetSupported) {
        return;
    }
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budgetProps{};
    budgetProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
    VkPhysicalDeviceMemoryProperties2 memProps2{};
    memProps2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
    memProps2.pNext = &budgetProps;
    vkGetPhysicalDeviceMemoryProperties2(ctx.physicalDevice, &memProps2);
    constexpr std::uint64_t kMiB = 1024ULL * 1024ULL;
    for (std::uint32_t heap = 0; heap < memProps2.memoryProperties.memoryHeapCount; ++heap) {
        const VkMemoryHeap& heapProps = memProps2.memoryProperties.memoryHeaps[heap];
        const std::uint64_t budgetMiB = budgetProps.heapBudget[heap] / kMiB;
        const std::uint64_t usageMiB = budgetProps.heapUsage[heap] / kMiB;
        const auto percentage =
            budgetMiB > 0U ? static_cast<double>(usageMiB) * 100.0 / static_cast<double>(budgetMiB) : 0.0;
        core::Logger::info("GPU memory heap {}: {} — budget {} MiB, used {} MiB ({:.0f}%)",
                           heap,
                           (heapProps.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0U ? "device-local" : "host",
                           budgetMiB,
                           usageMiB,
                           percentage);
    }
}

void App::warnForeignPressure(std::string_view when) {
    const auto pressure = core::queryForeignPressure(deviceContext());
    if (pressure.has_value() && m_foreignPressure.observe(pressure->level)) {
        core::logForeignPressure(*pressure, when);
    }
}

bool App::enforceBudgetGuard(std::string_view phase) {
    if (core::budgetGuardScope() != core::BudgetGuardScope::Always) {
        return true;
    }
    const core::BudgetCheck check = core::checkDeviceBudget(deviceContext(), core::budgetGuardPolicy());
    if (check.verdict != core::BudgetVerdict::Refuse) {
        return true;
    }
    core::logBudgetRefusal(phase, check, core::budgetGuardPolicy());
    static_cast<void>(core::waitDeviceQuiescent(deviceContext().device));
    stopRun();
    return false;
}

bool App::enforceHostBudget() {
    const core::HostCommit commit = core::queryHostCommit();
    const core::HostBudgetPolicy& policy = core::hostBudgetPolicy();
    const double availableMiB = static_cast<double>(commit.availableBytes) / core::env_bounds::kBytesPerMiBF;
    const double limitMiB = static_cast<double>(commit.limitBytes) / core::env_bounds::kBytesPerMiBF;
    const double budgetMiB = static_cast<double>(policy.budgetBytes) / core::env_bounds::kBytesPerMiBF;
    const double floorMiB = static_cast<double>(policy.floorBytes) / core::env_bounds::kBytesPerMiBF;
    switch (core::evaluateHostBudget(commit, policy)) {
    case core::HostBudgetVerdict::Ok:
        return true;
    case core::HostBudgetVerdict::Warn:
        // The `memory pressure:` prefix marks a machine advisory (like the device-memory
        // one), so a gate can tell it from a warning about the render itself.
        core::Logger::warn("memory pressure: host commit before the scene load - {:.0f} MiB available of {:.0f} MiB, "
                           "under the {:.0f} MiB a large scene load expects (floor {:.0f} MiB); the load continues, "
                           "set HARMONIA_FAIL_OVER_HOST_BUDGET=1 to refuse it",
                           availableMiB,
                           limitMiB,
                           budgetMiB,
                           floorMiB);
        return true;
    case core::HostBudgetVerdict::Refuse:
        core::Logger::error(
            "Host commit before the scene load: {:.0f} MiB available of {:.0f} MiB, {} - refusing the "
            "scene load before an allocation can fail (HARMONIA_HOST_BUDGET_MIB, "
            "HARMONIA_HOST_COMMIT_FLOOR_MIB)",
            availableMiB,
            limitMiB,
            core::hostCommitUnderFloor(commit, policy)
                ? std::format("under the floor of {:.0f} MiB", floorMiB)
                : std::format("under the budget of {:.0f} MiB (HARMONIA_FAIL_OVER_HOST_BUDGET=1)", budgetMiB));
        stopRun();
        return false;
    }
    return true;
}

bool App::createHdrImage() {
    // Usage covers both renderer families: storage writes (ray/compute) and
    // color-attachment + sampled reads (raster), plus read-back for capture.
    auto hdrImage = core::Image::create(m_context.deviceContext(),
                                        m_swapchain.extent(),
                                        VK_FORMAT_R32G32B32A32_SFLOAT,
                                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
                                            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                            VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                        VK_IMAGE_ASPECT_COLOR_BIT,
                                        "harmonia.hdr");
    if (!hdrImage) {
        core::Logger::error("HDR image creation failed: VkResult {}", static_cast<int>(hdrImage.error()));
        return false;
    }
    m_hdrImage = std::move(*hdrImage);
    return true;
}

bool App::createDenoisedImage() {
    if (!m_config.stages.denoiser) {
        m_denoisedImage = {};
        return true;
    }

    // Scene-output buffer for the shared denoiser stage.
    auto denoisedImage = core::Image::create(m_context.deviceContext(),
                                             m_swapchain.extent(),
                                             VK_FORMAT_R32G32B32A32_SFLOAT,
                                             VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                                 VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                             VK_IMAGE_ASPECT_COLOR_BIT,
                                             "harmonia.denoised");
    if (!denoisedImage) {
        core::Logger::warn("Denoised image creation failed: VkResult {} — disabling denoiser stage",
                           static_cast<int>(denoisedImage.error()));
        m_denoisedImage = {};
        return true;
    }
    m_denoisedImage = std::move(*denoisedImage);
    return true;
}

bool App::createToneMapper() {
    if (!m_config.stages.tonemapper) {
        m_toneMapper = {};
        return true;
    }

    const std::filesystem::path shaderDir = HARMONIA_SHADER_DIR;
    auto toneMapper = presentation::ToneMapper::create(
        m_context.deviceContext(), m_swapchain.format(), shaderDir / "tonemap_vert.spv", shaderDir / "tonemap.spv");
    if (!toneMapper) {
        core::Logger::warn("Tone mapper creation failed: VkResult {} — disabling tonemapper stage",
                           static_cast<int>(toneMapper.error()));
        m_toneMapper = {};
        return true;
    }
    m_toneMapper = std::move(*toneMapper);
    return true;
}

bool App::rebuildStagePipeline() {
    m_sceneStages.clear();
    m_displayStages.clear();
    m_sceneOutputUsesDenoised = false;
    m_glarePass = nullptr;
    ++m_stageEpoch;

    if (m_config.stages.accumulation) {
        const std::filesystem::path shaderPath = std::filesystem::path(HARMONIA_SHADER_DIR) / "accumulation.spv";
        auto accumulationPass =
            pipeline::AccumulationPass::create(m_context.deviceContext(), m_swapchain.extent(), shaderPath);
        if (accumulationPass) {
            m_sceneStages.push_back(std::make_unique<pipeline::AccumulationPass>(std::move(*accumulationPass)));
        } else {
            core::Logger::error("Requested accumulation stage unavailable: VkResult {} — refusing incomplete sampling",
                                static_cast<int>(accumulationPass.error()));
            m_stagePipelineFailed = true;
            return false;
        }
    }

    if (m_config.stages.denoiser && m_config.denoiser.backend == pipeline::DenoiserBackend::NRD) {
        // Also guard scene-stage overrides applied after App::run's early
        // validation. NRD must never be routed through the A-SVGF pass.
        core::Logger::error("NRD denoiser backend selected, but its production adapter is unavailable; "
                            "refusing to substitute the A-SVGF stage");
        m_stagePipelineFailed = true;
        return false;
    }

    if (m_config.stages.denoiser && m_denoisedImage.isValid()) {
        const std::filesystem::path shaderPath = std::filesystem::path(HARMONIA_SHADER_DIR) / "denoiser.spv";
        auto denoiserPass = pipeline::SceneOutputCopyPass::create(m_context.deviceContext(),
                                                                  m_swapchain.extent(),
                                                                  shaderPath,
                                                                  pipeline::SceneOutputCopyPass::Settings{
                                                                      .strength = m_config.denoiser.strength,
                                                                      .iterations = m_config.denoiser.iterations,
                                                                      .useHistory = m_config.denoiser.useHistory,
                                                                      .historyBlend = m_config.denoiser.historyBlend,
                                                                      .useGradient = m_config.denoiser.useGradient,
                                                                      .gradientAlpha = m_config.denoiser.gradientAlpha,
                                                                  });
        if (denoiserPass) {
            m_sceneStages.push_back(std::make_unique<pipeline::SceneOutputCopyPass>(std::move(*denoiserPass)));
            m_sceneOutputUsesDenoised = true;
        } else {
            core::Logger::warn("Denoiser stage unavailable: VkResult {} — falling back to HDR scene output",
                               static_cast<int>(denoiserPass.error()));
        }
    } else if (m_config.stages.denoiser) {
        core::Logger::warn("Denoiser stage enabled but unavailable; falling back to HDR scene output");
    }

    if (m_config.stages.tonemapper && m_toneMapper.isValid()) {
        // The glare is recorded right before the tone mapper, which adds it.
        if (m_config.glare > 0.0F) {
            auto glarePass =
                pipeline::GlarePass::create(m_context.deviceContext(),
                                            m_swapchain.extent(),
                                            HARMONIA_SHADER_DIR,
                                            pipeline::GlarePass::Config{.threshold = m_config.glareThreshold});
            if (!glarePass) {
                core::Logger::error(
                    "Requested glare (--glare) unavailable: VkResult {} — refusing to present without it",
                    static_cast<int>(glarePass.error()));
                m_stagePipelineFailed = true;
                return false;
            }
            auto owned = std::make_unique<pipeline::GlarePass>(std::move(*glarePass));
            m_glarePass = owned.get();
            m_displayStages.push_back(std::move(owned));
            core::Logger::info("Glare: {} of the scattered light is added before the tone curve; scattered is the "
                               "frame's light above luminance {}",
                               m_config.glare,
                               m_config.glareThreshold);
        }
        m_displayStages.push_back(std::make_unique<ToneMapStagePass>(&m_toneMapper, m_glarePass, m_config.glare));
    } else if (m_config.stages.tonemapper) {
        core::Logger::warn("Tonemapper stage enabled but unavailable; display tonemapping disabled");
    } else if (m_config.glare > 0.0F) {
        core::Logger::warn("--glare has no effect without the tonemapper stage: the glare is added by the tone mapper");
    }

    for (const auto& pass : m_sceneStages) {
        pass->onResize(m_swapchain.extent());
    }
    for (const auto& pass : m_displayStages) {
        pass->onResize(m_swapchain.extent());
    }

    core::Logger::info("Scene stages: {}", stageList(m_sceneStages));
    core::Logger::info("Display stages: {}", stageList(m_displayStages));
    return true;
}

/// Applies the scene's stage toggles on top of the CLI defaults and enforces
/// the two-tier output contract. Returns false (with a precise diagnostic) on
/// a contract violation — @ref App::loadScene aborts the scene load.
bool App::applySceneStageConfig(const scene::SceneLoader::SceneConfig& sceneConfig) {
    m_config.stages = m_defaultStages;
    // Two-tier output contract: a capture's EXR is always the raw estimator
    // result. By default its PNG is raw too, so reference/parity captures cannot
    // silently acquire the fixed-radius A-SVGF presentation filter. The owner-
    // requested --denoise-capture mode opts the offline PNG and a separate
    // <stem>_denoised.exr into the same denoised linear source used by the window;
    // AppOffscreen.cpp still exports the primary EXR from m_hdrImage. --no-postfx
    // always selects the raw path.
    const bool rawOnlyOutput = m_config.noPostfx || (!m_config.outputFile.empty() && !m_config.denoiseCapture);
    if (rawOnlyOutput) {
        m_config.stages.denoiser = false;
    }
    // --no-postfx forces off every post-processing stage: the window shows the
    // raw estimator result. The glare is one, so it is turned off as well.
    if (m_config.noPostfx) {
        m_config.glare = 0.0F;
    }
    if (sceneConfig.accumulationStageEnabled.has_value()) {
        m_config.stages.accumulation = *sceneConfig.accumulationStageEnabled;
    }
    if (sceneConfig.denoiserStageEnabled.has_value()) {
        m_config.stages.denoiser = *sceneConfig.denoiserStageEnabled;
    }
    if (sceneConfig.tonemapperStageEnabled.has_value()) {
        m_config.stages.tonemapper = *sceneConfig.tonemapperStageEnabled;
    }

    // H-05 seam guard: an explicitly enabled scene denoiser may not silently
    // change a raw-only capture/window. --denoise-capture is the deliberate
    // exception because its EXR is still exported from the unfiltered HDR image.
    if (rawOnlyOutput && m_config.stages.denoiser) {
        core::Logger::error(
            "Scene config enables the denoiser stage while {} is active — the raw-output contract "
            "requires the unfiltered scene-referred estimator result. Remove 'enable_denoiser_stage' "
            "(or '[render] stages.denoiser'), or use --denoise-capture for denoised presentation outputs "
            "with a separate raw primary EXR.",
            !m_config.outputFile.empty() ? "--output" : "--no-postfx");
        return false;
    }
    return true;
}

bool App::hasTonemapStage() const noexcept {
    return !m_displayStages.empty();
}

const core::Image& App::sceneOutputImage() const noexcept {
    return m_sceneOutputUsesDenoised ? m_denoisedImage : m_hdrImage;
}

VkPipelineStageFlags2 App::sceneOutputStageMask() noexcept {
    return m_sceneOutputUsesDenoised ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : renderer().outputStageMask();
}

VkAccessFlags2 App::sceneOutputAccessMask() noexcept {
    return m_sceneOutputUsesDenoised ? VK_ACCESS_2_SHADER_WRITE_BIT : renderer().outputAccessMask();
}

VkImageView App::denoiserGradientImageView() const noexcept {
    for (const auto& stage : m_sceneStages) {
        if (auto* pass = dynamic_cast<const pipeline::SceneOutputCopyPass*>(stage.get())) {
            return pass->gradientImageView();
        }
    }
    return VK_NULL_HANDLE;
}

std::uint64_t App::accumulationResetToken() const noexcept {
    std::uint64_t token = kHashSeed;
    hashCombineU64(token, m_sceneEpoch);
    hashCombineU64(token, m_extentEpoch);
    hashCombineU64(token, m_stageEpoch);
    hashCombineU64(token, static_cast<std::uint64_t>(m_workingColorSpace));
    hashCombineU64(token, static_cast<std::uint64_t>(m_tonemapper));
    hashCombineU64(token, m_config.stages.accumulation ? 1ULL : 0ULL);
    hashCombineU64(token, m_config.stages.denoiser ? 1ULL : 0ULL);
    hashCombineU64(token, m_config.stages.tonemapper ? 1ULL : 0ULL);
    hashCombineU64(token, std::bit_cast<std::uint32_t>(m_config.denoiser.strength));
    hashCombineU64(token, m_config.denoiser.iterations);
    hashCombineU64(token, m_config.denoiser.useHistory ? 1ULL : 0ULL);
    hashCombineU64(token, std::bit_cast<std::uint32_t>(m_config.denoiser.historyBlend));
    hashCombineU64(token, m_config.denoiser.useGradient ? 1ULL : 0ULL);
    hashCombineU64(token, std::bit_cast<std::uint32_t>(m_config.denoiser.gradientAlpha));
    // While accumulating (offscreen capture or interactive progressive mode) the
    // token must stay constant across frames so history builds up; it changes
    // only when the view/scene changes (m_accumViewEpoch, bumped by
    // resetAccumulation()). When interactive accumulation is OFF, fold in the
    // per-frame index so every interactive frame is a fresh, non-accumulated sample.
    if (m_config.outputFile.empty() && !m_interactiveAccumulation) {
        hashCombineU64(token, static_cast<std::uint64_t>(m_frameIndex));
    } else {
        hashCombineU64(token, m_accumViewEpoch);
    }
    return token;
}

std::uint64_t App::denoiserResetToken() const noexcept {
    // Hashes only scene/extent/config changes — NOT m_accumViewEpoch (camera movement).
    // This keeps the A-SVGF denoiser's temporal history intact across camera motion so
    // it can reproject via motion vectors (A-SVGF / SVGF design: Schied et al. 2017/2018).
    std::uint64_t token = kHashSeed;
    hashCombineU64(token, m_sceneEpoch);
    hashCombineU64(token, m_extentEpoch);
    hashCombineU64(token, m_stageEpoch);
    hashCombineU64(token, static_cast<std::uint64_t>(m_workingColorSpace));
    hashCombineU64(token, m_config.stages.denoiser ? 1ULL : 0ULL);
    hashCombineU64(token, std::bit_cast<std::uint32_t>(m_config.denoiser.strength));
    hashCombineU64(token, m_config.denoiser.iterations);
    hashCombineU64(token, m_config.denoiser.useHistory ? 1ULL : 0ULL);
    hashCombineU64(token, std::bit_cast<std::uint32_t>(m_config.denoiser.historyBlend));
    hashCombineU64(token, m_config.denoiser.useGradient ? 1ULL : 0ULL);
    hashCombineU64(token, std::bit_cast<std::uint32_t>(m_config.denoiser.gradientAlpha));
    return token;
}

std::filesystem::path App::resolveScenePath(const std::filesystem::path& sceneFile) const {
    return CliParser::resolveScenePath(m_config, sceneFile);
}

bool App::loadScene(const std::filesystem::path& sceneFile) {
    const std::filesystem::path resolved = resolveScenePath(sceneFile);
    logStartupProgress("scene_load_begin");

    if (core::waitDeviceQuiescent(m_context.deviceContext().device) != VK_SUCCESS) {
        m_stagePipelineFailed = true;
        m_running = false;
        return false;
    }
    m_iblProbe.reset();
    onSceneUnload();

    // Aether scene data flows into the renderer through one interface only:
    // the renderer's scene::ISceneBuilder — identical for Harmonia, Hyperion, Theia.
    // Material textures need mip levels 1..N only when material LOD is active (interactive
    // default). Estimator-pure `--output` captures disable material LOD and every material
    // texture consumer samples explicit LOD 0, so captures upload level 0 only by default
    // (mip 0 is bit-identical; ~25% texture VRAM saved). Override via HARMONIA_TEXTURE_MIP_CHAIN.
    bool materialMipChain = m_config.outputFile.empty();
    if (const auto mipEnv = core::getEnvString("HARMONIA_TEXTURE_MIP_CHAIN"); mipEnv.has_value()) {
        if (*mipEnv == "0" || *mipEnv == "off") {
            materialMipChain = false;
        } else if (*mipEnv == "1" || *mipEnv == "on") {
            materialMipChain = true;
        }
    }

    // The two guards of a scene load. The host-commit guard refuses a load the machine
    // cannot commit (HARMONIA_FAIL_OVER_HOST_BUDGET=1, or under the floor) and warns
    // below the expected budget; the device-memory budget guard runs here only with
    // HARMONIA_BUDGET_GUARD_SCOPE=always. Both stop the run with exit code 1 on a refusal.
    if (!enforceHostBudget() || !enforceBudgetGuard("at the scene load")) {
        return false;
    }

    scene::SceneLoader loader;
    const auto sceneConfig = loader.load(
        resolved, m_config.assetsDir, sceneBuilder(), m_context.deviceContext(), m_commandPool, materialMipChain);
    if (!sceneConfig) {
        core::Logger::error("Scene load failed: {}", resolved.string());
        return false;
    }
    logStartupProgress("scene_geometry_loaded");

    m_workingColorSpace = sceneConfig->workingColorSpace;
    m_tonemapper = sceneConfig->tonemapper.value_or(0U);
    if (!applySceneStageConfig(*sceneConfig)) {
        return false;
    }
    core::Logger::info("Stage config: accumulation={}, denoiser={}, tonemapper={}",
                       m_config.stages.accumulation,
                       m_config.stages.denoiser,
                       m_config.stages.tonemapper);
    core::Logger::info(
        "Denoiser config: strength={:.3f}, iterations={}, history={}, history_blend={:.3f}, gradient={}, "
        "gradient_alpha={:.3f}",
        m_config.denoiser.strength,
        m_config.denoiser.iterations,
        m_config.denoiser.useHistory,
        m_config.denoiser.historyBlend,
        m_config.denoiser.useGradient,
        m_config.denoiser.gradientAlpha);
    if (sceneConfig->postTonemapRenderer) {
        if (*sceneConfig->postTonemapRenderer == "green_screen") {
            m_config.displayOverlay = true;
        } else {
            core::Logger::warn("Unsupported post-tonemap renderer '{}' — ignoring", *sceneConfig->postTonemapRenderer);
        }
    }
    core::Logger::info("Working color space: {}", utils::ColorSpace::interopId(m_workingColorSpace));

    // IBL environment map (shared descriptor wiring lives here; renderers
    // consume the probe via iblProbe()).
    if (sceneConfig->envMapFile) {
        // Resolved by the loader: the scene's directory, then the assets directory.
        const std::filesystem::path envPath = *sceneConfig->envMapFile;
        auto probe =
            scene::IblProbe::loadFromEXR(m_context.deviceContext(), m_commandPool, envPath, m_workingColorSpace);
        if (!probe) {
            if (probe.error() == VK_ERROR_FORMAT_NOT_SUPPORTED) {
                // H-05 seam guard: an encoding-rejected environment map must not
                // silently degrade to the procedural sky — the rendered image
                // would differ massively from the authored intent (and from any
                // parity reference). Fail the scene load instead.
                core::Logger::error("IBL probe rejected for '{}' (non-linear or non-EXR input) — scene load aborted",
                                    envPath.string());
                return false;
            }
            core::Logger::warn("IBL probe load failed for '{}' — using procedural sky", envPath.string());
        } else {
            m_iblProbe = std::move(*probe);
            if (const VkResult result = m_descriptors.updateEnvMap(
                    m_context.deviceContext(), m_iblProbe->imageView(), m_iblProbe->sampler());
                result != VK_SUCCESS) {
                core::Logger::warn("IBL descriptor update failed: VkResult {}", static_cast<int>(result));
            } else {
                core::Logger::info("IBL probe loaded: '{}'", envPath.filename().string());
            }
            if (m_iblProbe->cdfWidth() > 0) {
                if (const VkResult result = m_descriptors.updateEnvImportance(
                        m_context.deviceContext(), m_iblProbe->marginalCdfBuffer(), m_iblProbe->conditionalCdfBuffer());
                    result != VK_SUCCESS) {
                    core::Logger::warn("IBL importance descriptor update failed: VkResult {}",
                                       static_cast<int>(result));
                } else {
                    core::Logger::info("IBL importance CDF descriptors updated ({}×{})",
                                       m_iblProbe->cdfWidth(),
                                       m_iblProbe->cdfHeight());
                }
            }
        }
    }

    if (!onSceneLoaded(*sceneConfig)) {
        core::Logger::error("Renderer scene setup failed: {}", resolved.string());
        return false;
    }
    logStartupProgress("renderer_scene_ready");
    // The scene's resources are on the device now: judge the budget against them and
    // report what other processes hold before the first frame.
    if (!enforceBudgetGuard("after the scene load")) {
        return false;
    }
    warnForeignPressure("after the scene load");

    if (!createDenoisedImage() || !createToneMapper()) {
        return false;
    }
    ++m_sceneEpoch;
    if (!rebuildStagePipeline()) {
        m_running = false;
        return false;
    }

    return true;
}

void App::shutdown() noexcept {
    if (m_context.deviceContext().device != VK_NULL_HANDLE) {
        static_cast<void>(core::waitDeviceQuiescent(m_context.deviceContext().device));
        m_frameSync.destroy();
    }

    m_iblProbe.reset();
    m_sceneStages.clear();
    m_displayStages.clear();
    m_glarePass = nullptr;
    m_sceneOutputUsesDenoised = false;
    m_hdrImage = {};
    m_denoisedImage = {};
    m_offscreen = {};
    m_toneMapper = {};
    m_descriptors = {};
    m_swapchain = {};
    m_commandPool = {};
    m_context = {};

    if (m_window != nullptr) {
        SDL_DestroyWindow(m_window);
        m_window = nullptr;
        SDL_Quit();
    }
}

} // namespace harmonia::app
