#include <array>
#include <cmath>
#include <cstdint>
#include <gtest/gtest.h>

#include "fixtures/ShaderDispatchFixture.hpp"

class ParityBatch1 : public ShaderDispatchFixture {};

namespace {
constexpr std::array<float, 7> kRrQ{0.0005F, 0.000999F, 0.001F, 0.001001F, 0.01F, 0.5F, 1.0F};

void checkRrFamily(const std::vector<sm::float4>& values, std::size_t offset) {
    for (std::size_t i = 0; i < kRrQ.size(); ++i) {
        SCOPED_TRACE(i);
        const float q = kRrQ[i];
        const auto& survivor = values[offset + i * 2];
        ASSERT_TRUE(std::isfinite(survivor.x));
        EXPECT_FLOAT_EQ(survivor.w, q);
        EXPECT_EQ(survivor.y, 0.0F);
        EXPECT_LE(survivor.z, q);
        EXPECT_NEAR(survivor.x, 1.0F, 2.0e-6F) << "survivor must divide by actual q";
        if (q == 1.0F) {
            continue;
        }
        const auto& killed = values[offset + i * 2 + 1];
        EXPECT_FLOAT_EQ(killed.w, q);
        EXPECT_EQ(killed.y, 1.0F);
        EXPECT_GT(killed.z, q);
        EXPECT_NEAR(killed.x, q, 2.0e-6F) << "termination preserves pre-RR throughput";
    }
}
} // namespace

TEST_F(ParityBatch1, MediumRR_UsesActualQAndTerminatesAtZero) {
    const auto values = runShader("parity_batch1_test.spv", 64U);
    ASSERT_EQ(values.size(), 64U);
    checkRrFamily(values, 0U);
    EXPECT_EQ(values[30].x, 0.0F);
    EXPECT_EQ(values[30].y, 1.0F) << "q=0 must terminate explicitly";
}

TEST_F(ParityBatch1, SurfaceRR_UsesActualQAndTerminatesAtZero) {
    const auto values = runShader("parity_batch1_test.spv", 64U);
    ASSERT_EQ(values.size(), 64U);
    checkRrFamily(values, 16U);
    EXPECT_EQ(values[31].x, 0.0F);
    EXPECT_EQ(values[31].y, 1.0F) << "q=0 must terminate explicitly";
}

TEST_F(ParityBatch1, ZeroRadiusSSS_MatchesObservedColorDiffuseLimit) {
    const auto values = runShader("parity_batch1_test.spv", 64U);
    ASSERT_EQ(values.size(), 64U);
    EXPECT_EQ(values[32].x, 256.0F);
    EXPECT_EQ(values[32].y, 0.0F) << "zero MFP must not enter a random-walk medium";
    EXPECT_EQ(values[32].z, 0.0F) << "the diffuse fallback is continuous";
    EXPECT_EQ(values[32].w, 0.0F);
    for (std::size_t channel = 0; channel < 4; ++channel) {
        SCOPED_TRACE(channel);
        EXPECT_NEAR(values[33][channel], 0.0F, 2.0e-6F)
            << "eval/pdf/sample/direction must equal the observed-color diffuse limit";
    }
    EXPECT_LE(values[37].x, 2.0e-5F);
    EXPECT_LE(values[37].y, 2.0e-5F);
    EXPECT_EQ(values[37].z, 256.0F);
    EXPECT_EQ(values[37].w, 0.0F);
}

TEST_F(ParityBatch1, ZeroRadiusSSS_NonzeroAndZeroWeightControlsPass) {
    const auto values = runShader("parity_batch1_test.spv", 64U);
    ASSERT_EQ(values.size(), 64U);
    EXPECT_NEAR(values[35].x, 0.828791738F, 2.0e-5F);
    EXPECT_NEAR(values[35].y, 0.828791738F, 2.0e-5F);
    EXPECT_NEAR(values[35].z, 0.828791738F, 2.0e-5F);
    EXPECT_EQ(values[35].w, -1.0F) << "nonzero-radius entry remains refractive";
    EXPECT_EQ(values[36].x, 0.0F);
    EXPECT_EQ(values[36].y, 0.0F);
    EXPECT_EQ(values[36].z, 1.0F);
    EXPECT_EQ(values[36].w, 1.0F);
}

// The walk's exit gate (both renderers) classifies a walk by BSDFSample.mediumBulkSss and
// never from the untextured material at the exit: that material's subsurface_weight is 0
// whenever the weight exists only as a texture, which silently dropped the exit vertex's
// light for every such material (crumpledPaper probe: parity 0.56 of Cycles). The flag must
// be an exact function of the lobe that entered the medium.
TEST_F(ParityBatch1, MediumEntry_FlagsBulkSubsurfaceAndOnlyBulkSubsurface) {
    const auto values = runShader("parity_batch1_test.spv", 64U);
    ASSERT_EQ(values.size(), 64U);
    EXPECT_GT(values[45].x, 0.0F) << "the bulk-subsurface substrate enters the walk";
    EXPECT_EQ(values[45].y, values[45].x) << "every bulk-subsurface entry is flagged bulk";
    EXPECT_EQ(values[45].z, 0.0F) << "the flag never appears without a medium entry";
    EXPECT_GT(values[46].x, 0.0F) << "a transmission-scatter volume enters the walk";
    EXPECT_EQ(values[46].y, 0.0F) << "no volume entry is flagged bulk: its exit is a plain refraction";
    EXPECT_EQ(values[46].z, 0.0F);
}

TEST_F(ParityBatch1, MediumWalk_WhiteFurnaceConservesEnergyPerChannel) {
    const auto values = runShader("parity_batch1_test.spv", 64U);
    ASSERT_EQ(values.size(), 64U);
    // A non-absorbing ball returns the entry throughput in every channel, however unequal the
    // per-channel extinction: the hero-channel event weights are a one-sample MIS estimator.
    // Measured when the bulk-subsurface exit rule was introduced (walk ends at the first boundary
    // contact); the renderer-level rig is the white furnace under tests/shaders' sphere.
    for (const uint32_t mode : {47U, 48U, 49U}) {
        SCOPED_TRACE(mode);
        ASSERT_GT(values[mode].w, 0.999F) << "every walk ends at the boundary within the step budget";
        for (const float channel : {values[mode].x, values[mode].y, values[mode].z}) {
            EXPECT_NEAR(channel, 1.0F, 0.02F);
        }
    }
}

TEST_F(ParityBatch1, SmoothSingular_OwnsPartialSmoothSpecularEvents) {
    const auto values = runShader("parity_batch1_test.spv", 64U);
    ASSERT_EQ(values.size(), 64U);
    EXPECT_EQ(values[40].x, 128.0F);
    EXPECT_EQ(values[40].y, 128.0F) << "every selected smooth specular event is singular";
    EXPECT_EQ(values[40].z, 22.0F);
    EXPECT_EQ(values[40].w, 256.0F);
    const float f0 = 0.5F * std::pow((1.52F - 1.0F) / (1.52F + 1.0F), 2.0F);
    const float expectedConditionalWeight = 2.0F * f0;
    EXPECT_NEAR(values[41].x, expectedConditionalWeight, 2.0e-6F);
    EXPECT_NEAR(values[41].y, expectedConditionalWeight, 2.0e-6F);
    EXPECT_NEAR(values[41].z, expectedConditionalWeight, 2.0e-6F);
    EXPECT_EQ(values[41].w, 128.0F);
}

TEST_F(ParityBatch1, SmoothSingular_RoughOpaqueAndNoInterfaceRemainConsistent) {
    const auto values = runShader("parity_batch1_test.spv", 64U);
    ASSERT_EQ(values.size(), 64U);
    for (const uint32_t mode : {42U, 43U, 44U}) {
        SCOPED_TRACE(mode);
        EXPECT_LE(values[mode].x, 2.0e-5F);
        EXPECT_LE(values[mode].y, 2.0e-5F);
        EXPECT_EQ(values[mode].z, 256.0F);
    }
    EXPECT_EQ(values[42].w, 0.0F) << "rough specular remains continuous";
    EXPECT_EQ(values[43].w, 128.0F) << "opaque smooth specular also uses the singular limit";
}

TEST_F(ParityBatch1, ContinuationHasNoOuterChiangMultiplier) {
    const auto values = runShader("parity_batch1_test.spv", 64U);
    ASSERT_EQ(values.size(), 64U);

    // Modes 50 (delta glass refraction), 53 (rough glass refraction) and 51/52 (continuous metal
    // reflection) cover both transmit and non-transmit continuations with meshNormal unset. Per-lobe
    // Cycles bump/terminator handling lives inside bsdf.slang (sampleBSDF.weight via evalBSDF/pdfBSDF);
    // integrateSurface never multiplies an outer Chiang scalar after MIS (which previously caused
    // transmission/reflection branch drift and darkened normal-mapped glossy continuations).
    for (const uint32_t mode : {50U, 51U, 52U, 53U}) {
        SCOPED_TRACE(mode);
        const auto& v = values[mode];
        ASSERT_EQ(v.w, 1.0F) << "continuation completes with nonzero throughput for all lobe classes";
        EXPECT_GT(v.x, 1.0e-3F);
        EXPECT_NEAR(v.x, v.y, 1.0e-5F) << "continuation throughput equals sampleBSDF.weight alone";
    }
}
