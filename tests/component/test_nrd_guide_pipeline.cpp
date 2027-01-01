// Shared NRD guide/composition tests. All physical and NRD-output images are
// explicit synthetic fixtures; none is renderer/OpenPBR/Blender evidence.

#include <volk/volk.h>

#include <OpenImageIO/half.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <gtest/gtest.h>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <span>
#include <string>
#include <vector>

#include "fixtures/VulkanFaultScope.hpp"
#include "fixtures/VulkanTestFixture.hpp"
#include "harmonia/core/Buffer.hpp"
#include "harmonia/core/CommandPool.hpp"
#include "harmonia/core/Image.hpp"
#include "harmonia/pipeline/NrdGuidePipeline.hpp"

namespace {

using harmonia::core::Buffer;
using harmonia::core::CommandPool;
using harmonia::core::Image;
using namespace harmonia::pipeline;

constexpr std::array kDielectricDiff{0.209282892F, 0.398565783F, 0.587848675F};
constexpr std::array kDielectricSpec{0.038472048F, 0.038472048F, 0.038472048F};
constexpr std::array kZeroDiff{0.02F, 0.02F, 0.02F};
constexpr std::array kZeroSpec{0.020179562F, 0.020179562F, 0.020179562F};
constexpr std::array kMetalDiff{0.02F, 0.02F, 0.02F};
constexpr std::array kMetalSpec{0.274630528F, 0.178739893F, 0.082849258F};

DenoisingFrame validFrame() {
    return {.cameraPosition = sm::float3{0.0F, 0.0F, 2.0F},
            .exposure = 1.0F,
            .denoisingRange = 100.0F,
            .unsupportedTransport = NrdUnsupportedTransportPolicy::Error};
}

DenoisingPixel validPixel() {
    DenoisingPixel pixel{};
    pixel.signedWorldNormal = {0.0F, 0.0F, 1.0F};
    pixel.linearRoughness = 0.5F;
    pixel.viewZ = 1.0F;
    pixel.worldPosition = {};
    pixel.albedo = {0.2F, 0.4F, 0.6F};
    pixel.rf0 = {0.04F, 0.04F, 0.04F};
    return pixel;
}

DenoisingPixel backgroundPixel() {
    auto pixel = validPixel();
    pixel.scope = DenoisingScope::Background;
    pixel.signedWorldNormal = {};
    pixel.viewZ = 100.0F;
    pixel.background = {2.0F, 4.0F, 6.0F};
    return pixel;
}

DenoisingPixel unsupportedPixel() {
    auto pixel = backgroundPixel();
    pixel.scope = DenoisingScope::Unsupported;
    pixel.background = {};
    pixel.unsupported = {1.0F, 3.0F, 5.0F};
    return pixel;
}

template <typename T>
std::expected<Image, VkResult> uploadImage(const harmonia::DeviceContext& ctx,
                                           CommandPool& pool,
                                           std::span<const T> texels,
                                           std::size_t pixelCount,
                                           VkFormat format,
                                           std::string_view name) {
    if (texels.empty() || pixelCount == 0U) {
        return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
    }
    const VkExtent2D extent{static_cast<std::uint32_t>(pixelCount), 1U};
    auto image = Image::create(ctx,
                               extent,
                               format,
                               VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                   VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                               VK_IMAGE_ASPECT_COLOR_BIT,
                               name);
    if (!image) {
        return std::unexpected(image.error());
    }
    const VkDeviceSize bytes = texels.size_bytes();
    auto staging = Buffer::create(
        ctx, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VMA_MEMORY_USAGE_AUTO_PREFER_HOST, "test.nrd.guide.upload");
    if (!staging) {
        return std::unexpected(staging.error());
    }
    staging->uploadData(texels.data(), bytes);
    auto cmd = pool.beginOneShot();
    if (!cmd) {
        return std::unexpected(cmd.error());
    }
    image->transition(*cmd,
                      VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_PIPELINE_STAGE_2_NONE,
                      0,
                      VK_PIPELINE_STAGE_2_COPY_BIT,
                      VK_ACCESS_2_TRANSFER_WRITE_BIT);
    const VkBufferImageCopy copy{
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageOffset = {0, 0, 0},
        .imageExtent = {extent.width, 1U, 1U},
    };
    vkCmdCopyBufferToImage(*cmd, staging->handle(), image->handle(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    image->transition(*cmd,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_IMAGE_LAYOUT_GENERAL,
                      VK_PIPELINE_STAGE_2_COPY_BIT,
                      VK_ACCESS_2_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                      VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    if (const VkResult result = pool.endOneShot(*cmd); result != VK_SUCCESS) {
        return std::unexpected(result);
    }
    return image;
}

std::expected<Image, VkResult> uploadRgba16(const harmonia::DeviceContext& ctx,
                                            CommandPool& pool,
                                            std::span<const sm::float4> pixels,
                                            std::string_view name) {
    std::vector<std::uint16_t> halves(pixels.size() * 4U);
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        for (std::size_t c = 0; c < 4; ++c) {
            halves[i * 4 + c] = Imath::half(pixels[i][c]).bits();
        }
    }
    return uploadImage(
        ctx, pool, std::span<const std::uint16_t>(halves), pixels.size(), VK_FORMAT_R16G16B16A16_SFLOAT, name);
}

std::size_t texelSize(VkFormat format) {
    switch (format) {
    case VK_FORMAT_R32_SFLOAT:
    case VK_FORMAT_R32_UINT:
    case VK_FORMAT_R16G16_SFLOAT:
    case harmonia::pipeline::kNrdNormalRoughnessVulkanFormat:
        return 4U;
    case VK_FORMAT_R16G16B16A16_SFLOAT:
        return 8U;
    case VK_FORMAT_R32G32B32A32_SFLOAT:
        return 16U;
    default:
        return 0U;
    }
}

std::expected<std::vector<std::byte>, VkResult>
readImage(const harmonia::DeviceContext& ctx, CommandPool& pool, const Image& image) {
    const std::size_t texelBytes = texelSize(image.format());
    if (texelBytes == 0U) {
        return std::unexpected(VK_ERROR_FORMAT_NOT_SUPPORTED);
    }
    const VkDeviceSize bytes = image.extent().width * image.extent().height * texelBytes;
    auto readback = Buffer::create(
        ctx, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VMA_MEMORY_USAGE_GPU_TO_CPU, "test.nrd.guide.readback");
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
        .imageExtent = {image.extent().width, image.extent().height, 1U},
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
    std::vector<std::byte> data(bytes);
    if (const VkResult result = readback->readData(data.data(), bytes); result != VK_SUCCESS) {
        return std::unexpected(result);
    }
    return data;
}

template <typename T> T readElement(const std::vector<std::byte>& data, std::size_t index) {
    T value{};
    std::memcpy(&value, data.data() + index * sizeof(T), sizeof(T));
    return value;
}

float halfFromBits(std::uint16_t bits) {
    Imath::half value;
    value.setBits(bits);
    return value;
}

sm::float4 half4(const std::array<std::uint16_t, 4>& halves) {
    return {halfFromBits(halves[0]), halfFromBits(halves[1]), halfFromBits(halves[2]), halfFromBits(halves[3])};
}

template <typename T> void expectNear(const T& actual, const T& expected, float tolerance = 1.0e-5F) {
    for (std::size_t i = 0; i < 3; ++i) {
        EXPECT_NEAR(actual[i], expected[i], tolerance) << "channel=" << i;
    }
}

template <typename T>
void expectNear(const T& actual, std::initializer_list<float> expected, float tolerance = 1.0e-5F) {
    ASSERT_EQ(expected.size(), 3U);
    const float* values = expected.begin();
    for (std::size_t i = 0; i < 3; ++i) {
        EXPECT_NEAR(actual[i], values[i], tolerance) << "channel=" << i;
    }
}

void expectHalfNear(const sm::float4& actual, const sm::float4& expected) {
    for (std::size_t i = 0; i < 4; ++i) {
        const float tolerance = std::max(0.002F, std::fabs(expected[i]) * 0.002F);
        EXPECT_NEAR(actual[i], expected[i], tolerance) << "channel=" << i;
    }
}

void expectPackedRoundTripNear(const sm::float4& actual, const sm::float3& diffuse, const sm::float3& specular) {
    for (std::size_t i = 0; i < 3; ++i) {
        const float expected = diffuse[i] + specular[i];
        // Normal FP16 relative rounding is bounded by 2^-11 per demodulated
        // channel; 0.0006 covers both inputs plus subsequent FP32 operations.
        const float tolerance = 1.0e-5F + 0.0006F * (std::fabs(diffuse[i]) + std::fabs(specular[i]));
        EXPECT_NEAR(actual[i], expected, tolerance) << "channel=" << i;
    }
    EXPECT_FLOAT_EQ(actual.w, 0.0F);
}

sm::float4 unpackNormal(std::uint32_t packed) {
    return {static_cast<float>(packed & 0x3ffU) / 1023.0F,
            static_cast<float>((packed >> 10U) & 0x3ffU) / 1023.0F,
            static_cast<float>((packed >> 20U) & 0x3ffU) / 1023.0F,
            static_cast<float>((packed >> 30U) & 0x3U) / 3.0F};
}

struct PhysicalFixture {
    std::array<Image, 12> images;

    [[nodiscard]] DenoisingResources resources() const noexcept {
        return {.signedWorldNormalRoughness = &images[0],
                .viewZMotion = &images[1],
                .worldPosition = &images[2],
                .albedo = &images[3],
                .rf0 = &images[4],
                .diffuse = &images[5],
                .specular = &images[6],
                .primaryEmission = &images[7],
                .unfiltered = &images[8],
                .background = &images[9],
                .unsupported = &images[10],
                .scopeCoverage = &images[11]};
    }

    static std::expected<PhysicalFixture, VkResult>
    create(const harmonia::DeviceContext& ctx, CommandPool& pool, std::span<const DenoisingPixel> pixels) {
        std::array<std::vector<sm::float4>, 11> values;
        std::vector<std::uint32_t> scope;
        for (const auto& p : pixels) {
            values[0].emplace_back(p.signedWorldNormal, p.linearRoughness);
            values[1].emplace_back(p.viewZ, p.motion.x, p.motion.y, p.motion.z);
            values[2].emplace_back(p.worldPosition, 0.0F);
            values[3].emplace_back(p.albedo, 0.0F);
            values[4].emplace_back(p.rf0, 0.0F);
            values[5].emplace_back(p.diffuse.radiance, p.diffuse.hitDistance);
            values[6].emplace_back(p.specular.radiance, p.specular.hitDistance);
            values[7].emplace_back(p.primaryEmission, 0.0F);
            values[8].emplace_back(p.unfiltered, 0.0F);
            values[9].emplace_back(p.background, 0.0F);
            values[10].emplace_back(p.unsupported, 0.0F);
            scope.push_back(packDenoisingScopeCoverage(p));
        }
        constexpr std::array names{"test.nrd.normal",
                                   "test.nrd.viewzmotion",
                                   "test.nrd.worldpos",
                                   "test.nrd.albedo",
                                   "test.nrd.rf0",
                                   "test.nrd.diffuse",
                                   "test.nrd.specular",
                                   "test.nrd.primary",
                                   "test.nrd.unfiltered",
                                   "test.nrd.background",
                                   "test.nrd.unsupported",
                                   "test.nrd.scope"};
        PhysicalFixture fixture;
        for (std::size_t i = 0; i < fixture.images.size(); ++i) {
            auto image =
                i == 11
                    ? uploadImage(
                          ctx, pool, std::span<const std::uint32_t>(scope), scope.size(), VK_FORMAT_R32_UINT, names[i])
                    : uploadImage(ctx,
                                  pool,
                                  std::span<const sm::float4>(values[i]),
                                  values[i].size(),
                                  VK_FORMAT_R32G32B32A32_SFLOAT,
                                  names[i]);
            if (!image) {
                return std::unexpected(image.error());
            }
            fixture.images[i] = std::move(*image);
        }
        return fixture;
    }
};

std::expected<std::array<Image, 2>, VkResult> makeNrdOutputs(const harmonia::DeviceContext& ctx,
                                                             CommandPool& pool,
                                                             std::span<const sm::float4> diffuse,
                                                             std::span<const sm::float4> specular) {
    if (diffuse.size() != specular.size()) {
        return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
    }
    auto diff = uploadRgba16(ctx, pool, diffuse, "test.nrd.output.diffuse");
    if (!diff) {
        return std::unexpected(diff.error());
    }
    auto spec = uploadRgba16(ctx, pool, specular, "test.nrd.output.specular");
    if (!spec) {
        return std::unexpected(spec.error());
    }
    return std::array<Image, 2>{std::move(*diff), std::move(*spec)};
}

class NrdGuidePipelineFixture : public VulkanFixture {};

} // namespace

TEST_F(NrdGuidePipelineFixture, PacksSignedGuidesAndDielectricSignalsWithKnownAnswers) {
    auto dielectric = validPixel();
    dielectric.materialId = 1U;
    dielectric.motion = makeDenoisingMotion({0.25F, 0.75F}, {0.5F, 1.0F}, 1.0F, 4.0F);
    dielectric.diffuse = {
        .radiance = {2.0F, 4.0F, 6.0F}, .hitDistance = 2.5F, .coverage = DenoisingSignalCoverage::RealPath};
    dielectric.specular = {
        .radiance = {1.0F, 2.0F, 3.0F}, .hitDistance = 1.25F, .coverage = DenoisingSignalCoverage::RealPath};
    auto negative = validPixel();
    negative.signedWorldNormal = {0.0F, 0.0F, -1.0F};
    negative.linearRoughness = 0.25F;
    negative.viewZ = -2.0F;
    negative.materialId = 2U;
    auto skipped = validPixel();
    skipped.viewZ = 3.0F;
    skipped.diffuse.coverage = DenoisingSignalCoverage::SkippedLobe;
    const std::array pixels{dielectric, negative, skipped};
    auto fixture = PhysicalFixture::create(deviceCtx(), commandPool(), pixels);
    ASSERT_TRUE(fixture.has_value()) << static_cast<int>(fixture.error());
    auto pipeline = NrdGuidePipeline::create(deviceCtx(), {3U, 1U}, HARMONIA_SHADER_DIR);
    ASSERT_TRUE(pipeline.has_value()) << static_cast<int>(pipeline.error());
    auto status = pipeline->pack(commandPool(), fixture->resources(), validFrame());
    ASSERT_TRUE(status.has_value()) << static_cast<int>(status.error());
    EXPECT_EQ(status->errorBits, 0U);
    EXPECT_EQ(status->supportedPixels, 3U);

    const auto packed = pipeline->packedInputs();
    auto normal = readImage(deviceCtx(), commandPool(), *packed.normalRoughness);
    auto motion = readImage(deviceCtx(), commandPool(), *packed.motion);
    auto viewZ = readImage(deviceCtx(), commandPool(), *packed.viewZ);
    auto diffuse = readImage(deviceCtx(), commandPool(), *packed.diffuseInput);
    auto specular = readImage(deviceCtx(), commandPool(), *packed.specularInput);
    ASSERT_TRUE(normal && motion && viewZ && diffuse && specular);
    const auto n0 = unpackNormal(readElement<std::uint32_t>(*normal, 0));
    expectNear(n0, {0.5F, 0.5F, 0.75F}, 0.0011F);
    EXPECT_NEAR(n0.w, 1.0F / 3.0F, 0.001F);
    const auto n1 = unpackNormal(readElement<std::uint32_t>(*normal, 1));
    SCOPED_TRACE("negative signed normal flips the encoded sign");
    expectNear(n1, {0.5F, 0.5F, 0.375F}, 0.0011F);
    EXPECT_NEAR(n1.w, 2.0F / 3.0F, 0.001F);
    const auto m0 = half4(readElement<std::array<std::uint16_t, 4>>(*motion, 0));
    expectNear(m0, {0.25F, 0.25F, 3.0F}, 0.001F);
    EXPECT_FLOAT_EQ(readElement<float>(*viewZ, 0), 1.0F);
    EXPECT_FLOAT_EQ(readElement<float>(*viewZ, 1), -2.0F);
    EXPECT_FLOAT_EQ(readElement<float>(*viewZ, 2), 3.0F);

    const auto d0 = half4(readElement<std::array<std::uint16_t, 4>>(*diffuse, 0));
    expectHalfNear(d0, {2.0F / kDielectricDiff[0], 4.0F / kDielectricDiff[1], 6.0F / kDielectricDiff[2], 2.5F});
    const auto s0 = half4(readElement<std::array<std::uint16_t, 4>>(*specular, 0));
    expectHalfNear(s0, {1.0F / kDielectricSpec[0], 2.0F / kDielectricSpec[1], 3.0F / kDielectricSpec[2], 1.25F});
    for (const std::size_t pixel : {1U, 2U}) {
        const auto d = half4(readElement<std::array<std::uint16_t, 4>>(*diffuse, pixel));
        const auto s = half4(readElement<std::array<std::uint16_t, 4>>(*specular, pixel));
        expectNear(d, sm::float4{}, 0.0F);
        expectNear(s, sm::float4{}, 0.0F);
        EXPECT_FLOAT_EQ(d.w, 0.0F);
        EXPECT_FLOAT_EQ(s.w, 0.0F);
    }
    std::cout << "NRD_TEST_PACK dielectric demodulation and signed normal/motion known answers passed\n";
}

TEST_F(NrdGuidePipelineFixture, ZeroAlbedoAndMetalUseFiniteNonzeroKnownFactors) {
    auto zero = validPixel();
    zero.albedo = {};
    zero.rf0 = {};
    zero.linearRoughness = 1.0F;
    zero.diffuse = {.radiance = {0.2F, 0.4F, 0.6F}, .hitDistance = 0.0F, .coverage = DenoisingSignalCoverage::RealPath};
    zero.specular = {
        .radiance = {1.0F, 2.0F, 3.0F}, .hitDistance = 0.0F, .coverage = DenoisingSignalCoverage::RealPath};
    auto metal = validPixel();
    metal.albedo = {};
    metal.rf0 = {0.8F, 0.5F, 0.2F};
    metal.linearRoughness = 0.25F;
    metal.diffuse = {
        .radiance = {0.2F, 0.4F, 0.6F}, .hitDistance = 1.0F, .coverage = DenoisingSignalCoverage::RealPath};
    metal.specular = {
        .radiance = {0.5F, 1.0F, 2.0F}, .hitDistance = 2.0F, .coverage = DenoisingSignalCoverage::RealPath};
    const std::array pixels{zero, metal};
    auto fixture = PhysicalFixture::create(deviceCtx(), commandPool(), pixels);
    ASSERT_TRUE(fixture.has_value());
    auto pipeline = NrdGuidePipeline::create(deviceCtx(), {2U, 1U}, HARMONIA_SHADER_DIR);
    ASSERT_TRUE(pipeline.has_value());
    auto packResult = pipeline->pack(commandPool(), fixture->resources(), validFrame());
    ASSERT_TRUE(packResult.has_value());
    const auto packed = pipeline->packedInputs();
    auto diffuse = readImage(deviceCtx(), commandPool(), *packed.diffuseInput);
    auto specular = readImage(deviceCtx(), commandPool(), *packed.specularInput);
    ASSERT_TRUE(diffuse && specular);
    const auto zd = half4(readElement<std::array<std::uint16_t, 4>>(*diffuse, 0));
    const auto zs = half4(readElement<std::array<std::uint16_t, 4>>(*specular, 0));
    expectHalfNear(zd, {0.2F / kZeroDiff[0], 0.4F / kZeroDiff[1], 0.6F / kZeroDiff[2], 0.0F});
    expectHalfNear(zs, {1.0F / kZeroSpec[0], 2.0F / kZeroSpec[1], 3.0F / kZeroSpec[2], 0.0F});
    const auto md = half4(readElement<std::array<std::uint16_t, 4>>(*diffuse, 1));
    const auto ms = half4(readElement<std::array<std::uint16_t, 4>>(*specular, 1));
    expectHalfNear(md, {0.2F / kMetalDiff[0], 0.4F / kMetalDiff[1], 0.6F / kMetalDiff[2], 1.0F});
    expectHalfNear(ms, {0.5F / kMetalSpec[0], 1.0F / kMetalSpec[1], 2.0F / kMetalSpec[2], 2.0F});

    const auto composedStatus = pipeline->compose(
        commandPool(), fixture->resources(), validFrame(), {packed.diffuseInput, packed.specularInput});
    ASSERT_TRUE(composedStatus.has_value()) << static_cast<int>(composedStatus.error());
    auto composed = readImage(deviceCtx(), commandPool(), *pipeline->composedOutput());
    ASSERT_TRUE(composed.has_value());
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        expectPackedRoundTripNear(
            readElement<sm::float4>(*composed, i), pixels[i].diffuse.radiance, pixels[i].specular.radiance);
    }
    std::cout << "NRD_TEST_FACTORS zero_albedo_spec=" << kZeroSpec[0] << " metal_spec=" << kMetalSpec[0] << ','
              << kMetalSpec[1] << ',' << kMetalSpec[2] << '\n';
}

TEST_F(NrdGuidePipelineFixture, CompositionRemodulatesAndAppliesExposureOnce) {
    const std::array factorsDiff{kDielectricDiff, kZeroDiff, kMetalDiff};
    const std::array factorsSpec{kDielectricSpec, kZeroSpec, kMetalSpec};
    std::array<DenoisingPixel, 3> pixels{validPixel(), validPixel(), validPixel()};
    pixels[1].albedo = {};
    pixels[1].rf0 = {};
    pixels[1].linearRoughness = 1.0F;
    pixels[2].albedo = {};
    pixels[2].rf0 = {0.8F, 0.5F, 0.2F};
    pixels[2].linearRoughness = 0.25F;
    const sm::float3 nrdDiffuse{1.0F, 2.0F, 3.0F};
    const sm::float3 nrdSpecular{3.0F, 2.0F, 1.0F};
    std::array<sm::float4, 3> expected{};
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        pixels[i].primaryEmission = {0.1F, 0.2F, 0.3F};
        pixels[i].unfiltered = {1.0F, 2.0F, 3.0F};
        for (std::size_t c = 0; c < 3; ++c) {
            pixels[i].diffuse.radiance[c] = nrdDiffuse[c] * factorsDiff[i][c];
            pixels[i].specular.radiance[c] = nrdSpecular[c] * factorsSpec[i][c];
            expected[i][c] = 0.5F * (pixels[i].primaryEmission[c] + pixels[i].unfiltered[c] +
                                     nrdDiffuse[c] * factorsDiff[i][c] + nrdSpecular[c] * factorsSpec[i][c]);
        }
        pixels[i].diffuse.hitDistance = 1.0F;
        pixels[i].specular.hitDistance = 2.0F;
        pixels[i].diffuse.coverage = DenoisingSignalCoverage::RealPath;
        pixels[i].specular.coverage = DenoisingSignalCoverage::RealPath;
        expected[i].w = 0.0F;
    }
    auto fixture = PhysicalFixture::create(deviceCtx(), commandPool(), pixels);
    ASSERT_TRUE(fixture.has_value());
    const std::array nrdDiff{sm::float4{nrdDiffuse, 1.0F}, sm::float4{nrdDiffuse, 1.0F}, sm::float4{nrdDiffuse, 1.0F}};
    const std::array nrdSpec{
        sm::float4{nrdSpecular, 1.0F}, sm::float4{nrdSpecular, 1.0F}, sm::float4{nrdSpecular, 1.0F}};
    auto outputs = makeNrdOutputs(deviceCtx(), commandPool(), nrdDiff, nrdSpec);
    ASSERT_TRUE(outputs.has_value());
    auto pipeline = NrdGuidePipeline::create(deviceCtx(), {3U, 1U}, HARMONIA_SHADER_DIR);
    ASSERT_TRUE(pipeline.has_value());
    auto frame = validFrame();
    frame.exposure = 0.5F;
    auto status = pipeline->compose(commandPool(), fixture->resources(), frame, {&(*outputs)[0], &(*outputs)[1]});
    ASSERT_TRUE(status.has_value()) << static_cast<int>(status.error());
    EXPECT_EQ(status->supportedPixels, 3U);
    auto composed = readImage(deviceCtx(), commandPool(), *pipeline->composedOutput());
    ASSERT_TRUE(composed.has_value());
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        expectNear(readElement<sm::float4>(*composed, i), expected[i], 2.0e-5F);
    }
    std::cout << "NRD_TEST_COMPOSE exposure=0.5 primary+unfiltered+diffuse+specular known answers passed\n";
}

TEST_F(NrdGuidePipelineFixture, BackgroundAndPreserveDoNotReadNrdOutputs) {
    const std::array pixels{backgroundPixel(), unsupportedPixel()};
    auto fixture = PhysicalFixture::create(deviceCtx(), commandPool(), pixels);
    ASSERT_TRUE(fixture.has_value());
    const sm::float4 nan{std::numeric_limits<float>::quiet_NaN()};
    auto outputs = makeNrdOutputs(deviceCtx(), commandPool(), std::array{nan, nan}, std::array{nan, nan});
    ASSERT_TRUE(outputs.has_value());
    auto pipeline = NrdGuidePipeline::create(deviceCtx(), {2U, 1U}, HARMONIA_SHADER_DIR);
    ASSERT_TRUE(pipeline.has_value());
    auto frame = validFrame();
    frame.exposure = 0.5F;
    frame.unsupportedTransport = NrdUnsupportedTransportPolicy::Preserve;
    auto packedStatus = pipeline->pack(commandPool(), fixture->resources(), frame);
    ASSERT_TRUE(packedStatus.has_value());
    EXPECT_EQ(packedStatus->backgroundPixels, 1U);
    EXPECT_EQ(packedStatus->unsupportedPixels, 1U);
    auto status = pipeline->compose(commandPool(), fixture->resources(), frame, {&(*outputs)[0], &(*outputs)[1]});
    ASSERT_TRUE(status.has_value()) << static_cast<int>(status.error());
    EXPECT_EQ(status->backgroundPixels, 1U);
    EXPECT_EQ(status->unsupportedPixels, 1U);
    auto composed = readImage(deviceCtx(), commandPool(), *pipeline->composedOutput());
    ASSERT_TRUE(composed.has_value());
    expectNear(readElement<sm::float4>(*composed, 0), {1.0F, 2.0F, 3.0F});
    expectNear(readElement<sm::float4>(*composed, 1), {0.5F, 1.5F, 2.5F});
    const auto packed = pipeline->packedInputs();
    auto diff = readImage(deviceCtx(), commandPool(), *packed.diffuseInput);
    auto spec = readImage(deviceCtx(), commandPool(), *packed.specularInput);
    auto packedViewZ = readImage(deviceCtx(), commandPool(), *packed.viewZ);
    ASSERT_TRUE(diff && spec && packedViewZ.has_value());
    for (std::size_t i = 0; i < 2; ++i) {
        expectNear(half4(readElement<std::array<std::uint16_t, 4>>(*diff, i)), sm::float4{}, 0.0F);
        expectNear(half4(readElement<std::array<std::uint16_t, 4>>(*spec, i)), sm::float4{}, 0.0F);
        EXPECT_FLOAT_EQ(readElement<float>(*packedViewZ, i), 100.0F);
    }
}

TEST_F(NrdGuidePipelineFixture, DefaultErrorRejectsUnsupportedAndResetRestoresExecution) {
    const std::array pixels{unsupportedPixel()};
    auto fixture = PhysicalFixture::create(deviceCtx(), commandPool(), pixels);
    ASSERT_TRUE(fixture.has_value());
    const std::array zero{sm::float4{}};
    auto outputs = makeNrdOutputs(deviceCtx(), commandPool(), zero, zero);
    ASSERT_TRUE(outputs.has_value());
    auto pipeline = NrdGuidePipeline::create(deviceCtx(), {1U, 1U}, HARMONIA_SHADER_DIR);
    ASSERT_TRUE(pipeline.has_value());
    auto rejected =
        pipeline->compose(commandPool(), fixture->resources(), validFrame(), {&(*outputs)[0], &(*outputs)[1]});
    ASSERT_FALSE(rejected.has_value());
    EXPECT_EQ(rejected.error(), VK_ERROR_VALIDATION_FAILED);
    EXPECT_NE(
        pipeline->compositionStatus().errorBits & static_cast<std::uint32_t>(DenoisingError::UnsupportedTransport), 0U);

    pipeline->reset();
    EXPECT_EQ(pipeline->compositionStatus().errorBits, 0U);
    auto frame = validFrame();
    frame.unsupportedTransport = NrdUnsupportedTransportPolicy::Preserve;
    auto preserved = pipeline->compose(commandPool(), fixture->resources(), frame, {&(*outputs)[0], &(*outputs)[1]});
    ASSERT_TRUE(preserved.has_value());
    auto composed = readImage(deviceCtx(), commandPool(), *pipeline->composedOutput());
    ASSERT_TRUE(composed.has_value());
    expectNear(readElement<sm::float4>(*composed, 0), {1.0F, 3.0F, 5.0F});
}

TEST_F(NrdGuidePipelineFixture, InvalidGuidesAndFilterOutputsReachHostStatus) {
    std::array pixels{validPixel()};
    pixels[0].signedWorldNormal = {};
    pixels[0].diffuse = {
        .radiance = {1.0F, 1.0F, 1.0F}, .hitDistance = 1.0F, .coverage = DenoisingSignalCoverage::RealPath};
    auto invalidFixture = PhysicalFixture::create(deviceCtx(), commandPool(), pixels);
    ASSERT_TRUE(invalidFixture.has_value());
    auto pipeline = NrdGuidePipeline::create(deviceCtx(), {1U, 1U}, HARMONIA_SHADER_DIR);
    ASSERT_TRUE(pipeline.has_value());
    auto invalid = pipeline->pack(commandPool(), invalidFixture->resources(), validFrame());
    ASSERT_FALSE(invalid.has_value());
    EXPECT_EQ(invalid.error(), VK_ERROR_VALIDATION_FAILED);
    EXPECT_NE(pipeline->packStatus().errorBits & static_cast<std::uint32_t>(DenoisingError::InvalidNormal), 0U);

    pipeline->reset();
    pixels[0] = validPixel();
    pixels[0].viewZ = std::numeric_limits<float>::quiet_NaN();
    auto nonFiniteFixture = PhysicalFixture::create(deviceCtx(), commandPool(), pixels);
    ASSERT_TRUE(nonFiniteFixture.has_value());
    auto nonFinite = pipeline->pack(commandPool(), nonFiniteFixture->resources(), validFrame());
    ASSERT_FALSE(nonFinite.has_value());
    EXPECT_EQ(nonFinite.error(), VK_ERROR_VALIDATION_FAILED);
    EXPECT_NE(pipeline->packStatus().errorBits & static_cast<std::uint32_t>(DenoisingError::InvalidViewZ), 0U);

    pipeline->reset();
    pixels[0] = validPixel();
    pixels[0].diffuse = {
        .radiance = {1.0F, 1.0F, 1.0F}, .hitDistance = 1.0F, .coverage = DenoisingSignalCoverage::RealPath};
    auto validFixture = PhysicalFixture::create(deviceCtx(), commandPool(), pixels);
    ASSERT_TRUE(validFixture.has_value());
    ASSERT_TRUE(pipeline->pack(commandPool(), validFixture->resources(), validFrame()).has_value());
    const sm::float4 nan{std::numeric_limits<float>::quiet_NaN()};
    auto badOutputs = makeNrdOutputs(deviceCtx(), commandPool(), std::array{nan}, std::array{nan});
    ASSERT_TRUE(badOutputs.has_value());
    auto bad = pipeline->compose(
        commandPool(), validFixture->resources(), validFrame(), {&(*badOutputs)[0], &(*badOutputs)[1]});
    ASSERT_FALSE(bad.has_value());
    EXPECT_EQ(bad.error(), VK_ERROR_VALIDATION_FAILED);
    EXPECT_NE(pipeline->compositionStatus().errorBits & static_cast<std::uint32_t>(DenoisingError::InvalidFilterOutput),
              0U);
}

TEST_F(NrdGuidePipelineFixture, PackingRejectsOutOfRangeDemodulatedSignal) {
    std::array pixels{validPixel()};
    pixels[0].albedo = {};
    pixels[0].rf0 = {};
    pixels[0].linearRoughness = 1.0F;
    pixels[0].diffuse = {
        .radiance = {10.0F, 0.0F, 0.0F}, .hitDistance = 1.0F, .coverage = DenoisingSignalCoverage::RealPath};
    auto fixture = PhysicalFixture::create(deviceCtx(), commandPool(), pixels);
    ASSERT_TRUE(fixture.has_value());
    auto pipeline = NrdGuidePipeline::create(deviceCtx(), {1U, 1U}, HARMONIA_SHADER_DIR);
    ASSERT_TRUE(pipeline.has_value());
    auto result = pipeline->pack(commandPool(), fixture->resources(), validFrame());
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), VK_ERROR_VALIDATION_FAILED);
    EXPECT_NE(pipeline->packStatus().errorBits & static_cast<std::uint32_t>(DenoisingError::PackingRange), 0U);
}

TEST_F(NrdGuidePipelineFixture, MissingResourcesFailBeforeSubmission) {
    const std::array pixels{validPixel()};
    auto fixture = PhysicalFixture::create(deviceCtx(), commandPool(), pixels);
    ASSERT_TRUE(fixture.has_value());
    auto pipeline = NrdGuidePipeline::create(deviceCtx(), {1U, 1U}, HARMONIA_SHADER_DIR);
    ASSERT_TRUE(pipeline.has_value());
    auto resources = fixture->resources();
    resources.viewZMotion = nullptr;
    VulkanFaultScope faults;
    faults.failSubmitOnce = true;
    faults.arm();
    auto missing = pipeline->pack(commandPool(), resources, validFrame());
    ASSERT_FALSE(missing.has_value());
    EXPECT_EQ(missing.error(), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_FALSE(faults.submitInjected);
    resources = fixture->resources();
    auto missingNrd = pipeline->compose(commandPool(), resources, validFrame(), {nullptr, nullptr});
    ASSERT_FALSE(missingNrd.has_value());
    EXPECT_EQ(missingNrd.error(), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_FALSE(faults.submitInjected);
}
