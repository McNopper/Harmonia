#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <string>

#include "fixtures/ShaderDispatchFixture.hpp"

// Real-shader light-path AOV tests (tests/shaders/aov_light_pass_test.slang).
//
// Tolerances derived before running:
// - Bit identity of beauty/RNG fields between aovEnabled=0 and aovEnabled=1: EXACT (mismatch == 0),
//   per AGENTS.md ("the estimator stays unbiased and untouched ... bit-identical output").
// - Carried pass weights invariance past depth 0: EXACT (Cycles `if (bounce == 0)`).
// - Conservation of integrateSurface AOV buckets vs state.radiance: relative error < 1e-4
//   (float32 summation-order rounding over <= 16 bucket contributions; values positive and O(0.1-10)).
// - Mask partition completeness |(fD+fG+fT) - fAll| / max(fAll,1e-6): < 1e-4 (summation-order rounding
//   of the same lobe terms vs O(0.1-1) error if a lobe is missing from or duplicated across masks).
// - Weights bounds wD,wG >= -1e-6 and min(1-wD-wG) >= -1e-4: safe_divide rounding of <=2 ULPs on ratios.
// - NEE weight application error (expected vs actual AovBuckets built by exact same float expressions):
//   < 1e-4 absolute on contributions O(2-4) (~20 float ops -> ~1e-5 worst rounding).

TEST_F(ShaderDispatchFixture, AovLightPass_IntegrateSurfaceIsBitIdenticalAndConserving) {
    const auto values = runShader("aov_light_pass_test.spv", 192U);
    ASSERT_EQ(values.size(), 192U);
    std::cout << std::setprecision(6);

    float sumPassD = 0.0F;
    int livePaths = 0;
    for (std::uint32_t i = 0; i < 64U; ++i) {
        const auto& v = values[i];
        ASSERT_TRUE(std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z));
        SCOPED_TRACE(i);
        EXPECT_FLOAT_EQ(v.x, 0.0F) << "AOV on/off must be bit-identical in radiance, throughput, RNG, directions";
        EXPECT_LT(v.y, 1.0e-4F) << "sum(aov buckets) must equal state.radiance after two integrateSurface calls";
        sumPassD += v.w;
        ++livePaths;
    }
    EXPECT_GT(livePaths, 0);
    const float meanPassD = sumPassD / float(livePaths);
    EXPECT_GT(meanPassD, 0.0F);
    EXPECT_LT(meanPassD, 1.0F) << "glossy-diffuse material must produce mixed (non-0, non-1) diffuse pass weight";
    std::cout << "AOV_LIGHT_PASS integrateSurface mean depth-0 pass_diffuse_weight.x = " << meanPassD << "\n";
}

TEST_F(ShaderDispatchFixture, AovLightPass_EvalWeightsAndNeeRoutingMatchCyclesClasses) {
    const auto values = runShader("aov_light_pass_test.spv", 192U);
    ASSERT_EQ(values.size(), 192U);

    // Iterate the exact 32 shader cases c = 0..31 (each (mat, dir) geometry appears twice via kCase
    // so every written output block is validated).
    for (std::uint32_t c = 0; c < 32U; ++c) {
        const std::uint32_t mat = c / 8U;
        const std::uint32_t dir = (c % 8U) / 2U;
        const std::size_t r = 64U + std::size_t(c) * 4U;
        const auto& r0 = values[r + 0]; // wD.rgb, partErr
        const auto& r1 = values[r + 1]; // wG.rgb, minWT
        const auto& r2 = values[r + 2]; // nee0Err, nee0 bucket R's
        const auto& r3 = values[r + 3]; // nee2Err, nee2 bucket R's

        SCOPED_TRACE(std::string("mat=") + std::to_string(mat) + " dir=" + std::to_string(dir) +
                     " c=" + std::to_string(c));
        for (int k = 0; k < 4; ++k) {
            const auto& v = values[r + k];
            ASSERT_TRUE(std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w))
                << "finite output required in row " << (r + k);
        }

        EXPECT_LT(r0.w, 1.0e-4F) << "masked evalBSDF terms must partition full evalBSDF (no missing/double lobe)";
        EXPECT_GE(r1.w, -1.0e-4F) << "wD + wG must not exceed 1 beyond float rounding (wT = 1 - wD - wG >= 0)";
        for (int ch = 0; ch < 3; ++ch) {
            EXPECT_GE(r0[ch], -1.0e-6F);
            EXPECT_GE(r1[ch], -1.0e-6F);
        }

        EXPECT_LT(r2.x, 1.0e-4F)
            << "NEE at depth 0 must split per-direction wD/wG into direct buckets and ignore carried";
        EXPECT_LT(r3.x, 1.0e-4F) << "NEE at depth 2 must use carried pass weights into indirect buckets only";

        if (dir == 0U || dir == 3U) {
            // Reflection-side directions (wiL.z > 0).
            if (mat == 3U) {
                // Index-matched pure diffuse control: wD = 1, wG = 0 exactly.
                for (int ch = 0; ch < 3; ++ch) {
                    EXPECT_NEAR(r0[ch], 1.0F, 1.0e-5F);
                    EXPECT_NEAR(r1[ch], 0.0F, 1.0e-5F);
                }
            } else if (mat == 0U || mat == 1U) {
                // Mixed diffuse + specular wall: both classes nonzero in diffuse channel.
                EXPECT_GT(r0.x, 0.01F) << "diffuse share must NOT be lumped into GlossDir on reflection NEE";
                EXPECT_LT(r0.x, 1.0F);
            }
        } else if (mat == 1U && dir == 1U) {
            // Fractional dielectric on clear transmission direction: only transmission lobe nonzero
            // -> wD = 0, wG = 0 (so wT = 1 into Transmission, not Glossy/Diffuse).
            EXPECT_NEAR(r0.x, 0.0F, 1.0e-5F);
            EXPECT_NEAR(r1.x, 0.0F, 1.0e-5F);
        } else if (mat == 2U && dir == 1U) {
            // Thin-wall SSS sheet on back hemisphere with t = 0: diffuseTrans owns back side and is
            // classified Diffuse per Cycles CLOSURE_IS_BSDF_DIFFUSE (TRANSLUCENT_ID range).
            EXPECT_NEAR(r0.x, 1.0F, 1.0e-5F) << "thin diffuseTrans must map to Diffuse AOV class, not Transmission";
            EXPECT_NEAR(r1.x, 0.0F, 1.0e-5F);
        }
    }
}
