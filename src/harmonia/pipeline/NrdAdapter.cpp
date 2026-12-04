#include "harmonia/pipeline/NrdAdapter.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace harmonia::pipeline {
namespace {

[[nodiscard]] bool validLibraryDesc(const nrd::LibraryDesc* desc) noexcept {
    if (desc == nullptr || desc->supportedDenoisers == nullptr || desc->supportedDenoisersNum == 0U ||
        desc->versionMajor != NRD_VERSION_MAJOR || desc->versionMinor != NRD_VERSION_MINOR ||
        desc->versionBuild != NRD_VERSION_BUILD || desc->normalEncoding != nrd::NormalEncoding::R10_G10_B10_A2_UNORM ||
        desc->roughnessEncoding != nrd::RoughnessEncoding::LINEAR) {
        return false;
    }
    return std::any_of(desc->supportedDenoisers,
                       desc->supportedDenoisers + desc->supportedDenoisersNum,
                       [](nrd::Denoiser denoiser) { return denoiser == nrd::Denoiser::RELAX_DIFFUSE_SPECULAR; });
}

[[nodiscard]] bool validInstanceDesc(const nrd::InstanceDesc* desc) noexcept {
    if (desc == nullptr || desc->pipelines == nullptr || desc->pipelinesNum == 0U || desc->permanentPool == nullptr ||
        desc->permanentPoolSize == 0U || desc->transientPool == nullptr || desc->transientPoolSize == 0U ||
        desc->constantBufferMaxDataSize == 0U || desc->shaderEntryPoint == nullptr || desc->samplers == nullptr ||
        desc->samplersNum != static_cast<std::uint32_t>(nrd::Sampler::MAX_NUM)) {
        return false;
    }

    for (std::uint32_t i = 0; i < desc->pipelinesNum; ++i) {
        const nrd::PipelineDesc& pipeline = desc->pipelines[i];
        if (pipeline.computeShaderSPIRV.bytecode == nullptr ||
            pipeline.computeShaderSPIRV.size < sizeof(std::uint32_t) ||
            (pipeline.resourceRangesNum != 0U && pipeline.resourceRanges == nullptr)) {
            return false;
        }
        std::uint32_t magic = 0;
        std::memcpy(&magic, pipeline.computeShaderSPIRV.bytecode, sizeof(magic));
        if (magic != 0x07230203U) {
            return false;
        }
    }
    return true;
}

} // namespace

NrdAdapter::NrdAdapter(NrdAdapter&& other) noexcept
    : m_instance(std::exchange(other.m_instance, nullptr)),
      m_relaxSettings(other.m_relaxSettings),
      m_lastFrameIndex(other.m_lastFrameIndex),
      m_hasPlannedFrame(other.m_hasPlannedFrame),
      m_failed(other.m_failed) {
    other.m_hasPlannedFrame = false;
    other.m_failed = false;
}

NrdAdapter& NrdAdapter::operator=(NrdAdapter&& other) noexcept {
    if (this != &other) {
        reset();
        m_instance = std::exchange(other.m_instance, nullptr);
        m_relaxSettings = other.m_relaxSettings;
        m_lastFrameIndex = other.m_lastFrameIndex;
        m_hasPlannedFrame = other.m_hasPlannedFrame;
        m_failed = other.m_failed;
        other.m_hasPlannedFrame = false;
        other.m_failed = false;
    }
    return *this;
}

NrdAdapter::~NrdAdapter() noexcept {
    reset();
}

void NrdAdapter::reset() noexcept {
    if (m_instance != nullptr) {
        nrd::DestroyInstance(*m_instance);
        m_instance = nullptr;
    }
    m_relaxSettings = {};
    m_lastFrameIndex = 0;
    m_hasPlannedFrame = false;
    m_failed = false;
}

bool NrdAdapter::isValid() const noexcept {
    return m_instance != nullptr && !m_failed;
}

const nrd::InstanceDesc* NrdAdapter::instanceDesc() const noexcept {
    return isValid() ? nrd::GetInstanceDesc(*m_instance) : nullptr;
}

const nrd::LibraryDesc* NrdAdapter::libraryDesc() noexcept {
    return nrd::GetLibraryDesc();
}

std::expected<NrdAdapter, nrd::Result> NrdAdapter::create() noexcept {
    if (!validLibraryDesc(libraryDesc())) {
        return std::unexpected(nrd::Result::UNSUPPORTED);
    }

    const nrd::DenoiserDesc denoiser{.identifier = kRelaxDiffuseSpecular,
                                     .denoiser = nrd::Denoiser::RELAX_DIFFUSE_SPECULAR};
    nrd::InstanceCreationDesc creation{};
    creation.denoisers = &denoiser;
    creation.denoisersNum = 1U;

    nrd::Instance* instance = nullptr;
    const nrd::Result created = nrd::CreateInstance(creation, instance);
    if (created != nrd::Result::SUCCESS || instance == nullptr) {
        return std::unexpected(created == nrd::Result::SUCCESS ? nrd::Result::FAILURE : created);
    }

    NrdAdapter adapter;
    adapter.m_instance = instance;
    adapter.m_relaxSettings = nrd::RelaxSettings{};
    adapter.m_relaxSettings.checkerboardMode = nrd::CheckerboardMode::OFF;
    adapter.m_relaxSettings.hitDistanceReconstructionMode = nrd::HitDistanceReconstructionMode::AREA_3X3;

    if (!validInstanceDesc(adapter.instanceDesc())) {
        adapter.reset();
        return std::unexpected(nrd::Result::FAILURE);
    }
    const nrd::Result configured =
        nrd::SetDenoiserSettings(*adapter.m_instance, kRelaxDiffuseSpecular, &adapter.m_relaxSettings);
    if (configured != nrd::Result::SUCCESS) {
        adapter.reset();
        return std::unexpected(configured);
    }
    return adapter;
}

bool NrdAdapter::validCommonSettings(const nrd::CommonSettings& settings) noexcept {
    if (settings.resourceSize[0] == 0U || settings.resourceSize[1] == 0U || settings.resourceSizePrev[0] == 0U ||
        settings.resourceSizePrev[1] == 0U || settings.rectSize[0] == 0U || settings.rectSize[1] == 0U ||
        settings.rectSizePrev[0] == 0U || settings.rectSizePrev[1] == 0U) {
        return false;
    }
    if (static_cast<std::uint64_t>(settings.inputRectOrigin[0]) + settings.rectSize[0] > settings.resourceSize[0] ||
        static_cast<std::uint64_t>(settings.inputRectOrigin[1]) + settings.rectSize[1] > settings.resourceSize[1] ||
        static_cast<std::uint64_t>(settings.outputRectOrigin[0]) + settings.rectSize[0] > settings.resourceSize[0] ||
        static_cast<std::uint64_t>(settings.outputRectOrigin[1]) + settings.rectSize[1] > settings.resourceSize[1]) {
        return false;
    }
    // This proof configuration deliberately omits viewport offsets, optional
    // history-confidence and disocclusion-mix inputs.
    if (settings.inputRectOrigin[0] != 0U || settings.inputRectOrigin[1] != 0U || settings.outputRectOrigin[0] != 0U ||
        settings.outputRectOrigin[1] != 0U || settings.isHistoryConfidenceAvailable ||
        settings.isDisocclusionThresholdMixAvailable) {
        return false;
    }
    if (!std::isfinite(settings.viewZScale) || settings.viewZScale <= 0.0F || !std::isfinite(settings.denoisingRange) ||
        settings.denoisingRange <= 0.0F || !std::isfinite(settings.disocclusionThreshold) ||
        settings.disocclusionThreshold <= 0.0F || !std::isfinite(settings.disocclusionThresholdAlternate) ||
        settings.disocclusionThresholdAlternate <= 0.0F || !std::isfinite(settings.timeDeltaBetweenFrames) ||
        settings.timeDeltaBetweenFrames < 0.0F || !std::isfinite(settings.splitScreen) || settings.splitScreen < 0.0F ||
        settings.splitScreen > 1.0F) {
        return false;
    }
    if (!settings.isMotionVectorInWorldSpace &&
        (settings.motionVectorScale[0] == 0.0F || settings.motionVectorScale[1] == 0.0F)) {
        return false;
    }
    for (float value : settings.motionVectorScale) {
        if (!std::isfinite(value)) {
            return false;
        }
    }
    for (float value : settings.motionVectorBias) {
        if (!std::isfinite(value)) {
            return false;
        }
    }
    for (float value : settings.cameraJitter) {
        if (!std::isfinite(value) || value < -0.5F || value > 0.5F) {
            return false;
        }
    }
    for (float value : settings.cameraJitterPrev) {
        if (!std::isfinite(value) || value < -0.5F || value > 0.5F) {
            return false;
        }
    }
    for (const float* matrix : {settings.viewToClipMatrix,
                                settings.viewToClipMatrixPrev,
                                settings.worldToViewMatrix,
                                settings.worldToViewMatrixPrev,
                                settings.worldPrevToWorldMatrix}) {
        for (std::size_t i = 0; i < 16; ++i) {
            if (!std::isfinite(matrix[i])) {
                return false;
            }
        }
    }
    switch (settings.accumulationMode) {
    case nrd::AccumulationMode::CONTINUE:
    case nrd::AccumulationMode::RESTART:
    case nrd::AccumulationMode::CLEAR_AND_RESTART:
        break;
    default:
        return false;
    }
    return true;
}

std::expected<NrdDispatchPlan, nrd::Result> NrdAdapter::planFrame(const nrd::CommonSettings& settings,
                                                                  nrd::Identifier identifier) noexcept {
    if (!isValid() || identifier != kRelaxDiffuseSpecular || !validCommonSettings(settings)) {
        return std::unexpected(nrd::Result::INVALID_ARGUMENT);
    }
    if (m_hasPlannedFrame && settings.accumulationMode == nrd::AccumulationMode::CONTINUE &&
        (m_lastFrameIndex == std::numeric_limits<std::uint32_t>::max() ||
         settings.frameIndex != m_lastFrameIndex + 1U)) {
        return std::unexpected(nrd::Result::INVALID_ARGUMENT);
    }

    nrd::Result result = nrd::SetCommonSettings(*m_instance, settings);
    if (result == nrd::Result::SUCCESS) {
        result = nrd::SetDenoiserSettings(*m_instance, identifier, &m_relaxSettings);
    }

    const nrd::DispatchDesc* dispatches = nullptr;
    std::uint32_t dispatchCount = 0;
    if (result == nrd::Result::SUCCESS) {
        result = nrd::GetComputeDispatches(*m_instance, &identifier, 1U, dispatches, dispatchCount);
    }
    if (result != nrd::Result::SUCCESS) {
        m_failed = true;
        return std::unexpected(result);
    }
    if (dispatches == nullptr || dispatchCount == 0U) {
        m_failed = true;
        return std::unexpected(nrd::Result::FAILURE);
    }

    const nrd::InstanceDesc* desc = instanceDesc();
    if (!validInstanceDesc(desc)) {
        m_failed = true;
        return std::unexpected(nrd::Result::FAILURE);
    }
    for (std::uint32_t i = 0; i < dispatchCount; ++i) {
        const nrd::DispatchDesc& dispatch = dispatches[i];
        if (dispatch.pipelineIndex >= desc->pipelinesNum || dispatch.gridWidth == 0U || dispatch.gridHeight == 0U ||
            (dispatch.resourcesNum != 0U && dispatch.resources == nullptr) ||
            dispatch.constantBufferDataSize > desc->constantBufferMaxDataSize ||
            (dispatch.constantBufferDataSize != 0U && dispatch.constantBufferData == nullptr)) {
            m_failed = true;
            return std::unexpected(nrd::Result::FAILURE);
        }
    }

    m_hasPlannedFrame = true;
    m_lastFrameIndex = settings.frameIndex;
    return NrdDispatchPlan{.dispatches = dispatches, .dispatchCount = dispatchCount};
}

bool NrdAdapter::hasRequiredVulkanCapabilities(const DeviceContext& ctx) noexcept {
    if (!ctx.isValid() || ctx.physicalDevice == VK_NULL_HANDLE || !ctx.shaderStorageImageWriteWithoutFormatSupported ||
        vkGetPhysicalDeviceFormatProperties == nullptr) {
        return false;
    }

    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(ctx.physicalDevice, kNrdNormalRoughnessVulkanFormat, &properties);
    constexpr VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
    return (properties.optimalTilingFeatures & required) == required;
}

} // namespace harmonia::pipeline
