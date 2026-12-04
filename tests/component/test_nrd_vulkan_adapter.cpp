// Native Vulkan NRD execution tests. Every input image is an explicit synthetic
// adapter fixture, never renderer/OpenPBR/Blender evidence.

#include <volk/volk.h>

#include <OpenImageIO/half.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <expected>
#include <gtest/gtest.h>
#include <iostream>
#include <string_view>
#include <utility>
#include <vector>

#include "fixtures/VulkanFaultScope.hpp"
#include "fixtures/VulkanTestFixture.hpp"
#include "harmonia/core/Buffer.hpp"
#include "harmonia/core/CommandPool.hpp"
#include "harmonia/core/Image.hpp"
#include "harmonia/pipeline/NrdVulkanAdapter.hpp"

namespace {

using harmonia::core::Buffer;
using harmonia::core::CommandPool;
using harmonia::core::Image;
using harmonia::pipeline::NrdAdapter;
using harmonia::pipeline::NrdDispatchPlan;
using harmonia::pipeline::NrdVulkanAdapter;

constexpr VkExtent2D kExtent{16U, 16U};
constexpr std::array<float, 4> kOutputSentinel{-42.0F, -43.0F, -44.0F, -45.0F};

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
    settings.resourceSize[0] = settings.resourceSizePrev[0] = kExtent.width;
    settings.resourceSize[1] = settings.resourceSizePrev[1] = kExtent.height;
    settings.rectSize[0] = settings.rectSizePrev[0] = kExtent.width;
    settings.rectSize[1] = settings.rectSizePrev[1] = kExtent.height;
    settings.denoisingRange = farZ;
    settings.motionVectorScale[2] = 1.0F;              // 2.5D motion, not a 2D-only substitution
    settings.timeDeltaBetweenFrames = 1000.0F / 60.0F; // independent plans must not depend on wall-clock timers
    settings.frameIndex = 0;
    settings.accumulationMode = nrd::AccumulationMode::CONTINUE;
    return settings;
}

struct SyntheticImages {
    enum Slot : std::size_t {
        motion = 0,
        normalRoughness,
        viewZ,
        diffuseInput,
        specularInput,
        diffuseOutput,
        specularOutput,
        count,
    };

    std::array<Image, count> images;

    [[nodiscard]] NrdVulkanAdapter::Images view() const noexcept {
        return {.motion = &images[motion],
                .normalRoughness = &images[normalRoughness],
                .viewZ = &images[viewZ],
                .diffuseInput = &images[diffuseInput],
                .specularInput = &images[specularInput],
                .diffuseOutput = &images[diffuseOutput],
                .specularOutput = &images[specularOutput]};
    }

    [[nodiscard]] static std::expected<SyntheticImages, VkResult> create(const harmonia::DeviceContext& ctx,
                                                                         const CommandPool& pool) {
        constexpr std::array formats{
            VK_FORMAT_R16G16B16A16_SFLOAT,
            harmonia::pipeline::kNrdNormalRoughnessVulkanFormat,
            VK_FORMAT_R32_SFLOAT,
            VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_FORMAT_R16G16B16A16_SFLOAT,
        };
        constexpr std::array names{"test.nrd.motion",
                                   "test.nrd.normal",
                                   "test.nrd.viewz",
                                   "test.nrd.diffuse.input",
                                   "test.nrd.specular.input",
                                   "test.nrd.diffuse.output",
                                   "test.nrd.specular.output"};
        // +Z normal with linear roughness 0.25 in NRD's R10 encoding, zero
        // motion, one-unit view depth, and finite radiance/hit distances.
        constexpr std::array clears{
            VkClearColorValue{.float32 = {0.0F, 0.0F, 0.0F, 0.0F}},
            VkClearColorValue{.float32 = {0.5F, 0.5F, 0.625F, 0.0F}},
            VkClearColorValue{.float32 = {1.0F, 0.0F, 0.0F, 0.0F}},
            VkClearColorValue{.float32 = {0.25F, 0.5F, 0.75F, 1.0F}},
            VkClearColorValue{.float32 = {0.5F, 0.25F, 0.125F, 2.0F}},
            VkClearColorValue{
                .float32 = {kOutputSentinel[0], kOutputSentinel[1], kOutputSentinel[2], kOutputSentinel[3]}},
            VkClearColorValue{
                .float32 = {kOutputSentinel[0], kOutputSentinel[1], kOutputSentinel[2], kOutputSentinel[3]}},
        };

        SyntheticImages fixture;
        auto cmd = pool.beginOneShot();
        if (!cmd) {
            return std::unexpected(cmd.error());
        }
        for (std::size_t i = 0; i < fixture.images.size(); ++i) {
            auto image = Image::create(ctx,
                                       kExtent,
                                       formats[i],
                                       VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
                                           VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                       VK_IMAGE_ASPECT_COLOR_BIT,
                                       names[i]);
            if (!image) {
                static_cast<void>(pool.endOneShot(*cmd));
                return std::unexpected(image.error());
            }
            fixture.images[i] = std::move(*image);
            fixture.images[i].transition(*cmd,
                                         VK_IMAGE_LAYOUT_UNDEFINED,
                                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                         VK_PIPELINE_STAGE_2_NONE,
                                         0,
                                         VK_PIPELINE_STAGE_2_CLEAR_BIT,
                                         VK_ACCESS_2_TRANSFER_WRITE_BIT);
            const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(
                *cmd, fixture.images[i].handle(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clears[i], 1, &range);
            fixture.images[i].transition(*cmd,
                                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                         VK_IMAGE_LAYOUT_GENERAL,
                                         VK_PIPELINE_STAGE_2_CLEAR_BIT,
                                         VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                         VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
        }
        if (const VkResult result = pool.endOneShot(*cmd); result != VK_SUCCESS) {
            return std::unexpected(result);
        }
        return fixture;
    }
};

std::expected<std::vector<std::uint16_t>, VkResult>
readRgba16(const harmonia::DeviceContext& ctx, CommandPool& pool, Image& image) {
    constexpr VkDeviceSize byteCount = kExtent.width * kExtent.height * sizeof(std::uint16_t) * 4U;
    auto readback = Buffer::create(
        ctx, byteCount, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VMA_MEMORY_USAGE_GPU_TO_CPU, "test.nrd.readback");
    if (!readback) {
        return std::unexpected(readback.error());
    }
    auto cmd = pool.beginOneShot();
    if (!cmd) {
        return std::unexpected(cmd.error());
    }
    image.transition(*cmd,
                     VK_IMAGE_LAYOUT_GENERAL,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                     VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                     VK_PIPELINE_STAGE_2_COPY_BIT,
                     VK_ACCESS_2_TRANSFER_READ_BIT);
    const VkBufferImageCopy copy{
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageOffset = {0, 0, 0},
        .imageExtent = {kExtent.width, kExtent.height, 1},
    };
    vkCmdCopyImageToBuffer(*cmd, image.handle(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback->handle(), 1, &copy);
    image.transition(*cmd,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_IMAGE_LAYOUT_GENERAL,
                     VK_PIPELINE_STAGE_2_COPY_BIT,
                     VK_ACCESS_2_TRANSFER_READ_BIT,
                     VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                     VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    if (const VkResult result = pool.endOneShot(*cmd); result != VK_SUCCESS) {
        return std::unexpected(result);
    }
    std::vector<std::uint16_t> pixels(kExtent.width * kExtent.height * 4U);
    if (const VkResult result = readback->readData(pixels.data(), byteCount); result != VK_SUCCESS) {
        return std::unexpected(result);
    }
    return pixels;
}

void expectFiniteNonSentinel(const std::vector<std::uint16_t>& pixels) {
    bool changed = false;
    ASSERT_EQ(pixels.size(), kExtent.width * kExtent.height * 4U);
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        Imath::half value;
        value.setBits(pixels[i]);
        const float converted = value;
        EXPECT_TRUE(std::isfinite(converted)) << "half channel " << i;
        changed |= std::fabs(converted - kOutputSentinel[i % 4]) > 0.001F;
    }
    EXPECT_TRUE(changed) << "real ReLAX execution must replace the output sentinel";
}

void expectSameIndependentPlan(const NrdDispatchPlan& expected, const NrdVulkanAdapter::ExecutionReceipt& actual) {
    ASSERT_EQ(actual.plan.dispatchCount, expected.dispatchCount);
    std::uint32_t expectedUploads = 0;
    std::uint32_t expectedBytes = 0;
    for (std::uint32_t i = 0; i < expected.dispatchCount; ++i) {
        const nrd::DispatchDesc& reference = expected.dispatches[i];
        const nrd::DispatchDesc& executed = actual.plan.dispatches[i];
        EXPECT_EQ(executed.pipelineIndex, reference.pipelineIndex) << i;
        EXPECT_EQ(executed.gridWidth, reference.gridWidth) << i;
        EXPECT_EQ(executed.gridHeight, reference.gridHeight) << i;
        ASSERT_EQ(executed.resourcesNum, reference.resourcesNum) << i;
        for (std::uint32_t r = 0; r < reference.resourcesNum; ++r) {
            EXPECT_EQ(executed.resources[r].descriptorType, reference.resources[r].descriptorType) << i << ':' << r;
            EXPECT_EQ(executed.resources[r].type, reference.resources[r].type) << i << ':' << r;
            EXPECT_EQ(executed.resources[r].indexInPool, reference.resources[r].indexInPool) << i << ':' << r;
        }
        ASSERT_EQ(executed.constantBufferDataSize, reference.constantBufferDataSize) << i;
        EXPECT_EQ(executed.constantBufferDataMatchesPreviousDispatch,
                  reference.constantBufferDataMatchesPreviousDispatch)
            << i;
        if (reference.constantBufferDataSize != 0U) {
            ASSERT_NE(reference.constantBufferData, nullptr);
            ASSERT_NE(executed.constantBufferData, nullptr);
            EXPECT_EQ(std::memcmp(
                          executed.constantBufferData, reference.constantBufferData, reference.constantBufferDataSize),
                      0)
                << i;
            if (!reference.constantBufferDataMatchesPreviousDispatch) {
                ++expectedUploads;
                expectedBytes += reference.constantBufferDataSize;
            }
        }
    }
    EXPECT_EQ(actual.constantUploadCount, expectedUploads);
    EXPECT_EQ(actual.constantBytesUploaded, expectedBytes);
    EXPECT_GT(actual.imageBarrierCount, 0U);
}

class NrdVulkanAdapterFixture : public VulkanFixture {};

} // namespace

TEST_F(NrdVulkanAdapterFixture, CreatesDeclaredResourcesAndChecksCapabilities) {
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(deviceCtx().physicalDevice, &properties);
    std::cout << "NRD_TEST_GPU=" << properties.deviceName << " api=" << VK_API_VERSION_MAJOR(properties.apiVersion)
              << '.' << VK_API_VERSION_MINOR(properties.apiVersion) << '.'
              << VK_API_VERSION_PATCH(properties.apiVersion) << '\n';
    ASSERT_TRUE(NrdAdapter::hasRequiredVulkanCapabilities(deviceCtx()));

    auto adapter = NrdVulkanAdapter::create(deviceCtx(), kExtent);
    ASSERT_TRUE(adapter.has_value()) << static_cast<int>(adapter.error());
    EXPECT_TRUE(adapter->isValid());
    EXPECT_EQ(adapter->status(), harmonia::pipeline::NrdVulkanAdapterStatus::IsolatedSynchronousExecution);
    const auto* host = adapter->hostAdapter();
    ASSERT_NE(host, nullptr);
    const auto* desc = host->instanceDesc();
    ASSERT_NE(desc, nullptr);
    const auto resources = adapter->resourceReceipt();
    std::cout << "NRD_TEST_RESOURCES pipelines=" << resources.pipelineCount
              << " permanent=" << resources.permanentImageCount << " transient=" << resources.transientImageCount
              << " samplers=" << resources.samplerCount << " descriptor_sets=" << resources.descriptorSetCapacity
              << " constant_bytes=" << resources.constantBufferSize << " constant_stride=" << resources.constantStride
              << '\n';
    EXPECT_EQ(resources.pipelineCount, desc->pipelinesNum);
    EXPECT_EQ(resources.pipelineCount, 15U);
    EXPECT_EQ(resources.permanentImageCount, desc->permanentPoolSize);
    EXPECT_EQ(resources.permanentImageCount, 10U);
    EXPECT_EQ(resources.transientImageCount, desc->transientPoolSize);
    EXPECT_EQ(resources.transientImageCount, 7U);
    EXPECT_EQ(resources.samplerCount, desc->samplersNum);
    EXPECT_EQ(resources.descriptorSetCapacity, desc->descriptorPoolDesc.setsMaxNum);
    EXPECT_GE(resources.constantBufferSize, desc->constantBufferMaxDataSize);
    EXPECT_GE(resources.constantStride, desc->constantBufferMaxDataSize);
    const VkDeviceSize alignment = std::max<VkDeviceSize>(properties.limits.minUniformBufferOffsetAlignment, 1U);
    EXPECT_EQ(resources.constantStride % alignment, 0U);
    EXPECT_EQ(adapter->executionCount(), 0U);

    auto invalidContext = NrdVulkanAdapter::create(harmonia::DeviceContext{}, kExtent);
    ASSERT_FALSE(invalidContext.has_value());
    EXPECT_EQ(invalidContext.error(), VK_ERROR_INITIALIZATION_FAILED);
    harmonia::DeviceContext missingFeature = deviceCtx();
    missingFeature.shaderStorageImageWriteWithoutFormatSupported = false;
    auto missingFeatureResult = NrdVulkanAdapter::create(missingFeature, kExtent);
    ASSERT_FALSE(missingFeatureResult.has_value());
    EXPECT_EQ(missingFeatureResult.error(), VK_ERROR_FEATURE_NOT_PRESENT);
}

TEST_F(NrdVulkanAdapterFixture, ExecutesFirstContinuedAndClearRestartWithIndependentPlans) {
    auto fixture = SyntheticImages::create(deviceCtx(), commandPool());
    ASSERT_TRUE(fixture.has_value()) << static_cast<int>(fixture.error());
    auto adapter = NrdVulkanAdapter::create(deviceCtx(), kExtent);
    ASSERT_TRUE(adapter.has_value()) << static_cast<int>(adapter.error());
    auto reference = NrdAdapter::create();
    ASSERT_TRUE(reference.has_value());
    nrd::CommonSettings settings = validCommonSettings();

    for (std::uint32_t frame = 0; frame < 3; ++frame) {
        settings.frameIndex = frame;
        settings.accumulationMode =
            frame == 2 ? nrd::AccumulationMode::CLEAR_AND_RESTART : nrd::AccumulationMode::CONTINUE;
        auto expected = reference->planFrame(settings);
        ASSERT_TRUE(expected.has_value()) << frame;
        auto executed = adapter->execute(commandPool(), fixture->view(), settings);
        ASSERT_TRUE(executed.has_value()) << "frame=" << frame << " VkResult=" << static_cast<int>(executed.error());
        expectSameIndependentPlan(*expected, *executed);
        std::cout << "NRD_TEST_FRAME frame=" << frame << " dispatches=" << executed->plan.dispatchCount
                  << " constant_uploads=" << executed->constantUploadCount
                  << " constant_bytes=" << executed->constantBytesUploaded
                  << " image_barriers=" << executed->imageBarrierCount << '\n';
        EXPECT_EQ(executed->executionIndex, frame + 1U);
        if (frame == 1) {
            EXPECT_LT(executed->plan.dispatchCount, 30U);
        }
        auto diffuse = readRgba16(deviceCtx(), commandPool(), fixture->images[SyntheticImages::diffuseOutput]);
        auto specular = readRgba16(deviceCtx(), commandPool(), fixture->images[SyntheticImages::specularOutput]);
        ASSERT_TRUE(diffuse.has_value()) << static_cast<int>(diffuse.error());
        ASSERT_TRUE(specular.has_value()) << static_cast<int>(specular.error());
        expectFiniteNonSentinel(*diffuse);
        expectFiniteNonSentinel(*specular);
        std::cout << "NRD_TEST_READBACK frame=" << frame << " diffuse_channels=" << diffuse->size()
                  << " specular_channels=" << specular->size() << " finite=true sentinel_replaced=true\n";
    }
}

TEST_F(NrdVulkanAdapterFixture, RejectsMissingInputsAndMalformedSettingsBeforeSubmission) {
    auto fixture = SyntheticImages::create(deviceCtx(), commandPool());
    ASSERT_TRUE(fixture.has_value());
    auto adapter = NrdVulkanAdapter::create(deviceCtx(), kExtent);
    ASSERT_TRUE(adapter.has_value());
    auto images = fixture->view();
    images.motion = nullptr;
    auto missingInput = adapter->execute(commandPool(), images, validCommonSettings());
    ASSERT_FALSE(missingInput.has_value());
    EXPECT_EQ(missingInput.error(), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(adapter->executionCount(), 0U);

    images = fixture->view();
    auto settings = validCommonSettings();
    settings.resourceSize[0] = 0;
    auto malformed = adapter->execute(commandPool(), images, settings);
    ASSERT_FALSE(malformed.has_value());
    EXPECT_EQ(malformed.error(), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(adapter->executionCount(), 0U);

    settings = validCommonSettings();
    settings.resourceSize[0] = settings.resourceSizePrev[0] = kExtent.width / 2U;
    settings.rectSize[0] = settings.rectSizePrev[0] = kExtent.width / 2U;
    auto wrongExtent = adapter->execute(commandPool(), images, settings);
    ASSERT_FALSE(wrongExtent.has_value());
    EXPECT_EQ(wrongExtent.error(), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(adapter->executionCount(), 0U);

    settings = validCommonSettings();
    settings.motionVectorScale[2] = 0.0F;
    auto twoDOnly = adapter->execute(commandPool(), images, settings);
    ASSERT_FALSE(twoDOnly.has_value());
    EXPECT_EQ(twoDOnly.error(), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(adapter->executionCount(), 0U);
    ASSERT_TRUE(adapter->isValid());

    auto valid = adapter->execute(commandPool(), images, validCommonSettings());
    ASSERT_TRUE(valid.has_value());
    EXPECT_EQ(adapter->executionCount(), 1U);
}

TEST_F(NrdVulkanAdapterFixture, RequiredFormatFailurePreventsCreation) {
    VulkanFaultScope faults;
    faults.unsupportedFormat = VK_FORMAT_R32_SFLOAT;
    faults.arm();
    auto adapter = NrdVulkanAdapter::create(deviceCtx(), kExtent);
    ASSERT_FALSE(adapter.has_value());
    EXPECT_EQ(adapter.error(), VK_ERROR_FORMAT_NOT_SUPPORTED);
    EXPECT_TRUE(faults.formatInjected);
    EXPECT_FALSE(faults.unsafeResourceDestruction);
}

TEST_F(NrdVulkanAdapterFixture, PipelineCreationFailureDoesNotReturnAnAdapter) {
    VulkanFaultScope faults;
    faults.failComputeOnce = true;
    faults.arm();
    auto adapter = NrdVulkanAdapter::create(deviceCtx(), kExtent);
    ASSERT_FALSE(adapter.has_value());
    EXPECT_EQ(adapter.error(), VK_ERROR_OUT_OF_DEVICE_MEMORY);
    EXPECT_TRUE(faults.computeInjected);
    EXPECT_FALSE(faults.unsafeResourceDestruction);
}

TEST_F(NrdVulkanAdapterFixture, SubmitAndWaitFailuresQuiesceAndPoisonExecution) {
    for (const bool failWait : {false, true}) {
        auto fixture = SyntheticImages::create(deviceCtx(), commandPool());
        ASSERT_TRUE(fixture.has_value());
        auto adapter = NrdVulkanAdapter::create(deviceCtx(), kExtent);
        ASSERT_TRUE(adapter.has_value());
        VulkanFaultScope faults;
        faults.failSubmitOnce = !failWait;
        faults.failWaitOnce = failWait;
        faults.arm();
        auto result = adapter->execute(commandPool(), fixture->view(), validCommonSettings());
        ASSERT_FALSE(result.has_value());
        EXPECT_EQ(result.error(), VK_ERROR_OUT_OF_HOST_MEMORY);
        EXPECT_EQ(faults.submitInjected, !failWait);
        EXPECT_EQ(faults.waitInjected, failWait);
        EXPECT_TRUE(faults.retiredBySubject);
        EXPECT_FALSE(faults.unsafeSemaphoreDestruction);
        EXPECT_FALSE(faults.unsafeCommandFree);
        EXPECT_FALSE(faults.unsafeResourceDestruction);
        EXPECT_FALSE(adapter->isValid());
        auto poisoned = adapter->execute(commandPool(), fixture->view(), validCommonSettings());
        ASSERT_FALSE(poisoned.has_value());
        EXPECT_EQ(poisoned.error(), VK_ERROR_INITIALIZATION_FAILED);
        adapter->reset();
        adapter->reset();
        EXPECT_FALSE(adapter->isValid());
    }
}
