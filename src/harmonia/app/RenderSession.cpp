#include "harmonia/app/RenderSession.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "harmonia/app/StageList.hpp"
#include "harmonia/core/Barrier.hpp"
#include "harmonia/core/Env.hpp"
#include "harmonia/core/FrameThrottle.hpp"
#include "harmonia/core/HostThreads.hpp"
#include "harmonia/core/Logger.hpp"
#include "harmonia/core/OneShot.hpp"
#include "harmonia/pipeline/AccumulationPass.hpp"
#include "harmonia/pipeline/SceneOutputCopyPass.hpp"
#include "harmonia/presentation/ImageCapture.hpp"
#include "harmonia/scene/Texture.hpp"
#include "harmonia/utils/ColorSpace.hpp"
#include "harmonia/vulkan_init/Context.hpp"
#include "harmonia/vulkan_init/DeviceFault.hpp"

namespace harmonia::app {

namespace {

constexpr std::uint64_t kHashSeed = 1469598103934665603ULL;
constexpr std::uint64_t kHashPrime = 1099511628211ULL;

void hashCombineU64(std::uint64_t& hash, std::uint64_t value) noexcept {
    hash ^= value;
    hash *= kHashPrime;
}

/// The host clock of the frame-timing diagnostics (HARMONIA_FRAME_TIMING), in nanoseconds.
[[nodiscard]] std::uint64_t hostTimeNs() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

} // namespace

// ── Lifecycle ────────────────────────────────────────────────────────────────

// Defined here, where vulkan_init::Context is complete, and before create() uses them.
RenderSession::RenderSession() = default;

RenderSession::RenderSession(RenderSession&& other) noexcept = default;

RenderSession::~RenderSession() {
    shutdown();
}

std::expected<RenderSession, VkResult> RenderSession::create(const Desc& desc, Config& config, ISessionClient& client) {
    // R6, the CPU headroom cap: once, before any image is opened. HARMONIA_CPU_THREADS (the
    // shared machine profile resolves the same value; an explicit number wins) caps
    // OpenImageIO's worker threads, which otherwise fan out over every logical CPU. The cap
    // changes no decoded pixel (scene/Texture.cpp).
    scene::configureImageIoThreads(core::hostThreads());

    RenderSession session;
    session.m_config = &config;
    session.m_client = &client;
    session.m_progress = desc.startupProgress;
    session.m_defaultStages = config.stages;
    session.m_extent = desc.extent;
    session.m_outputColorSpace = desc.outputColorSpace;
    session.m_frameTimingLog = core::getEnvString("HARMONIA_FRAME_TIMING") == std::optional<std::string>{"1"};

    auto context = vulkan_init::Context::create(vulkan_init::Context::Config{
        .appName = desc.appName,
        .appVersion = desc.appVersion,
        .enableValidation = desc.enableValidation,
        .window = desc.window,
        .memoryPriority = desc.memoryPriority,
        .lowGpuPriority = desc.lowGpuPriority,
    });
    if (!context) {
        core::Logger::error("vulkan_init::Context creation failed: VkResult {}", static_cast<int>(context.error()));
        return std::unexpected(context.error());
    }
    session.m_context = std::make_unique<vulkan_init::Context>(std::move(*context));
    if (desc.lowGpuPriority) {
        core::Logger::info("Courteous GPU priority requested: global_queue_priority_low_active={}",
                           session.m_context->deviceContext().lowQueueGlobalPriority);
    }
    session.logGpuClockCalibration();
    session.logGpuMemoryBudget();
    session.warnForeignPressure("at startup");

    // VK5: explicit pipeline-binary cache — DEFAULT ON at <exe-dir>/pipeline-cache
    // (deterministic across launch CWDs; per-renderer separation for free since each
    // renderer's executable lives in its own directory). HARMONIA_PIPELINE_BINARY_CACHE
    // overrides the directory; "off"/"0" disables the cache entirely.
    std::filesystem::path cacheDirectory = desc.pipelineBinaryCacheDirectory.empty()
                                               ? core::executableDirectory() / "pipeline-cache"
                                               : desc.pipelineBinaryCacheDirectory;
    bool cacheEnabled = true;
    if (const auto overrideDir = core::getEnvString("HARMONIA_PIPELINE_BINARY_CACHE");
        overrideDir.has_value() && (*overrideDir == "off" || *overrideDir == "0")) {
        cacheEnabled = false;
    } else if (overrideDir.has_value() && !overrideDir->empty()) {
        cacheDirectory = *overrideDir;
    }
    if (cacheEnabled) {
        auto cache = core::PipelineBinaryCache::create(session.m_context->deviceContext(), cacheDirectory);
        if (cache.has_value()) {
            // On the heap: the DeviceContext keeps its address, and the session moves.
            session.m_pipelineBinaryCache = std::make_unique<core::PipelineBinaryCache>(std::move(*cache));
            session.m_context->deviceContext().pipelineBinaryCache = session.m_pipelineBinaryCache.get();
            core::Logger::info("Pipeline binary cache enabled at '{}'", cacheDirectory.string());
        } else {
            core::Logger::error("Pipeline binary cache creation failed: {}", cache.error());
        }
    } else {
        core::Logger::info("Pipeline binary cache disabled (HARMONIA_PIPELINE_BINARY_CACHE=off)");
    }

    auto pool = core::CommandPool::create(session.m_context->deviceContext(),
                                          session.m_context->physicalDeviceInfo().graphicsFamily);
    if (!pool) {
        core::Logger::error("core::CommandPool creation failed: VkResult {}", static_cast<int>(pool.error()));
        return std::unexpected(pool.error());
    }
    session.m_commandPool = std::move(*pool);

    auto descriptors = renderer::Descriptors::create(session.m_context->deviceContext());
    if (!descriptors) {
        core::Logger::error("Descriptor creation failed: VkResult {}", static_cast<int>(descriptors.error()));
        return std::unexpected(descriptors.error());
    }
    session.m_descriptors = std::move(*descriptors);

    const VkResult hdr = session.createHdrImage();
    if (hdr != VK_SUCCESS) {
        return std::unexpected(hdr);
    }
    if (!session.createDenoisedImage()) {
        return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
    }

    // The frame slots and the timeline. The per-swapchain-image semaphores come from a
    // window host's attachSwapchain(); a headless session has none.
    if (!session.m_frameSync.create(session.m_context->deviceContext(), session.m_commandPool, 0U)) {
        return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
    }

    return session;
}

RenderSession& RenderSession::operator=(RenderSession&& other) noexcept {
    if (this != &other) {
        shutdown();
        m_pipelineBinaryCache = std::move(other.m_pipelineBinaryCache);
        m_context = std::move(other.m_context);
        m_commandPool = std::move(other.m_commandPool);
        m_descriptors = std::move(other.m_descriptors);
        m_hdrImage = std::move(other.m_hdrImage);
        m_denoisedImage = std::move(other.m_denoisedImage);
        m_frameSync = std::move(other.m_frameSync);
        m_offscreen = std::move(other.m_offscreen);
        m_sceneStages = std::move(other.m_sceneStages);
        m_glarePass = std::move(other.m_glarePass);
        m_iblProbe = std::move(other.m_iblProbe);
        m_config = std::exchange(other.m_config, nullptr);
        m_client = std::exchange(other.m_client, nullptr);
        m_progress = std::move(other.m_progress);
        m_defaultStages = other.m_defaultStages;
        m_extent = other.m_extent;
        m_outputColorSpace = other.m_outputColorSpace;
        m_workingColorSpace = other.m_workingColorSpace;
        m_tonemapper = other.m_tonemapper;
        m_sceneEpoch = other.m_sceneEpoch;
        m_extentEpoch = other.m_extentEpoch;
        m_stageEpoch = other.m_stageEpoch;
        m_accumViewEpoch = other.m_accumViewEpoch;
        m_slotSubmittedNs = other.m_slotSubmittedNs;
        m_frameIndex = other.m_frameIndex;
        m_sequenceFrame = other.m_sequenceFrame;
        m_sequenceSample = other.m_sequenceSample;
        m_foreignPressure = other.m_foreignPressure;
        m_frameTimingLog = other.m_frameTimingLog;
        m_interactiveAccumulation = other.m_interactiveAccumulation;
        m_sequenceActive = other.m_sequenceActive;
        m_sceneOutputUsesDenoised = other.m_sceneOutputUsesDenoised;
        m_running = other.m_running;
        m_failed = other.m_failed;
    }
    return *this;
}

void RenderSession::shutdown() noexcept {
    if (m_context && m_context->deviceContext().device != VK_NULL_HANDLE) {
        static_cast<void>(core::waitDeviceQuiescent(m_context->deviceContext().device));
        m_frameSync.destroy();
    }

    m_iblProbe.reset();
    m_sceneStages.clear();
    m_glarePass.reset();
    m_sceneOutputUsesDenoised = false;
    m_hdrImage = {};
    m_denoisedImage = {};
    m_offscreen = {};
    m_descriptors = {};
    m_commandPool = {};
    // The device goes before the cache its DeviceContext points at.
    m_context.reset();
    m_pipelineBinaryCache.reset();
}

bool RenderSession::initializeRenderer() {
    return m_client->onInitialize();
}

bool RenderSession::attachSwapchain(std::uint32_t imageCount) noexcept {
    return m_frameSync.onResize(imageCount);
}

void RenderSession::resetFrameSlots() noexcept {
    m_frameSync.resetSlots();
}

RenderSession::ResizeStep RenderSession::resizeImages(VkExtent2D extent) {
    m_extent = extent;
    const VkResult hdr = createHdrImage();
    if (hdr != VK_SUCCESS) {
        stopRun();
        return ResizeStep::HdrImage;
    }
    if (!createDenoisedImage()) {
        stopRun();
        return ResizeStep::DenoisedImage;
    }
    return ResizeStep::None;
}

RenderSession::ResizeStep RenderSession::rebuildForExtent(VkExtent2D extent) {
    m_extent = extent;
    ++m_extentEpoch;
    if (!rebuildStagePipeline()) {
        stopRun();
        return ResizeStep::StagePipeline;
    }
    if (!m_client->renderer().onResize(m_extent)) {
        stopRun();
        return ResizeStep::Renderer;
    }
    return ResizeStep::None;
}

RenderSession::ResizeStep RenderSession::resize(VkExtent2D extent) {
    const ResizeStep images = resizeImages(extent);
    return images == ResizeStep::None ? rebuildForExtent(extent) : images;
}

vulkan_init::Context& RenderSession::context() noexcept {
    return *m_context;
}

const DeviceContext& RenderSession::deviceContext() const noexcept {
    return m_context->deviceContext();
}

// ── Startup diagnostics ────────────────────────────────────────────────────

void RenderSession::logGpuClockCalibration() noexcept {
    const auto& ctx = m_context->deviceContext();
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

    const double periodNs = m_context->physicalDeviceInfo().properties.properties.limits.timestampPeriod;
    core::Logger::info("Calibrated GPU clock: {:.4f} ns/tick, GPU<->host max deviation {} ns", periodNs, maxDeviation);
}

void RenderSession::logGpuMemoryBudget() noexcept {
    // VK21 (VK_EXT_memory_budget): per-heap VRAM budget vs current usage at startup —
    // the grounding for the offscreen-capture guard in captureOffscreen().
    const auto& ctx = m_context->deviceContext();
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

// ── Images ───────────────────────────────────────────────────────────────────

VkResult RenderSession::createHdrImage() {
    // Usage covers both renderer families: storage writes (ray/compute) and
    // color-attachment + sampled reads (raster), plus read-back for capture.
    auto hdrImage = core::Image::create(m_context->deviceContext(),
                                        m_extent,
                                        VK_FORMAT_R32G32B32A32_SFLOAT,
                                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
                                            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                            VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                        VK_IMAGE_ASPECT_COLOR_BIT,
                                        "harmonia.hdr");
    if (!hdrImage) {
        core::Logger::error("HDR image creation failed: VkResult {}", static_cast<int>(hdrImage.error()));
        return hdrImage.error();
    }
    m_hdrImage = std::move(*hdrImage);
    return VK_SUCCESS;
}

bool RenderSession::createDenoisedImage() {
    if (!m_config->stages.denoiser) {
        m_denoisedImage = {};
        return true;
    }

    // Scene-output buffer for the shared denoiser stage.
    auto denoisedImage = core::Image::create(m_context->deviceContext(),
                                             m_extent,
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

// ── Scene stages ─────────────────────────────────────────────────────────────

bool RenderSession::rebuildStagePipeline() {
    m_sceneStages.clear();
    m_glarePass.reset();
    m_sceneOutputUsesDenoised = false;
    ++m_stageEpoch;

    if (m_config->stages.accumulation) {
        const std::filesystem::path shaderPath = std::filesystem::path(HARMONIA_SHADER_DIR) / "accumulation.spv";
        auto accumulationPass = pipeline::AccumulationPass::create(m_context->deviceContext(), m_extent, shaderPath);
        if (accumulationPass) {
            m_sceneStages.push_back(std::make_unique<pipeline::AccumulationPass>(std::move(*accumulationPass)));
        } else {
            core::Logger::error("Requested accumulation stage unavailable: VkResult {} — refusing incomplete sampling",
                                static_cast<int>(accumulationPass.error()));
            m_failed = true;
            return false;
        }
    }

    if (m_config->stages.denoiser && m_config->denoiser.backend == pipeline::DenoiserBackend::NRD) {
        // Also guard scene-stage overrides applied after App::run's early
        // validation. NRD must never be routed through the A-SVGF pass.
        core::Logger::error("NRD denoiser backend selected, but its production adapter is unavailable; "
                            "refusing to substitute the A-SVGF stage");
        m_failed = true;
        return false;
    }

    if (m_config->stages.denoiser && m_denoisedImage.isValid()) {
        const std::filesystem::path shaderPath = std::filesystem::path(HARMONIA_SHADER_DIR) / "denoiser.spv";
        auto denoiserPass = pipeline::SceneOutputCopyPass::create(m_context->deviceContext(),
                                                                  m_extent,
                                                                  shaderPath,
                                                                  pipeline::SceneOutputCopyPass::Settings{
                                                                      .strength = m_config->denoiser.strength,
                                                                      .iterations = m_config->denoiser.iterations,
                                                                      .useHistory = m_config->denoiser.useHistory,
                                                                      .historyBlend = m_config->denoiser.historyBlend,
                                                                      .useGradient = m_config->denoiser.useGradient,
                                                                      .gradientAlpha = m_config->denoiser.gradientAlpha,
                                                                  });
        if (denoiserPass) {
            m_sceneStages.push_back(std::make_unique<pipeline::SceneOutputCopyPass>(std::move(*denoiserPass)));
            m_sceneOutputUsesDenoised = true;
        } else {
            core::Logger::warn("Denoiser stage unavailable: VkResult {} — falling back to HDR scene output",
                               static_cast<int>(denoiserPass.error()));
        }
    } else if (m_config->stages.denoiser) {
        core::Logger::warn("Denoiser stage enabled but unavailable; falling back to HDR scene output");
    }

    // The lens glare belongs to the tonemapper stage and is recorded right before the
    // tone mapper, which adds it: into a capture's PNG here, into the window by the
    // host's display stage.
    if (m_config->stages.tonemapper) {
        if (m_config->glare > 0.0F) {
            auto glarePass =
                pipeline::GlarePass::create(m_context->deviceContext(),
                                            m_extent,
                                            HARMONIA_SHADER_DIR,
                                            pipeline::GlarePass::Config{.threshold = m_config->glareThreshold});
            if (!glarePass) {
                core::Logger::error(
                    "Requested glare (--glare) unavailable: VkResult {} — refusing to present without it",
                    static_cast<int>(glarePass.error()));
                m_failed = true;
                return false;
            }
            m_glarePass = std::make_unique<pipeline::GlarePass>(std::move(*glarePass));
            core::Logger::info("Glare: {} of the scattered light is added before the tone curve; scattered is the "
                               "frame's light above luminance {}",
                               m_config->glare,
                               m_config->glareThreshold);
        }
    } else if (m_config->glare > 0.0F) {
        core::Logger::warn("--glare has no effect without the tonemapper stage: the glare is added by the tone mapper");
    }

    for (const auto& pass : m_sceneStages) {
        pass->onResize(m_extent);
    }
    if (m_glarePass) {
        m_glarePass->onResize(m_extent);
    }

    core::Logger::info("Scene stages: {}", stageList(m_sceneStages));
    return true;
}

// ── Reset tokens ─────────────────────────────────────────────────────────────

std::uint64_t RenderSession::accumulationResetToken() const noexcept {
    std::uint64_t token = kHashSeed;
    hashCombineU64(token, m_sceneEpoch);
    hashCombineU64(token, m_extentEpoch);
    hashCombineU64(token, m_stageEpoch);
    hashCombineU64(token, static_cast<std::uint64_t>(m_workingColorSpace));
    hashCombineU64(token, static_cast<std::uint64_t>(m_tonemapper));
    hashCombineU64(token, m_config->stages.accumulation ? 1ULL : 0ULL);
    hashCombineU64(token, m_config->stages.denoiser ? 1ULL : 0ULL);
    hashCombineU64(token, m_config->stages.tonemapper ? 1ULL : 0ULL);
    hashCombineU64(token, std::bit_cast<std::uint32_t>(m_config->denoiser.strength));
    hashCombineU64(token, m_config->denoiser.iterations);
    hashCombineU64(token, m_config->denoiser.useHistory ? 1ULL : 0ULL);
    hashCombineU64(token, std::bit_cast<std::uint32_t>(m_config->denoiser.historyBlend));
    hashCombineU64(token, m_config->denoiser.useGradient ? 1ULL : 0ULL);
    hashCombineU64(token, std::bit_cast<std::uint32_t>(m_config->denoiser.gradientAlpha));
    // While accumulating (offscreen capture or interactive progressive mode) the
    // token must stay constant across frames so history builds up; it changes
    // only when the view/scene changes (m_accumViewEpoch, bumped by
    // resetAccumulation()). When interactive accumulation is OFF, fold in the
    // per-frame index so every interactive frame is a fresh, non-accumulated sample.
    if (m_config->outputFile.empty() && !m_interactiveAccumulation) {
        hashCombineU64(token, static_cast<std::uint64_t>(m_frameIndex));
    } else {
        hashCombineU64(token, m_accumViewEpoch);
    }
    return token;
}

std::uint64_t RenderSession::denoiserResetToken() const noexcept {
    // Hashes only scene/extent/config changes — NOT m_accumViewEpoch (camera movement).
    // This keeps the A-SVGF denoiser's temporal history intact across camera motion so
    // it can reproject via motion vectors (A-SVGF / SVGF design: Schied et al. 2017/2018).
    std::uint64_t token = kHashSeed;
    hashCombineU64(token, m_sceneEpoch);
    hashCombineU64(token, m_extentEpoch);
    hashCombineU64(token, m_stageEpoch);
    hashCombineU64(token, static_cast<std::uint64_t>(m_workingColorSpace));
    hashCombineU64(token, m_config->stages.denoiser ? 1ULL : 0ULL);
    hashCombineU64(token, std::bit_cast<std::uint32_t>(m_config->denoiser.strength));
    hashCombineU64(token, m_config->denoiser.iterations);
    hashCombineU64(token, m_config->denoiser.useHistory ? 1ULL : 0ULL);
    hashCombineU64(token, std::bit_cast<std::uint32_t>(m_config->denoiser.historyBlend));
    hashCombineU64(token, m_config->denoiser.useGradient ? 1ULL : 0ULL);
    hashCombineU64(token, std::bit_cast<std::uint32_t>(m_config->denoiser.gradientAlpha));
    return token;
}

VkImageView RenderSession::denoiserGradientImageView() const noexcept {
    for (const auto& stage : m_sceneStages) {
        if (auto* pass = dynamic_cast<const pipeline::SceneOutputCopyPass*>(stage.get())) {
            return pass->gradientImageView();
        }
    }
    return VK_NULL_HANDLE;
}

// ── The animation clock ──────────────────────────────────────────────────────

std::uint32_t
RenderSession::timeSampleOfFrame(std::uint32_t frame, std::uint32_t count, std::uint32_t timeSamples) noexcept {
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

RenderSession::AnimationClock RenderSession::sequenceSampleClock(const Config& config,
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

// ── Frames ───────────────────────────────────────────────────────────────────

std::expected<std::uint64_t, VkResult> RenderSession::renderSceneReferred() {
    const std::uint32_t slot = m_frameSync.currentSlot();
    IRenderer& renderer = m_client->renderer();
    const auto reportFailure = [this, &renderer](std::string_view operation, VkResult result) {
        if (!renderer.reportCaptureFailure(operation, result) && result == VK_ERROR_DEVICE_LOST) {
            vulkan_init::reportDeviceFault(m_context->deviceContext());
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
    const std::uint64_t waitStartedNs = traceSlot ? hostTimeNs() : 0U;
    if (traceSlot) {
        counterBeforeResult =
            vkGetSemaphoreCounterValue(m_context->deviceContext().device, m_frameSync.timeline(), &completedBefore);
        if (counterBeforeResult == VK_SUCCESS) {
            pendingBefore = countPendingSlots(completedBefore);
        }
    }

    // Wait for the previous use of this frame slot to complete.
    const VkResult slotWaitResult = m_frameSync.waitSlotComplete(slot);
    if (traceSlot) {
        const std::uint64_t nowNs = hostTimeNs();
        std::uint64_t completedAfter = 0U;
        const VkResult counterAfterResult =
            vkGetSemaphoreCounterValue(m_context->deviceContext().device, m_frameSync.timeline(), &completedAfter);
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
        .colorSpace = m_outputColorSpace,
        .workingColorSpace = m_workingColorSpace,
    };
    renderer.record(renderCmd, target);
    if (const VkResult result = renderer.captureDiagnosticError(); result != VK_SUCCESS) {
        return std::unexpected(result);
    }

    // Allow subclasses to split the frame for async compute.
    // Default: {renderCmd, VK_NULL_HANDLE} — single-queue path unchanged.
    auto [stagesCmd, asyncWaitSem] = m_client->onBeforeSceneStages(renderCmd);
    if (const VkResult result = renderer.captureDiagnosticError(); result != VK_SUCCESS) {
        return std::unexpected(result);
    }

    if (auto* completion = m_client->sceneFrameCompletion()) {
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
    m_client->onSceneFrameReady(stagesCmd);
    if (const VkResult result = renderer.captureDiagnosticError(); result != VK_SUCCESS) {
        return std::unexpected(result);
    }
    if (auto isolated = renderer.completeCaptureRendererStages(stagesCmd)) {
        stagesCmd = *isolated;
    } else {
        return std::unexpected(isolated.error());
    }
    if (const VkResult result = renderer.captureDiagnosticError(); result != VK_SUCCESS) {
        return std::unexpected(result);
    }

    const pipeline::PassContext passContext{
        .cmd = stagesCmd,
        .frameIndex = m_frameIndex,
        .frameSampleIndex = m_frameIndex,
        .rngSeed = m_config->rngSeed,
        .deterministicReplay = m_config->deterministicReplay,
        .extent = m_hdrImage.extent(),
        .fixedView = !m_config->outputFile.empty() || m_interactiveAccumulation,
        .accumulationResetToken = accumulationResetToken(),
        .denoiserResetToken = denoiserResetToken(),
        .hdrBuffer = &m_hdrImage,
        .gNormalView = renderer.gNormalView(),
        .gDepthView = renderer.gDepthView(),
        .motionVectorView = renderer.motionVectorView(),
        .denoised = m_denoisedImage.isValid() ? &m_denoisedImage : nullptr,
        .swapchainView = VK_NULL_HANDLE,
        .colorSpace = m_outputColorSpace,
        .tonemapper = m_tonemapper,
        .workingColorSpace = m_workingColorSpace,
    };
    for (const auto& pass : m_sceneStages) {
        if (pass) {
            pass->record(passContext);
        }
    }

    renderer.endCaptureFrameDiagnostics(stagesCmd);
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
    const VkResult submitResult = core::submitOneShot(m_context->deviceContext().graphicsQueue,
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
    if (const VkResult result = renderer.waitCaptureFrameDiagnostics(m_frameSync.timeline(), signalValue);
        result != VK_SUCCESS) {
        core::Logger::error("Diagnostic final-frame observation failed: VkResult {}", static_cast<int>(result));
        return std::unexpected(result);
    }

    m_frameSync.markSlotComplete(slot, signalValue);
    if (m_frameTimingLog && m_frameIndex < 4U) {
        m_slotSubmittedNs[slot] = hostTimeNs();
    }
    ++m_frameIndex;
    m_frameSync.rotate();
    return signalValue;
}

bool RenderSession::saveExr(const std::filesystem::path& path) {
    if (core::waitDeviceQuiescent(m_context->deviceContext().device) != VK_SUCCESS)
        return false;
    const core::Image& estimatorImage = m_config->denoiseCapture ? m_hdrImage : sceneOutputImage();
    return harmonia::presentation::ImageCapture::saveExr(
        m_context->deviceContext(), m_commandPool, estimatorImage, path, m_workingColorSpace);
}

} // namespace harmonia::app
