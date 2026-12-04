#include <cmath>
#include <cstdint>
#include <gtest/gtest.h>
#include <limits>

#include "harmonia/pipeline/DenoisingResources.hpp"

namespace {

using namespace harmonia::pipeline;

DenoisingFrame validFrame() {
    return {.cameraPosition = sm::float3{0.0F, 0.0F, 2.0F},
            .exposure = 1.0F,
            .denoisingRange = 100.0F,
            .unsupportedTransport = NrdUnsupportedTransportPolicy::Error};
}

DenoisingPixel validPixel() {
    DenoisingPixel pixel{};
    pixel.signedWorldNormal = {0.0F, 0.0F, 1.0F};
    pixel.linearRoughness = 0.25F;
    pixel.viewZ = 1.0F;
    pixel.worldPosition = {0.0F, 0.0F, 0.0F};
    pixel.albedo = {0.2F, 0.4F, 0.6F};
    pixel.rf0 = {0.04F, 0.04F, 0.04F};
    return pixel;
}

DenoisingPixel validBackground() {
    auto pixel = validPixel();
    pixel.scope = DenoisingScope::Background;
    pixel.signedWorldNormal = {};
    pixel.viewZ = validFrame().denoisingRange;
    pixel.background = {1.0F, 2.0F, 3.0F};
    return pixel;
}

DenoisingPixel validUnsupported() {
    auto pixel = validBackground();
    pixel.scope = DenoisingScope::Unsupported;
    pixel.background = {};
    pixel.unsupported = {4.0F, 5.0F, 6.0F};
    return pixel;
}

} // namespace

TEST(DenoisingResources, MotionAndPackedScopeHaveIndependentKnownAnswers) {
    const sm::float3 motion = makeDenoisingMotion({0.25F, 0.75F}, {0.5F, 1.0F}, 2.0F, 5.0F);
    EXPECT_FLOAT_EQ(motion.x, 0.25F);
    EXPECT_FLOAT_EQ(motion.y, 0.25F);
    EXPECT_FLOAT_EQ(motion.z, 3.0F);

    auto pixel = validPixel();
    pixel.diffuse.coverage = DenoisingSignalCoverage::RealPath;
    pixel.specular.coverage = DenoisingSignalCoverage::SkippedLobe;
    pixel.materialId = 2U;
    const std::uint32_t expected = 1U << 8U | 2U << 12U | 2U << 16U;
    EXPECT_EQ(packDenoisingScopeCoverage(pixel), expected);
}

TEST(DenoisingResources, SupportedFixtureAcceptsSignedViewZAndZeroSignals) {
    const auto frame = validFrame();
    auto pixel = validPixel();
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), 0U);
    pixel.viewZ = -1.0F;
    pixel.signedWorldNormal = {0.0F, 0.0F, -1.0F};
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), 0U);
    pixel.albedo = {};
    pixel.rf0 = {};
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), 0U) << "zero albedo and black Rf0 remain defined";
    pixel.rf0 = {0.8F, 0.5F, 0.2F};
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), 0U) << "metal has no diffuse albedo requirement";
}

TEST(DenoisingResources, NormalRoughnessAndFrameFailuresAreExplicit) {
    const auto frame = validFrame();
    auto pixel = validPixel();
    pixel.signedWorldNormal = {};
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidNormal));
    pixel.signedWorldNormal = {1.0F, 1.0F, 0.0F};
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidNormal));
    pixel = validPixel();
    pixel.linearRoughness = -0.01F;
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidRoughness));
    pixel.linearRoughness = 1.01F;
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidRoughness));
    pixel.linearRoughness = std::numeric_limits<float>::quiet_NaN();
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidRoughness));

    auto badFrame = validFrame();
    badFrame.exposure = 0.0F;
    EXPECT_EQ(validateDenoisingPixel(validPixel(), badFrame), static_cast<std::uint32_t>(DenoisingError::InvalidFrame));
    badFrame = validFrame();
    badFrame.denoisingRange = 0.0F;
    EXPECT_EQ(validateDenoisingPixel(validPixel(), badFrame), static_cast<std::uint32_t>(DenoisingError::InvalidFrame));
    badFrame = validFrame();
    badFrame.cameraPosition.x = std::numeric_limits<float>::infinity();
    EXPECT_EQ(validateDenoisingPixel(validPixel(), badFrame), static_cast<std::uint32_t>(DenoisingError::InvalidFrame));
    badFrame = validFrame();
    badFrame.unsupportedTransport = static_cast<NrdUnsupportedTransportPolicy>(99U);
    EXPECT_EQ(validateDenoisingPixel(validPixel(), badFrame), static_cast<std::uint32_t>(DenoisingError::InvalidFrame));
}

TEST(DenoisingResources, BackgroundAndEarlyOutRequireFiniteOutOfRangeViewZ) {
    const auto frame = validFrame();
    auto supported = validPixel();
    supported.viewZ = frame.denoisingRange;
    EXPECT_EQ(validateDenoisingPixel(supported, frame), static_cast<std::uint32_t>(DenoisingError::InvalidViewZ));

    auto background = validBackground();
    EXPECT_EQ(validateDenoisingPixel(background, frame), 0U) << "zero normal is valid only for background";
    background.viewZ = frame.denoisingRange - 1.0F;
    EXPECT_EQ(validateDenoisingPixel(background, frame), static_cast<std::uint32_t>(DenoisingError::InvalidViewZ));
    background.viewZ = std::numeric_limits<float>::quiet_NaN();
    EXPECT_EQ(validateDenoisingPixel(background, frame), static_cast<std::uint32_t>(DenoisingError::InvalidViewZ));
    background = validBackground();
    background.primaryEmission = {1.0F, 0.0F, 0.0F};
    EXPECT_EQ(validateDenoisingPixel(background, frame), static_cast<std::uint32_t>(DenoisingError::InvalidOwnership));
}

TEST(DenoisingResources, SignalCoverageAndHitDistanceRulesAreChecked) {
    const auto frame = validFrame();
    auto pixel = validPixel();
    pixel.diffuse = {
        .radiance = {1.0F, 2.0F, 3.0F}, .hitDistance = 2.5F, .coverage = DenoisingSignalCoverage::RealPath};
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), 0U);
    pixel.diffuse.hitDistance = 0.0F;
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), 0U) << "contact/zero hit distance is legal";
    pixel.diffuse.hitDistance = -0.01F;
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidSignal));
    pixel.diffuse.hitDistance = 65505.0F;
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidSignal));
    pixel.diffuse.radiance.x = std::numeric_limits<float>::quiet_NaN();
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidSignal));

    pixel = validPixel();
    pixel.diffuse.radiance = {1.0F, 0.0F, 0.0F};
    pixel.diffuse.coverage = DenoisingSignalCoverage::None;
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidSignal));
    pixel = validPixel();
    pixel.diffuse.coverage = DenoisingSignalCoverage::SkippedLobe;
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), 0U);
    pixel.diffuse.hitDistance = 1.0F;
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidSignal));
    pixel = validPixel();
    pixel.diffuse.coverage = static_cast<DenoisingSignalCoverage>(99U);
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidSignal));
}

TEST(DenoisingResources, OwnershipAndUnsupportedPolicyCannotHideFallback) {
    const auto frame = validFrame();
    auto supported = validPixel();
    supported.primaryEmission = {1.0F, 2.0F, 3.0F};
    supported.unfiltered = {4.0F, 5.0F, 6.0F};
    EXPECT_EQ(validateDenoisingPixel(supported, frame), 0U);
    supported.background = {1.0F, 0.0F, 0.0F};
    EXPECT_EQ(validateDenoisingPixel(supported, frame), static_cast<std::uint32_t>(DenoisingError::InvalidOwnership));
    supported = validPixel();
    supported.unsupported = {1.0F, 0.0F, 0.0F};
    EXPECT_EQ(validateDenoisingPixel(supported, frame), static_cast<std::uint32_t>(DenoisingError::InvalidOwnership));

    auto unsupported = validUnsupported();
    EXPECT_EQ(validateDenoisingPixel(unsupported, frame),
              static_cast<std::uint32_t>(DenoisingError::UnsupportedTransport));
    auto preserve = validFrame();
    preserve.unsupportedTransport = NrdUnsupportedTransportPolicy::Preserve;
    EXPECT_EQ(validateDenoisingPixel(unsupported, preserve), 0U);
    unsupported.viewZ = 1.0F;
    EXPECT_EQ(validateDenoisingPixel(unsupported, preserve), static_cast<std::uint32_t>(DenoisingError::InvalidViewZ))
        << "preserve may not leak unsupported data into NRD history";
    unsupported = validUnsupported();
    unsupported.primaryEmission = {1.0F, 0.0F, 0.0F};
    EXPECT_EQ(validateDenoisingPixel(unsupported, preserve),
              static_cast<std::uint32_t>(DenoisingError::InvalidOwnership));

    auto invalid = validPixel();
    invalid.scope = static_cast<DenoisingScope>(99U);
    EXPECT_EQ(validateDenoisingPixel(invalid, frame), static_cast<std::uint32_t>(DenoisingError::InvalidScope));
}

TEST(DenoisingResources, MaterialRangesAndViewDirectionAreValidated) {
    const auto frame = validFrame();
    auto pixel = validPixel();
    pixel.albedo.x = -0.01F;
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidMaterial));
    pixel = validPixel();
    pixel.rf0.y = 1.01F;
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidMaterial));
    pixel = validPixel();
    pixel.materialId = 4U;
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidMaterial));
    pixel = validPixel();
    pixel.worldPosition = frame.cameraPosition;
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidMaterial));
}

TEST(DenoisingResources, NonFiniteFieldsAreRejectedByTheirOwningDomain) {
    const auto frame = validFrame();
    auto pixel = validPixel();
    pixel.motion.x = std::numeric_limits<float>::quiet_NaN();
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidMotion));
    pixel = validPixel();
    pixel.worldPosition.y = std::numeric_limits<float>::infinity();
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidMaterial));
    pixel = validPixel();
    pixel.albedo.z = std::numeric_limits<float>::quiet_NaN();
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidMaterial));
    pixel = validPixel();
    pixel.primaryEmission.x = std::numeric_limits<float>::infinity();
    EXPECT_EQ(validateDenoisingPixel(pixel, frame), static_cast<std::uint32_t>(DenoisingError::InvalidOwnership));
    auto background = validBackground();
    background.background.x = std::numeric_limits<float>::quiet_NaN();
    EXPECT_EQ(validateDenoisingPixel(background, frame), static_cast<std::uint32_t>(DenoisingError::InvalidOwnership));
    auto unsupported = validUnsupported();
    unsupported.unsupported.z = std::numeric_limits<float>::infinity();
    auto preserve = validFrame();
    preserve.unsupportedTransport = NrdUnsupportedTransportPolicy::Preserve;
    EXPECT_EQ(validateDenoisingPixel(unsupported, preserve),
              static_cast<std::uint32_t>(DenoisingError::InvalidOwnership));
}
