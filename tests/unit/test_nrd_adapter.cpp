#include <algorithm>
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "harmonia/pipeline/NrdAdapter.hpp"
#include "harmonia/vulkan_init/Capabilities.hpp"

namespace {

using harmonia::pipeline::NrdAdapter;
using harmonia::pipeline::NrdAdapterStatus;

nrd::CommonSettings validCommonSettings() {
    nrd::CommonSettings settings{};
    constexpr float nearZ = 0.1F;
    constexpr float farZ = 100.0F;
    constexpr float projection[16] = {1.0F,
                                      0.0F,
                                      0.0F,
                                      0.0F,
                                      0.0F,
                                      1.0F,
                                      0.0F,
                                      0.0F,
                                      0.0F,
                                      0.0F,
                                      farZ / (nearZ - farZ),
                                      -1.0F,
                                      0.0F,
                                      0.0F,
                                      (nearZ * farZ) / (nearZ - farZ),
                                      0.0F};
    constexpr float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    std::copy_n(projection, 16, settings.viewToClipMatrix);
    std::copy_n(projection, 16, settings.viewToClipMatrixPrev);
    std::copy_n(identity, 16, settings.worldToViewMatrix);
    std::copy_n(identity, 16, settings.worldToViewMatrixPrev);
    settings.motionVectorScale[0] = 1.0F;
    settings.motionVectorScale[1] = 1.0F;
    settings.motionVectorScale[2] = 1.0F;
    settings.resourceSize[0] = settings.resourceSizePrev[0] = 64;
    settings.resourceSize[1] = settings.resourceSizePrev[1] = 64;
    settings.rectSize[0] = settings.rectSizePrev[0] = 64;
    settings.rectSize[1] = settings.rectSizePrev[1] = 64;
    settings.denoisingRange = farZ;
    settings.frameIndex = 0;
    settings.accumulationMode = nrd::AccumulationMode::CONTINUE;
    return settings;
}

bool isClear(const nrd::DispatchDesc& dispatch) {
    return dispatch.name != nullptr && std::string_view(dispatch.name).starts_with("Clear");
}

bool named(const nrd::DispatchDesc& dispatch, std::string_view part) {
    return dispatch.name != nullptr && std::string_view(dispatch.name).find(part) != std::string_view::npos;
}

struct PlanSummary {
    std::uint32_t clears = 0;
    bool reconstruction = false;
    bool temporal = false;
    bool atrous = false;
    std::uint32_t resourcesMask = 0;
};

std::uint32_t mandatoryResourceBit(nrd::ResourceType type) {
    switch (type) {
    case nrd::ResourceType::IN_MV:
        return 1U << 0;
    case nrd::ResourceType::IN_NORMAL_ROUGHNESS:
        return 1U << 1;
    case nrd::ResourceType::IN_VIEWZ:
        return 1U << 2;
    case nrd::ResourceType::IN_DIFF_RADIANCE_HITDIST:
        return 1U << 3;
    case nrd::ResourceType::IN_SPEC_RADIANCE_HITDIST:
        return 1U << 4;
    case nrd::ResourceType::OUT_DIFF_RADIANCE_HITDIST:
        return 1U << 5;
    case nrd::ResourceType::OUT_SPEC_RADIANCE_HITDIST:
        return 1U << 6;
    default:
        return 0;
    }
}

PlanSummary expectValidPlan(const NrdAdapter& adapter, const harmonia::pipeline::NrdDispatchPlan& plan) {
    const nrd::InstanceDesc* desc = adapter.instanceDesc();
    EXPECT_NE(desc, nullptr);
    EXPECT_NE(plan.dispatches, nullptr);
    EXPECT_NE(plan.dispatchCount, 0U);

    PlanSummary summary{};
    for (std::uint32_t i = 0; i < plan.dispatchCount; ++i) {
        const nrd::DispatchDesc& dispatch = plan.dispatches[i];
        EXPECT_LT(dispatch.pipelineIndex, desc->pipelinesNum);
        EXPECT_NE(dispatch.gridWidth, 0U);
        EXPECT_NE(dispatch.gridHeight, 0U);
        EXPECT_EQ(dispatch.identifier, NrdAdapter::kRelaxDiffuseSpecular);
        EXPECT_LE(dispatch.constantBufferDataSize, desc->constantBufferMaxDataSize);
        if (!isClear(dispatch)) {
            EXPECT_EQ(dispatch.constantBufferDataSize, desc->constantBufferMaxDataSize);
        }
        if (dispatch.constantBufferDataSize != 0U) {
            EXPECT_NE(dispatch.constantBufferData, nullptr);
        }
        if (dispatch.resourcesNum != 0U) {
            EXPECT_NE(dispatch.resources, nullptr);
        }
        for (std::uint32_t r = 0; r < dispatch.resourcesNum; ++r) {
            summary.resourcesMask |= mandatoryResourceBit(dispatch.resources[r].type);
        }
        summary.clears += isClear(dispatch) ? 1U : 0U;
        summary.reconstruction |= named(dispatch, "Hit distance reconstruction");
        summary.temporal |= named(dispatch, "Temporal accumulation");
        summary.atrous |= named(dispatch, "A-trous");
    }
    return summary;
}

} // namespace

TEST(NrdAdapter, CreatesRealPinnedRelaxInstanceAndResourceDescriptions) {
    auto adapter = NrdAdapter::create();
    ASSERT_TRUE(adapter.has_value());
    EXPECT_TRUE(adapter->isValid());
    EXPECT_EQ(adapter->status(), NrdAdapterStatus::HostPlanningOnly);

    const nrd::LibraryDesc* library = NrdAdapter::libraryDesc();
    ASSERT_NE(library, nullptr);
    EXPECT_EQ(library->versionMajor, 4U);
    EXPECT_EQ(library->versionMinor, 18U);
    EXPECT_EQ(library->versionBuild, 0U);
    EXPECT_EQ(library->normalEncoding, nrd::NormalEncoding::R10_G10_B10_A2_UNORM);
    EXPECT_EQ(library->roughnessEncoding, nrd::RoughnessEncoding::LINEAR);
    EXPECT_EQ(library->spirvBindingOffsets.samplerOffset, 0U);
    EXPECT_EQ(library->spirvBindingOffsets.textureOffset, 20U);
    EXPECT_EQ(library->spirvBindingOffsets.constantBufferOffset, 2U);
    EXPECT_EQ(library->spirvBindingOffsets.storageTextureAndBufferOffset, 3U);

    const nrd::InstanceDesc* desc = adapter->instanceDesc();
    ASSERT_NE(desc, nullptr);
    EXPECT_EQ(desc->pipelinesNum, 15U);
    EXPECT_EQ(desc->permanentPoolSize, 10U);
    EXPECT_EQ(desc->transientPoolSize, 7U);
    EXPECT_EQ(desc->constantBufferMaxDataSize, 752U);
    EXPECT_EQ(desc->samplersNum, 2U);
    EXPECT_STREQ(desc->shaderEntryPoint, "main");
    EXPECT_EQ(desc->resourcesSpaceIndex, 0U);
    EXPECT_EQ(desc->constantBufferAndSamplersSpaceIndex, 1U);

    ASSERT_NE(desc->permanentPool, nullptr);
    ASSERT_NE(desc->transientPool, nullptr);
    ASSERT_NE(desc->pipelines, nullptr);
    for (std::uint32_t i = 0; i < desc->pipelinesNum; ++i) {
        const nrd::PipelineDesc& pipeline = desc->pipelines[i];
        ASSERT_NE(pipeline.computeShaderSPIRV.bytecode, nullptr) << i;
        ASSERT_GE(pipeline.computeShaderSPIRV.size, 4U) << i;
        EXPECT_EQ(static_cast<const std::uint32_t*>(pipeline.computeShaderSPIRV.bytecode)[0], 0x07230203U) << i;
        EXPECT_EQ(pipeline.computeShaderDXBC.bytecode, nullptr) << i;
        EXPECT_EQ(pipeline.computeShaderDXIL.bytecode, nullptr) << i;
    }

    EXPECT_EQ(adapter->relaxSettings().checkerboardMode, nrd::CheckerboardMode::OFF);
    EXPECT_EQ(adapter->relaxSettings().hitDistanceReconstructionMode, nrd::HitDistanceReconstructionMode::AREA_3X3);
    EXPECT_FALSE(adapter->relaxSettings().enableAntiFirefly);

    // Invalid/default Vulkan state fails the compatibility predicate without a Vulkan call.
    EXPECT_FALSE(NrdAdapter::hasRequiredVulkanCapabilities(harmonia::DeviceContext{}));
}

TEST(NrdAdapter, PlansFirstContinuedAndClearRestartFramesThroughRealNrd) {
    auto adapter = NrdAdapter::create();
    ASSERT_TRUE(adapter.has_value());
    nrd::CommonSettings settings = validCommonSettings();

    auto first = adapter->planFrame(settings);
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(first->dispatchCount, 30U);
    const PlanSummary firstSummary = expectValidPlan(*adapter, *first);
    EXPECT_EQ(firstSummary.clears, 19U);
    EXPECT_EQ(firstSummary.resourcesMask, 0x7fU);
    EXPECT_TRUE(firstSummary.reconstruction && firstSummary.temporal && firstSummary.atrous);

    settings.frameIndex = 1;
    auto continued = adapter->planFrame(settings);
    ASSERT_TRUE(continued.has_value());
    EXPECT_EQ(continued->dispatchCount, 11U);
    const PlanSummary continuedSummary = expectValidPlan(*adapter, *continued);
    EXPECT_EQ(continuedSummary.clears, 0U);
    EXPECT_TRUE(continuedSummary.reconstruction && continuedSummary.temporal && continuedSummary.atrous);

    settings.frameIndex = 2;
    settings.accumulationMode = nrd::AccumulationMode::CLEAR_AND_RESTART;
    auto reset = adapter->planFrame(settings);
    ASSERT_TRUE(reset.has_value());
    EXPECT_EQ(reset->dispatchCount, 30U);
    EXPECT_EQ(expectValidPlan(*adapter, *reset).clears, firstSummary.clears);
}

TEST(NrdAdapter, RejectsInvalidIdentifierArgumentsAndFrameSequence) {
    auto adapter = NrdAdapter::create();
    ASSERT_TRUE(adapter.has_value());
    nrd::CommonSettings settings = validCommonSettings();

    auto wrongIdentifier = adapter->planFrame(settings, NrdAdapter::kRelaxDiffuseSpecular + 1U);
    ASSERT_FALSE(wrongIdentifier.has_value());
    EXPECT_EQ(wrongIdentifier.error(), nrd::Result::INVALID_ARGUMENT);

    settings.resourceSize[0] = 0;
    auto invalidSettings = adapter->planFrame(settings);
    ASSERT_FALSE(invalidSettings.has_value());
    EXPECT_EQ(invalidSettings.error(), nrd::Result::INVALID_ARGUMENT);

    settings = validCommonSettings();
    ASSERT_TRUE(adapter->planFrame(settings).has_value());
    settings.frameIndex = 2;
    auto skipped = adapter->planFrame(settings);
    ASSERT_FALSE(skipped.has_value());
    EXPECT_EQ(skipped.error(), nrd::Result::INVALID_ARGUMENT);

    // The rejected calls above are preflight failures and do not fabricate a
    // dispatch or corrupt the next valid continued frame.
    settings.frameIndex = 1;
    auto continued = adapter->planFrame(settings);
    ASSERT_TRUE(continued.has_value());
    EXPECT_EQ(continued->dispatchCount, 11U);
}

TEST(NrdAdapter, MoveResetAndDestructionTransferNativeOwnership) {
    auto source = NrdAdapter::create();
    ASSERT_TRUE(source.has_value());
    nrd::CommonSettings settings = validCommonSettings();

    NrdAdapter moved = std::move(*source);
    EXPECT_FALSE(source->isValid());
    EXPECT_EQ(source->instanceDesc(), nullptr);
    ASSERT_TRUE(moved.isValid());
    ASSERT_TRUE(moved.planFrame(settings).has_value());

    moved.reset();
    EXPECT_FALSE(moved.isValid());
    EXPECT_EQ(moved.instanceDesc(), nullptr);
    auto afterReset = moved.planFrame(settings);
    ASSERT_FALSE(afterReset.has_value());
    EXPECT_EQ(afterReset.error(), nrd::Result::INVALID_ARGUMENT);

    moved.reset(); // reset/destruction are idempotent; no double NRD destruction
}

TEST(NrdAdapter, StorageWriteCapabilityUsesTheProbeResultWithoutVulkan) {
    for (const VkBool32 supported : {VK_FALSE, VK_TRUE}) {
        harmonia::vulkan_init::SupportedFeatures supportedFeatures{};
        supportedFeatures.features2.features.shaderStorageImageWriteWithoutFormat = supported;
        harmonia::vulkan_init::EnabledFeatures enabled{};
        const harmonia::vulkan_init::CapabilityFlags capabilities{};
        const std::vector<std::string> noMaintenanceExtensions;
        const void* head = harmonia::vulkan_init::buildEnabledFeatures(
            enabled, supportedFeatures, capabilities, noMaintenanceExtensions);
        EXPECT_NE(head, nullptr);
        EXPECT_EQ(enabled.features2.features.shaderStorageImageWriteWithoutFormat, supported);
    }
}
