#include <array>
#include <cmath>
#include <cstdint>
#include <gtest/gtest.h>
#include <iomanip>
#include <iostream>
#include <slang-math/slang-math.hpp>

#include "fixtures/ShaderDispatchFixture.hpp"

TEST_F(ShaderDispatchFixture, BsdfMeasure_DiscreteEventsHaveNoContinuousDensity) {
    const auto values = runShader("bsdf_measure_test.spv", 12U);
    ASSERT_EQ(values.size(), 12U);
    for (auto i : {0U, 2U, 6U, 10U}) {
        SCOPED_TRACE(i);
        EXPECT_EQ(values[i].x, 0.0F);
        EXPECT_EQ(values[i].y, 0.0F);
        EXPECT_EQ(values[i].z, 1.0F);
        EXPECT_GT(values[i].w, 0.0F);
    }
    for (auto i : {1U, 3U, 4U, 5U, 7U, 8U, 9U, 11U}) {
        SCOPED_TRACE(i);
        EXPECT_GT(values[i].x, 0.0F);
        EXPECT_GT(values[i].y, 0.0F);
    }
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_PartialTransmissionMatchesOpenPbrSubstrateMixture) {
    const auto values = runShader("bsdf_measure_test.spv", 30U);
    ASSERT_EQ(values.size(), 30U);
    // Independent scalar evaluation of OpenPBR 1.1.2:
    // D = 1-metalness, O = D * (1-transmission),
    // diffuse = base_weight * O * (1-subsurface), SSS = O * subsurface,
    // transmission = D * transmission, and reflection = D above the entire substrate.
    // base_weight belongs to the diffuse/metal closures, not to SSS or the dielectric interface.
    // At full nonmetallic transmission only the smooth optimized delta-glass path owns R+T together;
    // rough full glass (mode 24) retains its ordinary microfacet reflection.
    constexpr std::array<std::array<float, 4>, 7> expected{{
        {0.375F, 0.375F, 1.00F, 0.25F},
        {0.250F, 0.250F, 1.00F, 0.50F},
        {0.125F, 0.125F, 1.00F, 0.75F},
        {0.000F, 0.000F, 0.00F, 1.00F},
        {0.1875F, 0.1875F, 0.75F, 0.375F},
        {0.000F, 0.250F, 1.00F, 0.50F},
        {0.000F, 0.000F, 1.00F, 1.00F},
    }};
    for (std::size_t mode = 18; mode < expected.size() + 18; ++mode) {
        SCOPED_TRACE(mode);
        const auto& e = expected[mode - 18];
        EXPECT_NEAR(values[mode].x, e[0], 1.0e-6F) << "diffuse";
        EXPECT_NEAR(values[mode].y, e[1], 1.0e-6F) << "subsurface";
        EXPECT_NEAR(values[mode].z, e[2], 1.0e-6F) << "specular reflection";
        EXPECT_NEAR(values[mode].w, e[3], 1.0e-6F) << "transmission";
    }
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_BaseWeightDoesNotLeakIntoFractionalDielectricReflection) {
    const auto values = runShader("bsdf_measure_test.spv", 30U);
    ASSERT_EQ(values.size(), 30U);
    ASSERT_GT(values[26].y, 1.0e-8F);
    // Mode 25: metalness=.5, base_weight=0. Mode 26: pure dielectric reference.
    // With no metal closure present, OpenPBR's mixture retains exactly half the dielectric eval.
    EXPECT_NEAR(values[25].x, 0.5F * values[26].x, 1.0e-6F);
    EXPECT_NEAR(values[25].y, 0.5F * values[26].y, 1.0e-6F);
    EXPECT_NEAR(values[25].z, 0.5F * values[26].z, 1.0e-6F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_FractionalDeltaTransmissionCarriesValueOverSelectionPmf) {
    const auto values = runShader("bsdf_measure_test.spv", 30U);
    ASSERT_EQ(values.size(), 30U);
    // Conditional value of actual delta transmission samples. Fractional smooth (27) and
    // thin-walled (28) materials have specular=1, transmission=.5, total=1.5. At normal
    // incidence Fresnel(1.5)=.04, so the value/selection-PMF ratio before transport is
    // total*(1-F)=1.44. Camera-radiance transport through a solid interface divides by
    // eta^2 (PBRT-v4 DielectricBxDF), making mode 27 exactly .64. A smooth thin wall returns to
    // the same exterior medium and has no net IOR transport factor, so mode 28 carries the
    // two-interface transmittance 1.5*(1-F)/(1+F).
    // Full smooth glass (29) keeps its Fresnel ownership and conditional value 1/eta^2.
    for (uint32_t mode : {27U, 28U}) {
        SCOPED_TRACE(mode);
        ASSERT_GT(values[mode].y, 0.0F) << "no transmitted sample was measured";
        const float expected = mode == 27U ? 0.64F : 1.5F * 0.96F / 1.04F;
        EXPECT_NEAR(values[mode].x, expected, 1.0e-5F);
    }
    ASSERT_GT(values[29].y, 0.0F);
    EXPECT_NEAR(values[29].x, 1.0F / 2.25F, 1.0e-6F)
        << "full smooth glass radiance transport matches PBRT smooth and rough limits";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_ThinWallDielectricUsesTwoInterfaceTransport) {
    const auto values = runShader("bsdf_measure_test.spv", 74U);
    ASSERT_EQ(values.size(), 74U);

    // Smooth fractional thin wall, eta=1.5 and transmission=.5: total=1.5 and
    // Twindow=(1-F)/(1+F)=.96/1.04. The previous one-interface value was 1.44.
    ASSERT_GT(values[64].y, 0.0F);
    EXPECT_NEAR(values[64].x, 1.5F * 0.96F / 1.04F, 1.0e-5F);
    EXPECT_EQ(values[64].z, values[64].y) << "smooth thin-wall transmission remains delta";

    // Rough thin-wall transmission is an undeflected but roughened GGX lobe, not a delta.
    EXPECT_GT(values[65].x, 0.0F) << "rough straight-through eval must exist";
    EXPECT_GT(values[65].y, 0.0F) << "rough straight-through PDF must exist";
    EXPECT_TRUE(std::isfinite(values[65].x) && std::isfinite(values[65].y));
    // Independently evaluated at 45 degrees, roughness=.2, eta=1.5: exact Fresnel series,
    // GGX D/G2, MaterialX directional-albedo compensation and bounded-VNDF solid-angle PDF.
    EXPECT_NEAR(values[65].x, 90.10655F, 2.0e-3F);
    EXPECT_NEAR(values[65].y, 35.18751F, 2.0e-3F);
    ASSERT_GT(values[66].x, 0.0F);
    EXPECT_EQ(values[66].y, 0.0F);
    EXPECT_EQ(values[66].z, values[66].x);
    EXPECT_LE(values[66].w, 1.0e-5F) << "sampled weight must equal f*|cos|/pdf";

    // Full smooth glass uses Rwindow=2F/(1+F)=.076923... for the reflection branch.
    ASSERT_GT(values[67].y, 0.0F);
    EXPECT_NEAR(values[67].x, 0.08F / 1.04F, 0.006F);

    // transmission_color is normal-incidence absorption. At 60 degrees, eta=1.5,
    // cos(theta_t)=sqrt(2/3), so tint=.64 is raised to 1/cos(theta_t).
    ASSERT_GT(values[68].y, 0.0F);
    const float expectedTint = std::pow(0.64F, 1.0F / std::sqrt(2.0F / 3.0F));
    EXPECT_NEAR(values[68].x, expectedTint, 1.0e-5F);

    // The translucent half of a fractional thin wall replaces F with Rwindow;
    // the other half retains the ordinary opaque-interface reflection.
    ASSERT_GT(values[69].z, 0.0F);
    const float expectedReflectionRatio = (0.04F + 0.5F * (0.08F / 1.04F - 0.04F)) / 0.04F;
    EXPECT_NEAR(values[69].x, expectedReflectionRatio, 1.0e-5F);

    // Full coat, base IOR 1.5 / coat IOR 1.6. Reflection uses 16/15 (F0=1/961),
    // while transmission uses 1.5. Fractional transmission carries total*Twindow.
    ASSERT_GT(values[70].y, 0.0F);
    EXPECT_NEAR(values[70].x, 2.5F * 0.96F / 1.04F, 1.0e-5F);
    // In the optimized full-glass split, the transmission conditional is
    // Twindow/(1-Rwindow)=12/13 divided by 480/481, with total=2.
    ASSERT_GT(values[71].y, 0.0F);
    EXPECT_NEAR(values[71].x, 1.85F, 1.0e-5F);

    // Thin walls have identical absorption from either side, including under a coat.
    const float coatedCosT = std::sqrt(1.0F - 0.75F / (1.6F * 1.6F));
    const float coatedPath = 1.0F / coatedCosT;
    const float coatedRs = std::pow((0.5F - 1.6F * coatedCosT) / (0.5F + 1.6F * coatedCosT), 2.0F);
    const float coatedRp = std::pow((1.6F * 0.5F - coatedCosT) / (1.6F * 0.5F + coatedCosT), 2.0F);
    const float coatedF = 0.5F * (coatedRs + coatedRp);
    const float coatedWindowT = (1.0F - coatedF) / (1.0F + coatedF);
    const float expectedCoatedTint = 2.0F * std::pow(0.64F, coatedPath) * coatedWindowT;
    EXPECT_NEAR(values[72].x, expectedCoatedTint, 1.0e-5F);
    EXPECT_NEAR(values[72].y, expectedCoatedTint, 1.0e-5F);

    // At full thin-film weight the reference is (1-t)Ftf + t*Rwindow. The shader
    // recovers their shared microfacet scale from the solid no-film query and compares
    // the actual thin-wall result against that independently predicted value.
    ASSERT_GT(values[73].w, 0.0F);
    EXPECT_NEAR(values[73].z, values[73].y, std::abs(values[73].y) * 1.0e-6F);
    EXPECT_NEAR(values[73].x, 1.0F, 1.0e-5F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_BulkSubsurfaceEntryDoesNotDuplicateDielectricReflection) {
    const auto values = runShader("bsdf_measure_test.spv", 49U);
    ASSERT_EQ(values.size(), 49U);
    ASSERT_GT(values[48].y, 0.0F) << "bulk-SSS entry was not exercised";
    // specular=1 and SSS=1 give total=2. At normal incidence F=.04 and eta=1.5,
    // so the conditional substrate entry value is total*(1-F)/eta^2=.853333...
    EXPECT_NEAR(values[48].x, 0.85333333F, 1.0e-6F);
    EXPECT_EQ(values[48].z, 0.0F) << "the separate dielectric reflection lobe already owns external Fresnel reflection";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_BulkSubsurfaceColorMapsToSingleScatterAlbedo) {
    const auto values = runShader("bsdf_measure_test.spv", 48U);
    ASSERT_EQ(values.size(), 48U);
    ASSERT_GT(values[47].w, 0.0F) << "bulk-SSS medium entry was not exercised";
    // OpenPBR implementation notes eq. 48 + 50: the Hyperion/Arnold albedo inversion,
    // independently evaluated in binary64 for C=(.8,.5,.2), g=.25.
    EXPECT_NEAR(values[47].x, 0.99878133F, 2.0e-6F);
    EXPECT_NEAR(values[47].y, 0.97954724F, 2.0e-6F);
    EXPECT_NEAR(values[47].z, 0.86824083F, 2.0e-6F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_RoughTransmissionTirIsNotADeltaEvent) {
    const auto values = runShader("bsdf_measure_test.spv", 43U);
    ASSERT_EQ(values.size(), 43U);
    EXPECT_GT(values[42].y, 0.0F) << "rough exiting sampler was not exercised";
    EXPECT_EQ(values[42].z, 0.0F) << "rough TIR sampler produced a non-finite result";
    EXPECT_EQ(values[42].x, 0.0F)
        << "Adobe/PBRT reject failed rough refraction; a continuous rough direction is never delta";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_MediumExitInvertsEntryRadianceTransportOnlyOnExit) {
    const auto values = runShader("bsdf_measure_test.spv", 42U);
    ASSERT_EQ(values.size(), 42U);
    ASSERT_GT(values[40].y, 0.0F) << "normal-incidence exit branch was not exercised";
    EXPECT_NEAR(values[40].x, 2.25F, 1.0e-6F) << "air<-glass exit applies eta^2";
    if (values[40].w > 0.0F) {
        EXPECT_NEAR(values[40].z, 1.0F, 1.0e-6F) << "ordinary Fresnel reflection has no transport scale";
    }
    EXPECT_EQ(values[41].y, 0.0F) << "60 degrees inside IOR 1.5 must be TIR";
    EXPECT_NEAR(values[41].x, 1.0F, 1.0e-6F) << "TIR has no transmission transport scale";
    EXPECT_NEAR(values[41].z, -0.5F, 1.0e-6F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_NestedMediumStackRestoresOuterAndUsesRelativeIor) {
    const auto values = runShader("medium_state_test.spv", 7U);
    ASSERT_EQ(values.size(), 7U);
    EXPECT_FLOAT_EQ(values[0].x, 0.0F);
    EXPECT_FLOAT_EQ(values[0].y, 0.0F);
    EXPECT_FLOAT_EQ(values[0].z, 0.0F);
    EXPECT_FLOAT_EQ(values[1].x, 2.0F);
    EXPECT_FLOAT_EQ(values[1].y, 2.0F);
    EXPECT_FLOAT_EQ(values[1].z, 1.0F);
    EXPECT_FLOAT_EQ(values[1].w, 1.0F) << "third level must fail without mutating the stack";
    EXPECT_FLOAT_EQ(values[2].x, 1.0F);
    EXPECT_FLOAT_EQ(values[2].y, 1.0F);
    EXPECT_FLOAT_EQ(values[2].z, 1.0F) << "inner pop restores the outer medium, outer pop reaches air";
    const float expectedRadiance = std::pow(1.52F / 1.33F, 2.0F);
    EXPECT_FLOAT_EQ(values[3].y, 1.0F) << "glass-to-water normal exit was exercised";
    EXPECT_NEAR(values[3].x, expectedRadiance, 1.0e-6F);
    EXPECT_NEAR(values[3].z, 1.0F, 1.0e-6F);
    EXPECT_FLOAT_EQ(values[4].y, 1.0F);
    EXPECT_NEAR(values[4].x, 1.0F, 1.0e-6F) << "importance transport has no eta-squared multiplier";
    EXPECT_FLOAT_EQ(values[5].y, 0.0F) << "75 degrees from IOR 1.5 to 1.4 must be TIR";
    EXPECT_NEAR(values[5].x, 1.0F, 1.0e-6F);
    EXPECT_NEAR(values[5].z, -std::cos(1.308996939F), 1.0e-6F);
    EXPECT_FLOAT_EQ(values[6].x, 1.0F);
    EXPECT_FLOAT_EQ(values[6].y, 2.0F);
    EXPECT_FLOAT_EQ(values[6].z, 1.0F) << "out-of-order outer removal retains and then removes the inner medium";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_ContinuationOriginScalesWithFloatErrorWithoutMillimetreSkips) {
    const auto values = runShader("bsdf_measure_test.spv", 54U);
    ASSERT_EQ(values.size(), 54U);
    // One 10um near-origin offset serves ordinary and medium continuations; the coordinate-aware
    // term keeps the same guard effective when an absolute 10um offset would round away.
    EXPECT_NEAR(values[53].x, 1.0e-5F, 1.0e-8F);
    EXPECT_NEAR(values[53].y, -1.0e-5F, 1.0e-9F);
    EXPECT_GT(values[53].z, 0.0F) << "the offset must survive fp32 addition at coordinate 1e6";
    EXPECT_LT(values[53].z, 1.0F) << "coordinate scaling must remain a numerical guard, not a scene-scale displacement";
    EXPECT_EQ(values[53].w, 1.0F) << "null-scale, TIR-exit, and photon-source offsets must all survive at 1e6";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_CoatDarkeningBaseAlbedoIncludesNeutralTransmission) {
    const auto values = runShader("bsdf_measure_test.spv", 56U);
    ASSERT_EQ(values.size(), 56U);
    // OpenPBR 1.1.2 coat darkening: E_b is the normal-incidence albedo of the entire base,
    // blended from its component slabs. A fully transmitting dielectric must not have its
    // clear bulk darkened by an unrelated diffuse base_color texture (Adobe Eclair uses the
    // same neutral transmission contribution). With transmission=1, E_b is white.
    EXPECT_NEAR(values[54].x, 1.0F, 1.0e-6F);
    EXPECT_NEAR(values[54].y, 1.0F, 1.0e-6F);
    EXPECT_NEAR(values[54].z, 1.0F, 1.0e-6F);
    // Half opaque diffuse (base_color=.08,.3,.05), half neutral transmission.
    EXPECT_NEAR(values[55].x, 0.54F, 1.0e-6F);
    EXPECT_NEAR(values[55].y, 0.65F, 1.0e-6F);
    EXPECT_NEAR(values[55].z, 0.525F, 1.0e-6F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_PhotonFreeFlightWeightSeparatesScatteringAlbedo) {
    const auto values = runShader("bsdf_measure_test.spv", 62U);
    ASSERT_EQ(values.size(), 62U);
    const sm::float3 sigmaT{2.0F, 3.0F, 4.0F};
    const sm::float3 probabilities = sigmaT / 9.0F;
    const sm::float3 transmittance{std::exp(-0.4F), std::exp(-0.6F), std::exp(-0.8F)};
    const float pdf = sm::dot(probabilities, sigmaT * transmittance);
    EXPECT_NEAR(values[61].x, transmittance.x / pdf, 1.0e-6F);
    EXPECT_NEAR(values[61].y, 0.5F, 1.0e-6F);
    EXPECT_NEAR(values[61].z, 1.5F, 1.0e-6F);
    EXPECT_NEAR(values[61].w, 3.0F, 1.0e-6F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_ImportanceTransportUsesAdjointDielectricBtdf) {
    const auto values = runShader("bsdf_measure_test.spv", 61U);
    ASSERT_EQ(values.size(), 61U);
    ASSERT_GT(values[57].y, 0.0F);
    ASSERT_GT(values[58].y, 0.0F);
    ASSERT_GT(values[59].y, 0.0F);
    // PBRT-v4 DielectricBxDF: only Radiance divides by etap²; Importance has no eta factor.
    // SSS entry independently retains its lobe-PMF inverse 2 and Fresnel transmission .96.
    EXPECT_NEAR(values[57].x, 1.0F, 1.0e-5F);
    EXPECT_NEAR(values[58].x, 1.92F, 1.0e-5F);
    EXPECT_NEAR(values[59].x, 1.0F, 1.0e-5F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_HenyeyGreensteinEvaluationMatchesNormalizedPhaseFunction) {
    const auto values = runShader("bsdf_measure_test.spv", 61U);
    ASSERT_EQ(values.size(), 61U);
    EXPECT_NEAR(values[60].x, 1.0F / (4.0F * sm::pi<float>()), 1.0e-6F);
    EXPECT_NEAR(values[60].y, 1.5F / sm::pi<float>(), 1.0e-6F);
    EXPECT_NEAR(values[60].z, 1.0F / (18.0F * sm::pi<float>()), 1.0e-6F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_TransmittedVolumeEntryAndExitFollowRawSidedness) {
    const auto values = runShader("bsdf_measure_test.spv", 63U);
    ASSERT_EQ(values.size(), 63U);
    EXPECT_EQ(values[62].x, 0.0F) << "smooth/rough transmission and bulk SSS exits must clear the medium";
    EXPECT_GT(values[62].y, 0.0F);
    EXPECT_GT(values[62].z, 0.0F) << "entry samples were not exercised";
    EXPECT_GT(values[62].w, 0.0F) << "exit samples were not exercised";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_ShadowOriginFollowsReflectionOrTransmissionSide) {
    const auto values = runShader("bsdf_measure_test.spv", 64U);
    ASSERT_EQ(values.size(), 64U);
    EXPECT_NEAR(values[63].x, 1.0e-3F, 1.0e-8F);
    EXPECT_NEAR(values[63].y, -1.0e-3F, 1.0e-8F);
    EXPECT_NEAR(values[63].z, 10.0F - 2.0e-3F, 1.0e-6F);
    EXPECT_NEAR(values[63].w, values[63].z, 1.0e-7F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_CoatedTransmissionUsesAbsoluteInteriorIorForRefraction) {
    const auto values = runShader("bsdf_measure_test.spv", 53U);
    ASSERT_EQ(values.size(), 53U);
    ASSERT_GT(values[52].z, 0.0F) << "coated transmission samples were not exercised";
    // Adobe Eclair openpbr_bsdf.h: weighted absolute interior IOR is 1.122112414 for
    // specular_ior=1.001, specular_weight=.5, coat_ior=1.47, coat_weight=1.
    // Snell refraction of the 45-degree entry therefore gives this direction.
    EXPECT_NEAR(values[52].x, -0.63015681F, 1.0e-5F);
    EXPECT_NEAR(values[52].y, -0.77646790F, 1.0e-5F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_TapeMatchesAdobeWithinTransportAndLayerApproximations) {
    const auto values = runShader("bsdf_measure_test.spv", 52U);
    ASSERT_EQ(values.size(), 52U);
    constexpr float cos45 = 0.70710678F;
    constexpr float cosRefracted = 0.88168347F;
    const float reflection = values[49].y * cos45;
    const float diffuse = values[50].y;
    // Harmonia evaluates camera-radiance transport; Adobe's standalone BTDF is symmetric.
    const float transmission = values[51].y * cosRefracted * 2.25F;
    EXPECT_NEAR(reflection, 0.7914087772F, 0.7914087772F * 0.02F);
    EXPECT_NEAR(diffuse, 0.06776697189F, 0.06776697189F * 0.10F)
        << "The reduced-lobe substrate/layer approximations are not required to be identical";
    EXPECT_NEAR(transmission, 153.8998871F, 153.8998871F * 0.03F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_AdobeEclairDifferentialProbe) {
    const auto values = runShader("bsdf_measure_test.spv", 52U);
    ASSERT_EQ(values.size(), 52U);
    // Adobe openpbr-bsdf c91aad1d1ce1693e803f039d7c92c2965c4eb013, OpenPBR 1.1.1.
    // Full-material values include Adobe's production multiple-scattering lobes and are a
    // differential diagnostic, not an assertion that two different sampling PMFs must match.
    constexpr std::array<std::array<float, 3>, 17> adobeCos{{
        {8.850337982F, 8.850337982F, 8.850337982F},
        {0.2080281228F, 0.2080281228F, 0.2080281228F},
        {1718.873169F, 1718.873169F, 1718.873169F},
        {1.989436746F, 1.989436746F, 1.989436746F},
        {988.3170166F, 988.3170166F, 988.3170166F},
        {3.530912638F, 3.530912638F, 3.530912638F},
        {5.570073605F, 5.629783154F, 5.568669319F},
        {0.004202701151F, 0.03650648892F, 0.002792584011F},
        {219.5317841F, 333.3610535F, 219.5317841F},
        {5.608922005F, 5.69054985F, 5.608922005F},
        {0.02993844822F, 0.02993844822F, 0.02993844822F},
        {0.02948963828F, 0.02948963828F, 0.02948963828F},
        {15.41597557F, 5.915137768F, 2.072684526F},
        {0.01874166541F, 0.07671923935F, 0.01372060925F},
        {0.7914087772F, 0.7914087772F, 0.7914087772F},
        {0.06776697189F, 0.06776697189F, 0.06776697189F},
        {153.8998871F, 153.8998871F, 153.8998871F},
    }};
    constexpr std::array<float, 17> lightCos{0.5F,
                                             0.5F,
                                             1.0F,
                                             1.0F,
                                             0.88168347F,
                                             0.70710678F,
                                             0.70710678F,
                                             1.0F,
                                             0.88168347F,
                                             0.70710678F,
                                             0.5F,
                                             1.0F,
                                             0.5F,
                                             1.0F,
                                             0.70710678F,
                                             1.0F,
                                             0.88168347F};
    std::cout << std::setprecision(9) << "mode,adobe_cos,harmonia_cos,ratio,harmonia_pdf\n";
    for (std::size_t i = 0; i < adobeCos.size(); ++i) {
        const std::size_t mode = i < 10U ? i + 30U : (i < 14U ? i + 33U : i + 35U);
        const auto& v = values[mode];
        const float actual = v.y * lightCos[i];
        const float expected = adobeCos[i][1];
        std::cout << i << ',' << expected << ',' << actual << ',' << actual / expected << ',' << v.w << '\n';
        EXPECT_TRUE(std::isfinite(actual));
        EXPECT_TRUE(std::isfinite(v.w));
        if (i < 2U || i == 3U || i == 5U || i == 6U || (i >= 10U && i <= 13U)) {
            // Comparable dielectric/metal/fuzz/coated-opaque cases allow 5% for documented
            // multiple-scattering and layer-approximation differences. Transmission transport,
            // Adobe's view-dependent coat absorption, and its separate refraction-IOR convention
            // are intentionally diagnostics rather than equality requirements.
            EXPECT_NEAR(actual, expected, expected * 0.05F) << "Adobe-comparable case " << i;
        }
    }
}

/// The direction of anisotropy in the shipped BSDF. A light leaves the mirror direction of an
/// anisotropic surface by 15 degrees, once toward the tangent of the frame and once toward its
/// bitangent. The response toward the tangent (mode 12) must be far larger than the one toward
/// the bitangent (13): OpenPBR stretches the NDF, and with it the highlight, along the tangent
/// (`alphaX` is the larger roughness), and puts the grooves along the bitangent. Without
/// anisotropy both tilts give the same response (14, 15). With the frame turned by 90 degrees
/// (16, 17) the same two world directions swap roles, so the stretch follows the frame, not
/// the world.
TEST_F(ShaderDispatchFixture, BsdfMeasure_AnisotropyStretchesTheHighlightAlongTheTangent) {
    const auto values = runShader("bsdf_measure_test.spv", 18U);
    ASSERT_EQ(values.size(), 18U);
    const auto specular = [&values](std::size_t mode) { return values[mode].x; };
    ASSERT_GT(specular(12), 0.0F);
    ASSERT_GT(specular(13), 0.0F);
    RecordProperty("response_toward_tangent", specular(12));
    RecordProperty("response_toward_bitangent", specular(13));
    RecordProperty("response_ratio", specular(12) / specular(13));
    EXPECT_GT(specular(12) / specular(13), 100.0F);
    EXPECT_NEAR(specular(14) / specular(15), 1.0F, 1.0e-3F);
    EXPECT_NEAR(specular(17) / specular(12), 1.0F, 1.0e-3F);
    EXPECT_NEAR(specular(16) / specular(13), 1.0F, 1.0e-3F);
}
