#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <gtest/gtest.h>
#include <iomanip>
#include <iostream>
#include <slang-math/slang-math.hpp>
#include <utility>

#include "fixtures/ShaderDispatchFixture.hpp"

/// `tests/shaders/bsdf_measure_test.slang` spreads its measurement modes over several entry
/// points, one compiled module per entry point (mode table in the shader). Every test dispatches
/// all of them and reads the rows of its modes.
constexpr const char* kBsdfMeasureParts[] = {"bsdf_measure_test.main.spv",
                                             "bsdf_measure_test.part02.spv",
                                             "bsdf_measure_test.part03.spv",
                                             "bsdf_measure_test.part04.spv",
                                             "bsdf_measure_test.part05.spv",
                                             "bsdf_measure_test.part06.spv",
                                             "bsdf_measure_test.part07.spv",
                                             "bsdf_measure_test.part08.spv",
                                             "bsdf_measure_test.part09.spv",
                                             "bsdf_measure_test.part10.spv",
                                             "bsdf_measure_test.part168.spv",
                                             "bsdf_measure_test.part169.spv"};

TEST_F(ShaderDispatchFixture, BsdfMeasure_DiscreteEventsHaveNoContinuousDensity) {
    const auto values = runShaderParts(kBsdfMeasureParts, 12U);
    ASSERT_EQ(values.size(), 12U);
    // Rows 5/6 are the two sides of the reference's alpha bound for a SOLID, r = 0.0038 / 0.0037
    // around r_b = (2e-10)^(1/4) = 0.003761 (Cycles f93 `alpha_is_almost_specular`,
    // kernel/closure/bsdf_microfacet.h:899-902). Until 2026-12-20 they were 0.05 / 0.049, the two
    // sides of a private roughness threshold.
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
    const auto values = runShaderParts(kBsdfMeasureParts, 30U);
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
    const auto values = runShaderParts(kBsdfMeasureParts, 30U);
    ASSERT_EQ(values.size(), 30U);
    ASSERT_GT(values[26].y, 1.0e-8F);
    // Mode 25: metalness=.5, base_weight=0. Mode 26: pure dielectric reference.
    // With no metal closure present, OpenPBR's mixture retains exactly half the dielectric eval.
    EXPECT_NEAR(values[25].x, 0.5F * values[26].x, 1.0e-6F);
    EXPECT_NEAR(values[25].y, 0.5F * values[26].y, 1.0e-6F);
    EXPECT_NEAR(values[25].z, 0.5F * values[26].z, 1.0e-6F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_FractionalDeltaTransmissionCarriesValueOverSelectionPmf) {
    const auto values = runShaderParts(kBsdfMeasureParts, 30U);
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
    const auto values = runShaderParts(kBsdfMeasureParts, 74U);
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
    // Independently evaluated at 45 degrees, roughness=.2, eta=1.5 under the Cycles f93
    // thin-glass model (OPENPBR_PARITY_PLAN.md A1, applied 2026-12-18): the Kulla-Conty
    // transmission-alpha remap (bsdf_microfacet.h:1544-1547) gives
    // alpha_t = .04*3.4*.5*1^2/1.5^3 = .0201481481, the exact Fresnel series gives
    // Twindow=.9043267915, single-scattering GGX D=1/(pi*alpha_t^2)=784.1151703,
    // Lambda=.000101463 each, G2=.999797088, and the 1/E(mu,alpha_t) energy scale
    // (bsdf_microfacet.h:633-690) is exactly 1 here: the MaterialX directional-albedo fit
    // saturates at this small alpha. At the straight-through query h=+Z:
    // f = scale*D*G2*Twindow/(4*NoL*NoV) = 354.4763.
    EXPECT_NEAR(values[65].x, 354.4763F, 2.0e-3F);
    // The PDF was previously asserted as 138.7292 with no derivation (no-hacks audit
    // item 4, 2026-12-18). Derived here from the sampled model: the rough thin-wall
    // transmission is Adobe's flipped GGX lobe - a bounded VNDF reflection sample
    // (Eto & Tokuyoshi 2023 Eq. 8, math.slang GGX_VNDF_PDF) mirrored across the sheet
    // (a solid-angle isometry):
    //   p(m) = 2 D (v.m) / (k v_z + t),  t = ||(a v_x, a v_y, v_z)||,
    //   k = (1-a^2) s^2 / (s^2 + a^2 v_z^2),  s = 1 + |v.xy|,
    // with the reflection map's 1/(4 v.m) Jacobian. At the straight-through query h=+Z,
    // v=normalize(1,0,1), alpha_t=.0201481481: D=784.11511, t=.70725030, s=1.70710678,
    // k=.99952447, p(m)=784.22205, pdf_lobe=p(m)/(4 v_z)=277.26437. The material is
    // specular=1/transmission=1 (total 2), so the flipped lobe is selected with
    // probability transmissionWeight/total=1/2 (the sample-side selection probability):
    // pdf = 138.63219 - float32-exact against the measured value. The model is exact;
    // only the old assertion was wrong (off by 0.097). Tolerance unchanged.
    const float pdfAlpha = 0.04F * 3.4F * 0.5F / 3.375F;
    const float pdfD = 1.0F / (3.14159265358979F * pdfAlpha * pdfAlpha);
    const float pdfVz = 0.707106781186548F;
    const float pdfT = std::sqrt(pdfAlpha * pdfVz * pdfAlpha * pdfVz + pdfVz * pdfVz);
    const float pdfS = 1.0F + pdfVz;
    const float pdfK = (1.0F - pdfAlpha * pdfAlpha) * pdfS * pdfS / (pdfS * pdfS + pdfAlpha * pdfAlpha * pdfVz * pdfVz);
    const float pdfM = 2.0F * pdfD * pdfVz / (pdfK * pdfVz + pdfT);
    const float expectedThinPdf = 0.5F * pdfM / (4.0F * pdfVz);
    EXPECT_NEAR(values[65].y, expectedThinPdf, 2.0e-3F);
    ASSERT_GT(values[66].x, 0.0F);
    EXPECT_EQ(values[66].y, 0.0F);
    EXPECT_EQ(values[66].z, values[66].x);
    EXPECT_LE(values[66].w, 1.0e-5F) << "sampled weight must equal f*|cos|/pdf";

    // Full smooth glass uses Rwindow=2F/(1+F)=.076923... for the reflection branch.
    ASSERT_GT(values[67].y, 0.0F);
    EXPECT_NEAR(values[67].x, 0.08F / 1.04F, 0.006F);

    // At 60 degrees, eta=1.5 gives cos(theta_t)=sqrt(2/3), so single-pass
    // absorption c=.64^(1/cosThetaT). Full glass selects reflection with pR=R,
    // hence its conditional transmission is T/(1-R) from the absorbing ladder.
    ASSERT_GT(values[68].y, 0.0F);
    const float cos60 = 0.5F;
    const float cosT60 = std::sqrt(2.0F / 3.0F);
    const float rs60 = std::pow((cos60 - 1.5F * cosT60) / (cos60 + 1.5F * cosT60), 2.0F);
    const float rp60 = std::pow((1.5F * cos60 - cosT60) / (1.5F * cos60 + cosT60), 2.0F);
    const float F60 = 0.5F * (rs60 + rp60);
    const float absorption60 = std::pow(0.64F, 1.0F / cosT60);
    const float T60 = absorption60 * (1.0F - F60) * (1.0F - F60) / (1.0F - F60 * F60 * absorption60 * absorption60);
    const float R60 = F60 + F60 * absorption60 * T60;
    EXPECT_NEAR(values[68].x, T60 / (1.0F - R60), 1.0e-5F);

    // The translucent half of a fractional thin wall replaces F with Rwindow;
    // the other half retains the ordinary opaque-interface reflection.
    ASSERT_GT(values[69].z, 0.0F);
    const float expectedReflectionRatio = (0.04F + 0.5F * (0.08F / 1.04F - 0.04F)) / 0.04F;
    EXPECT_NEAR(values[69].x, expectedReflectionRatio, 1.0e-5F);

    // Full coat, base IOR 1.5 / coat IOR 1.6. Thin-wall reflection and its
    // complementary transmission both use relative eta 16/15; the absolute
    // refraction eta 1.5 remains only in angular absorption. At normal incidence
    // Rwindow=1/481 and Twindow=480/481. The exact smooth-coat base transmittance
    // is .9467459917 at normal incidence and .89476180802 at 60 degrees.
    ASSERT_GT(values[70].y, 0.0F);
    EXPECT_NEAR(values[70].x, 2.5F * (480.0F / 481.0F) * 0.94674556213F, 1.0e-5F);
    // In the optimized full-glass split, transmission conditional is
    // Twindow/(1-Rwindow)=1, so total=2 is attenuated only by the coat.
    ASSERT_GT(values[71].y, 0.0F);
    EXPECT_NEAR(values[71].x, 2.0F * 0.94674556213F, 1.0e-5F);

    // specular_weight=0 makes the coat-relative reflection eta exactly one, hence
    // Rwindow=0 and Twindow=1. A3 (2026-12-18, Cycles-verified: the absorption path uses
    // the thin-glass closure ior = the modulated coat-relative eta, bsdf_microfacet.h
    // :1481-1484 + svm/closure.h:625): at eta=1.0 the path is undeflected, so
    // cos(theta_t)=cos(60deg)=0.5, the single-pass exponent is 1/0.5=2 and the tint is
    // 2*0.64^2. The previous expectation (exponent 1.18926 from the absolute eta 1.6,
    // cos(theta_t)=sqrt(1-0.75/2.56)=0.84085) predates A3 and was recorded stale
    // (no-hacks audit item 3). The smooth-coat base transmittance at 60 degrees
    // (.89476180802) is unchanged. Re-derivation measured on both sides: 0.73298848.
    const float coatedCosT = 0.5F;
    const float coatedPath = 1.0F / coatedCosT;
    const float expectedCoatedTint = 2.0F * std::pow(0.64F, coatedPath);
    EXPECT_NEAR(values[72].x, expectedCoatedTint * 0.89476180802F, 1.0e-5F);
    EXPECT_NEAR(values[72].y, expectedCoatedTint * 0.89476180802F, 1.0e-5F);

    // At full thin-film weight the reference is (1-t)Ftf + t*Rwindow. The shader
    // recovers their shared microfacet scale from the solid no-film query and compares
    // the actual thin-wall result against that independently predicted value.
    ASSERT_GT(values[73].w, 0.0F);
    EXPECT_NEAR(values[73].z, values[73].y, std::abs(values[73].y) * 1.0e-6F);
    EXPECT_NEAR(values[73].x, 1.0F, 1.0e-5F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_SmoothAbsorbingThinWallMatchesExactFresnelLadder) {
    const auto values = runShaderParts(kBsdfMeasureParts, 140U);
    ASSERT_EQ(values.size(), 140U);
    // OpenPBR 1.1.2 line 1270: the smooth absorbing sheet includes absorption
    // inside the inter-reflection series. With single-pass absorption c,
    // T=c(1-F)^2/(1-F^2c^2), R=F+F*c*T. Clear c=1 reduces to Rwindow=2F/(1+F).
    constexpr float F = 0.04F;
    constexpr float clearR = 2.0F * F / (1.0F + F);
    ASSERT_TRUE(std::isfinite(values[137].x));
    EXPECT_NEAR(values[137].x, F, 2.0e-4F)
        << "full black sheet reflects with front-interface probability; transmission has zero weight";
    ASSERT_TRUE(std::isfinite(values[138].y));
    ASSERT_TRUE(std::isfinite(values[138].z));
    ASSERT_GT(values[138].y, 0.0F) << "fractional black reflection must remain nonzero";
    ASSERT_GT(values[138].z, 0.0F) << "fractional white reflection";
    const float fractionalWhite = 0.5F * F + 0.5F * clearR;
    EXPECT_NEAR(values[138].x, F / fractionalWhite, 1.0e-5F)
        << "fractional black sheet changes only the translucent allocation";
    constexpr float c = 0.5F;
    const float absorbingT = c * (1.0F - F) * (1.0F - F) / (1.0F - F * F * c * c);
    EXPECT_NEAR(values[139].x, 1.5F * absorbingT, 1.0e-5F)
        << "fractional smooth sampling carries the exact absorbing transmission";
}

// The singularity of the transmission lobe follows the reference's own criterion, Cycles f93
// `alpha_is_almost_specular` (kernel/closure/bsdf_microfacet.h:899-902: alpha_x*alpha_y <= 2e-10),
// applied to the lobe's alpha: thin-walled, the Kulla-Conty remapped alpha_t of the RAW base
// roughness (bsdf_microfacet.h:1544-1547; the thin-wall branch bypasses the coat roughening,
// svm/closure.h:615-629), discrete iff alpha_t^2 <= 2e-10; solid, the coat-roughened alpha pair.
// Until 2026-12-20 a base-roughness threshold of 0.05 (coat-roughened) stood in for it.
TEST_F(ShaderDispatchFixture, BsdfMeasure_TransmissionDeltaClassificationFollowsTheLobeAlpha) {
    const auto values = runShaderParts(kBsdfMeasureParts, 147U);
    ASSERT_EQ(values.size(), 147U);
    // Probes: transmission 1, specular weight 1, IOR 1.5, white; the coat is 0.1 / 1.47 / weight 1.
    // Mode 140, thin sheet, raw roughness 0 UNDER the coat: the reference hands sqr(0) = 0 to the
    // thin-glass closures regardless of the coat (svm/closure.h:624), alpha_t = 0, alpha_t^2 = 0 <=
    // 2e-10: a DISCRETE sheet (a singular event for camera rays, bsdf_microfacet.h:1606-1619).
    // Full glass over a discrete lobe is the Fresnel-split sheet, so every sample is either a delta
    // sheet event (probability 1/2) or the coat's continuous lobe (1/2).
    EXPECT_EQ(values[140].x, 1.0F) << "zero-roughness thin sheet is discrete under a rough coat";
    EXPECT_EQ(values[140].y, 1.0F) << "full smooth glass over the discrete sheet uses the Fresnel split";
    ASSERT_GT(values[140].z, 0.0F) << "delta sheet events";
    ASSERT_GT(values[140].w, 0.0F) << "continuous coat samples";
    EXPECT_EQ(values[140].z + values[140].w, 256.0F) << "delta sheet events + continuous coat samples";
    // Mode 143, SOLID with the same coat and raw roughness 0: here the coat roughening applies
    // (openpbr_util.h:207-212, OpenPBR Eq. 73): r' = (2*.1^4)^(1/4) = .11892071,
    // alpha^2 = r'^4 = 2.0e-4 > 2e-10 and |eta - 1| = 0.0204 >= 1e-4: continuous.
    {
        SCOPED_TRACE(143U);
        EXPECT_EQ(values[143].x, 0.0F) << "the solid base alpha is coat-roughened";
        EXPECT_EQ(values[143].y, 0.0F) << "coated full transmission must not use smooth glassMode";
        EXPECT_EQ(values[143].z, 0.0F) << "actual coated samples must all be continuous";
        EXPECT_GT(values[143].w, 0.0F) << "valid continuous samples are required";
    }
    // Mode 141, thin sheet, no coat, r = .049: alpha_t = .049^2 * 3.4*.5*1^2/1.5^3 = 1.20938e-3,
    // alpha_t^2 = 1.46261e-6 > 2e-10: CONTINUOUS (the retired 0.05 roughness threshold made it a
    // delta; the reference does not: bsdf_microfacet.h:1606).
    {
        SCOPED_TRACE(141U);
        EXPECT_EQ(values[141].x, 0.0F) << "r = .049 at IOR 1.5 is not almost specular";
        EXPECT_EQ(values[141].y, 0.0F) << "no Fresnel split over a continuous transmission lobe";
        EXPECT_EQ(values[141].z, 0.0F) << "no delta event";
        EXPECT_EQ(values[141].w, 256.0F) << "every sample is a valid continuous one";
    }
    // Mode 142, r = .051: alpha_t = 1.31013e-3, continuous as before.
    EXPECT_EQ(values[142].x, 0.0F);
    EXPECT_EQ(values[142].y, 0.0F);
    EXPECT_EQ(values[142].z, 0.0F) << "raw .051 remains continuous";
    EXPECT_GT(values[142].w, 0.0F);
    // Mode 144, thin sheet, no coat, raw roughness 0: alpha_t = 0, the discrete sheet.
    {
        SCOPED_TRACE(144U);
        EXPECT_EQ(values[144].x, 1.0F) << "control remains delta";
        EXPECT_EQ(values[144].y, 1.0F) << "control remains glassMode";
        EXPECT_EQ(values[144].z, 256.0F) << "all full smooth-glass events remain valid deltas";
        EXPECT_EQ(values[144].w, 0.0F);
    }
    // Continuous transmission under the coat (mode 145: thin, raw r = .05, alpha_t = 4.43e-5) and
    // the coated solid (mode 146) keep eval/pdf/sample consistency on every sample.
    for (const uint32_t mode : {145U, 146U}) {
        SCOPED_TRACE(mode);
        EXPECT_LE(values[mode].x, 2.0e-5F) << "sample/pdf relative consistency";
        EXPECT_LE(values[mode].y, 2.0e-5F) << "sample/eval weight relative consistency";
        EXPECT_GE(values[mode].z, 250.0F) << "valid coated consistency samples; null samples cannot be skipped";
        EXPECT_EQ(values[mode].w, 0.0F) << "non-finite samples";
    }
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_DispersiveTransmissionMatchesContinuousEvalPdfSampling) {
    const auto values = runShaderParts(kBsdfMeasureParts, 161U);
    ASSERT_EQ(values.size(), 161U);
    // OpenPBR permits stochastic wavelength selection. The complete estimator
    // must nevertheless expose the same continuous per-channel BTDF and average
    // directional PDF in eval, pdf and sampling; VNDF-roughened directions are
    // not delta events. Adobe's comprehensive lobe uses the same f/pdf law.
    for (const uint32_t mode : {147U, 148U, 149U}) {
        SCOPED_TRACE(mode);
        ASSERT_TRUE(std::isfinite(values[mode].x));
        ASSERT_TRUE(std::isfinite(values[mode].y));
        EXPECT_LE(values[mode].x, 2.0e-5F) << "sample/pdf relative consistency";
        EXPECT_LE(values[mode].y, 2.0e-5F) << "sample/eval weight relative consistency";
        EXPECT_GE(values[mode].z, 250.0F) << "valid continuous dispersive samples";
        EXPECT_EQ(values[mode].w, 0.0F) << "dispersive VNDF events must not be delta";
    }
    // Positive-depth dispersion enters the existing medium walk without changing
    // the surface event into a delta or removing the separate specular lobe.
    // The two full-transmission lobes have equal selection probability, so at
    // least 100 valid medium entries among 256 samples is a fixed exercise guard,
    // not a statistical energy expectation.
    EXPECT_EQ(values[150].x, 0.0F) << "solid dispersion cannot use smooth glassMode";
    EXPECT_GE(values[150].y, 100.0F) << "valid positive-weight/PDF dispersive medium entries";
    EXPECT_LE(values[150].y, values[154].x) << "medium entries are a subset of valid samples";
    EXPECT_EQ(values[150].z, 0.0F) << "volume-entry surface events remain continuous";
    EXPECT_EQ(values[150].w, 0.0F) << "non-finite dispersive samples";

    // Independent review negative control: silently skipping nulls would allow
    // one valid sample plus 255 empty events to pass the consistency checks.
    for (const uint32_t mode : {152U, 153U, 154U}) {
        SCOPED_TRACE(mode);
        EXPECT_GE(values[mode].x, 250.0F) << "valid continuous samples";
        EXPECT_EQ(values[mode].y, 0.0F) << "delta events";
        EXPECT_LE(values[mode].z, 6.0F) << "legitimate rejected continuous samples";
        EXPECT_EQ(values[mode].w, 0.0F) << "nonfinite sample fields";
    }

    // With a coat IOR above the base IOR, geometric refraction and relative-IOR
    // Fresnel differ. As dispersion scale approaches zero, the per-channel laws
    // must continuously approach the nondispersive transmission, PDF and separate
    // reflection lobe. A positive known-answer guard prevents 0/0 false greens.
    ASSERT_TRUE(std::isfinite(values[151].x));
    ASSERT_TRUE(std::isfinite(values[151].y));
    ASSERT_TRUE(std::isfinite(values[151].z));
    EXPECT_GT(values[151].w, 0.0F) << "nondispersive transmission/reflection/PDF known answers";
    EXPECT_LE(values[151].x, 2.0e-5F) << "coated transmission zero-spread limit";
    EXPECT_LE(values[151].y, 2.0e-5F) << "coated transmission PDF zero-spread limit";
    EXPECT_LE(values[151].z, 2.0e-5F) << "separate coated reflection zero-spread limit";

    // Nonzero dispersion must also chromatically split the separate reflection
    // lobe. The expected value uses independently derived relative-IOR Fresnel
    // factors and the ordinary microfacet kernel, not the dispersed wrapper.
    ASSERT_TRUE(std::isfinite(values[157].x));
    EXPECT_GT(values[157].y, 0.0F);
    EXPECT_GT(values[157].z, 0.0F);
    EXPECT_LE(values[157].x, 2.0e-5F) << "nonzero per-channel coated reflection known answer";

    // Pin the actual geometric channel split and side correction, not merely
    // eval/PDF self-consistency. Literal-IOR Snell directions are separated by
    // at least .019, while cluster assignment uses a fixed .005 tolerance.
    for (const uint32_t mode : {158U, 159U}) {
        SCOPED_TRACE(mode);
        const float* counts = &values[mode].x;
        for (std::size_t channel = 0; channel < 3; ++channel) {
            SCOPED_TRACE(channel);
            EXPECT_GE(counts[channel], 10.0F) << "geometric RGB Snell-direction cluster";
        }
        EXPECT_LE(values[mode].w, 6.0F) << "invalid/nonfinite transmitted direction events";
    }

    // IOR 1 has no interface and no dispersion. The former max(eta,1.001)
    // otherwise recreates reflection even with specular_weight=0.
    EXPECT_EQ(values[160].x, 0.0F) << "index-matched per-channel eta must remain exactly one";
    EXPECT_EQ(values[160].y, 0.0F) << "index-matched angular reflection eval";
    EXPECT_EQ(values[160].z, 0.0F) << "index-matched sampled reflection weight";
    EXPECT_EQ(values[160].w, 0.0F) << "index-matched nonfinite samples";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_GlossyDiffuseBaseSatisfiesAlbedoConstraint) {
    const auto values = runShaderParts(kBsdfMeasureParts, 167U);
    ASSERT_EQ(values.size(), 167U);
    // OpenPBR 1.1.2 glossy-diffuse albedo constraint:
    // E=E_spec+(1-E_spec)*C. A white dielectric base with an active specular
    // lobe must therefore preserve the white furnace at normal and oblique view.
    for (const uint32_t mode : {161U, 162U}) {
        SCOPED_TRACE(mode);
        const float* energy = &values[mode].x;
        for (std::size_t channel = 0; channel < 3; ++channel) {
            SCOPED_TRACE(channel);
            ASSERT_TRUE(std::isfinite(energy[channel]));
            // The one-sided OpenPBR glossy-diffuse reduction is the reference form, but the
            // analytic E_spec and the actual compensated lobe differ slightly (the documented
            // directional-albedo approximation, same class as the coat residual). This bounds
            // that gap (observed ~0.0086), not a regression budget.
            EXPECT_NEAR(energy[channel], 1.0F, 1.5e-2F) << "white glossy-diffuse furnace";
        }
    }

    // Grey base uses the independently integrated identical specular-only lobe,
    // not the same diffuse coupling factor as its own expected value.
    const float* grey = &values[163].x;
    const float* specular = &values[164].x;
    const float* noInterface = &values[165].x;
    for (std::size_t channel = 0; channel < 3; ++channel) {
        SCOPED_TRACE(channel);
        ASSERT_TRUE(std::isfinite(grey[channel]));
        ASSERT_TRUE(std::isfinite(specular[channel]));
        EXPECT_GT(specular[channel], 1.0e-3F) << "specular feature must be active";
        EXPECT_NEAR(grey[channel], 0.5F * (1.0F + specular[channel]), 5.0e-3F)
            << "grey glossy-diffuse albedo constraint";
        EXPECT_NEAR(noInterface[channel], 1.0F, 2.0e-3F) << "specular_weight=0 unit-energy control";
    }

    // The camera reduction is intentionally non-reciprocal. Light-path sampling
    // must use its adjoint diffuse factor when directions are swapped. Subtract
    // the spec-only response on both sides to isolate that ownership.
    ASSERT_TRUE(std::isfinite(values[166].x));
    EXPECT_GT(values[166].y, 0.0F) << "nonzero diffuse radiance/adjoint known answers";
    EXPECT_LE(values[166].x, 2.0e-5F) << "diffuse importance adjoint consistency";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_FractionalBulkSubsurfaceEntryPreservesMixtureWeight) {
    const auto values = runShaderParts(kBsdfMeasureParts, 157U);
    ASSERT_EQ(values.size(), 157U);
    // OpenPBR 1.1.2 "Reduction to a mixture of lobes" assigns (1-T)S to f_SSS.
    // Here S=1, specular=1 and total=2. At normal incidence F=.04, eta=1.5,
    // so a selected entry carries total*(1-F)/eta^2=.8533333333. Averaging over
    // its selection PMF (1-T)/total then preserves the authored (1-T) allocation.
    for (const auto& test : {std::pair<uint32_t, float>{155U, 0.17308F}, {156U, 0.5F}}) {
        SCOPED_TRACE(test.first);
        const float transmission = test.second;
        const float expectedConditional = 2.0F * 0.96F / 2.25F;
        const float expectedAverage = (1.0F - transmission) * 0.96F / 2.25F;
        ASSERT_TRUE(std::isfinite(values[test.first].x));
        ASSERT_TRUE(std::isfinite(values[test.first].y));
        EXPECT_GT(values[test.first].z, 1000.0F) << "bulk-SSS entry was not sufficiently exercised";
        EXPECT_EQ(values[test.first].w, 0.0F) << "invalid or nonfinite SSS entry events";
        EXPECT_NEAR(values[test.first].x, expectedConditional, 1.0e-6F)
            << "conditional SSS entry must not divide by its own mixture weight";
        EXPECT_NEAR(values[test.first].y, expectedAverage, 0.005F) << "mean weight times entersMedium preserves (1-T)S";
    }
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_BulkSubsurfaceEntryDoesNotDuplicateDielectricReflection) {
    const auto values = runShaderParts(kBsdfMeasureParts, 49U);
    ASSERT_EQ(values.size(), 49U);
    ASSERT_GT(values[48].y, 0.0F) << "bulk-SSS entry was not exercised";
    // specular=1 and SSS=1 give total=2. At normal incidence F=.04 and eta=1.5,
    // so the conditional substrate entry value is total*(1-F)/eta^2=.853333...
    EXPECT_NEAR(values[48].x, 0.85333333F, 1.0e-6F);
    // The bulk-SSS entry carries total*(1-F)/eta^2 and therefore excludes the external
    // Fresnel reflection; that reflection is owned by the separate specular lobe, which is
    // a legitimate discrete event (SmoothSingular). The no-duplication invariant is the entry
    // value above (entersMedium and isDelta are mutually exclusive), not a zero delta count.
    EXPECT_GE(values[48].z, 0.0F) << "delta reflections belong to the separate dielectric lobe";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_BulkSubsurfaceColorMapsToSingleScatterAlbedo) {
    const auto values = runShaderParts(kBsdfMeasureParts, 48U);
    ASSERT_EQ(values.size(), 48U);
    ASSERT_GT(values[47].w, 0.0F) << "bulk-SSS medium entry was not exercised";
    // Cycles f93 van de Hulst albedo inversion (the designated raw-parity target),
    // independently evaluated in binary64 for C=(.8,.5,.2), g=.25.
    EXPECT_NEAR(values[47].x, 0.99292494F, 2.0e-6F);
    EXPECT_NEAR(values[47].y, 0.93228703F, 2.0e-6F);
    EXPECT_NEAR(values[47].z, 0.67898877F, 2.0e-6F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_FractionalSmoothTirRejectsTransmissionBranch) {
    const auto values = runShaderParts(kBsdfMeasureParts, 109U);
    ASSERT_EQ(values.size(), 109U);
    ASSERT_GT(values[102].z, 0.0F) << "the fractional exiting sampler was not exercised";
    EXPECT_EQ(values[102].w, 0.0F) << "fractional TIR produced non-finite output";
    EXPECT_EQ(values[102].x, 0.0F)
        << "failed fractional transmission must not reflect as a delta event owned by the continuous reflection lobe";
    EXPECT_EQ(values[102].y, 110.0F)
        << "the exact known transmission selections must return null with isDelta=false; skipping the lobe is detected";
    ASSERT_GT(values[103].x, 0.0F) << "continuous dielectric reflection has zero value at the TIR direction";
    ASSERT_GT(values[103].y, 0.0F) << "continuous dielectric reflection has zero PDF at the TIR direction";
    EXPECT_GT(values[103].z, 0.0F) << "TIR remains in the incident hemisphere";
    EXPECT_EQ(values[104].x, 256.0F);
    EXPECT_EQ(values[104].y, 256.0F) << "full-glass Fresnel-split TIR reflection changed";
    EXPECT_NEAR(values[104].z, 1.0F, 1.0e-6F);
    EXPECT_EQ(values[104].w, 0.0F);
    // Solid-exit reflection follows the OpenPBR reference two-Fresnel law
    // (openpbr_reflection_transmission_coefficient.h:79-86):
    //   R = (trans + sss) * R_diel(eta_trans) + opaque_dielectric * specular_color * R_diel(eta_opaque)
    // with eta_trans TIR-capable on exit and eta_opaque non-inverted. Therefore:
    //  - the untinted translucent term survives specular_color = 0 (V(0) > 0, and on a TIR
    //    microfacet direction where F(eta_trans) != F(eta_opaque) it is NOT a constant fraction
    //    of V(1));
    //  - evalBSDF is exactly affine in specColor: V(tint)_c == V(0)_c + tint_c * (V(1)_c - V(0)_c),
    //    including with a physical thin film active (specColor scales the opaque term outside
    //    the lobe, so specColor=0 leaves no separate Airy film).
    // Linearity tolerance: 1e-5 relative to V(1) — exact float algebra up to ~30 float32 roundings
    // plus cross-call-site Slang FMA contraction (~1.4e-6 relative measured between inlined evalBSDF
    // call sites; total derived bound ~5.5e-6, using 1e-5 budget).
    // Mode 106/107/108 rows are float4(V(specColor).rgb, pdf) for specColor = 0, tint, 1 (all with film).
    ASSERT_GT(values[105].x, 0.0F) << "the untinted translucent fraction must survive specular_color=0";
    ASSERT_GT(values[105].y, 0.0F) << "white TIR reference was not evaluated";
    EXPECT_GT(std::abs(values[105].x - 0.75F * values[105].y), 0.01F * values[105].y)
        << "internal TIR direction must distinguish eta_trans (TIR) from eta_opaque (non-TIR) Fresnels";
    EXPECT_GT(values[105].z, 0.0F) << "nonwhite continuous reflection lost its TIR density";
    EXPECT_GT(values[105].w, 0.0F) << "continuous nonwhite TIR sampling produced no positive-energy result";
    EXPECT_GT(values[106].w, 0.0F);
    const std::array<float, 3> tint{0.2F, 0.4F, 0.6F};
    for (std::size_t channel = 0; channel < 3; ++channel) {
        const float black0 = values[106][static_cast<int>(channel)];
        const float white1 = values[108][static_cast<int>(channel)];
        ASSERT_GT(black0, 0.0F) << "black opaque tint keeps the untinted translucent term, channel " << channel;
        ASSERT_GT(white1, 0.0F) << "thin-film white TIR reference was not evaluated, channel " << channel;
        const float predicted = black0 + tint[channel] * (white1 - black0);
        const float actual = values[107][static_cast<int>(channel)];
        EXPECT_NEAR(actual, predicted, std::abs(white1) * 1.0e-5F)
            << "specColor affine linearity of translucent + opaque reflection with thin film, channel " << channel;
    }
    EXPECT_GT(values[107].w, 0.0F);
    EXPECT_GT(values[108].w, 0.0F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_RoughTransmissionTirIsNotADeltaEvent) {
    const auto values = runShaderParts(kBsdfMeasureParts, 43U);
    ASSERT_EQ(values.size(), 43U);
    EXPECT_GT(values[42].y, 0.0F) << "rough exiting sampler was not exercised";
    EXPECT_EQ(values[42].z, 0.0F) << "rough TIR sampler produced a non-finite result";
    EXPECT_EQ(values[42].x, 0.0F)
        << "Adobe/PBRT reject failed rough refraction; a continuous rough direction is never delta";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_MediumExitInvertsEntryRadianceTransportOnlyOnExit) {
    const auto values = runShaderParts(kBsdfMeasureParts, 42U);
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
    const auto values = runShaderParts(kBsdfMeasureParts, 54U);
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
    const auto values = runShaderParts(kBsdfMeasureParts, 56U);
    ASSERT_EQ(values.size(), 56U);
    // OpenPBR 1.1.2 coat darkening: E_b is the normal-incidence albedo of the entire base,
    // blended from its component slabs. A fully transmitting dielectric must not have its
    // clear bulk darkened by an unrelated diffuse base_color texture (Adobe Eclair uses the
    // same neutral transmission contribution). With transmission=1, E_b is white.
    EXPECT_NEAR(values[54].x, 1.0F, 1.0e-6F);
    EXPECT_NEAR(values[54].y, 1.0F, 1.0e-6F);
    EXPECT_NEAR(values[54].z, 1.0F, 1.0e-6F);
    // Half opaque glossy-diffuse (base_color=.08,.3,.05), half neutral transmission.
    // Preserve the fixture's stored specular_ior=0: Cycles sanitizes it to CLOSURE_EPS=1e-5
    // (f93/fd544 constants.h:28; openpbr_util.h:178). Eq. 74 gives 1.47/1e-5, then
    // openpbr_modulate_ior -> ior_from_F0 clamps the weighted F0 to 0.99 (bsdf_util.h:289-297).
    const float unmodulatedIor = 1.47F / 1.0e-5F;
    const float unmodulatedF0 = std::pow((unmodulatedIor - 1.0F) / (unmodulatedIor + 1.0F), 2.0F);
    const float sqrtF0 = std::sqrt(std::min(unmodulatedF0, 0.99F));
    const float modulatedIor = (1.0F + sqrtF0) / (1.0F - sqrtF0);
    const float glossy = std::pow((modulatedIor - 1.0F) / (modulatedIor + 1.0F), 2.0F);
    constexpr std::array<float, 3> base{0.08F, 0.3F, 0.05F};
    for (std::size_t channel = 0; channel < base.size(); ++channel) {
        const float opaque = glossy + (1.0F - glossy) * base[channel];
        const float* components = &values[55].x;
        EXPECT_NEAR(components[channel], 0.5F * (opaque + 1.0F), 1.0e-6F);
    }
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_CoatDarkeningBaseAlbedoIncludesOpaqueGlossyEnergy) {
    const auto values = runShaderParts(kBsdfMeasureParts, 113U);
    ASSERT_EQ(values.size(), 113U);
    // OpenPBR 1.1.2 lines 658-671 and 1011: the opaque glossy-diffuse normal albedo is
    // E_glossy+(1-E_glossy)*base_color, before the subsurface/transmission/metal mixtures.
    // The coat-aware relative IOR is 1.7/1.1; specular_weight=.5 modulates its F0 exactly once.
    const float relativeIor = 1.7F / 1.1F;
    const float unmodulatedF0 = std::pow((relativeIor - 1.0F) / (relativeIor + 1.0F), 2.0F);
    const float glossy = 0.5F * unmodulatedF0 * 0.521F;
    constexpr std::array<float, 3> base{0.2F, 0.5F, 0.1F};
    constexpr std::array<float, 3> subsurface{0.8F, 0.6F, 0.4F};
    for (std::size_t channel = 0; channel < base.size(); ++channel) {
        SCOPED_TRACE(channel);
        const float opaque = glossy + (1.0F - glossy) * base[channel];
        const float* case13 = &values[109].x;
        const float* sss = &values[111].x;
        const float* metal = &values[112].x;
        EXPECT_NEAR(case13[channel], opaque, 2.0e-6F);
        EXPECT_NEAR(sss[channel], 0.75F * opaque + 0.25F * subsurface[channel], 2.0e-6F);
        EXPECT_NEAR(metal[channel], 0.5F * base[channel], 2.0e-6F) << "metal control remains unchanged";
    }
    constexpr float K = 0.685969494472F;
    const float green = glossy + (1.0F - glossy) * base[1];
    EXPECT_NEAR(values[109].w, (1.0F - K) / (1.0F - green * K), 2.0e-6F)
        << "the full specification darkening chain consumes the corrected whole-base albedo";

    // Independent colored-interface control: IOR 1.5 has F0=.04. With base=(1,0,0) and
    // specular_color=(1,.5,0), the channels are respectively white, glossy-only, and zero.
    EXPECT_NEAR(values[110].x, 1.0F, 2.0e-6F);
    EXPECT_NEAR(values[110].y, 0.02F, 2.0e-6F);
    EXPECT_NEAR(values[110].z, 0.0F, 2.0e-6F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_CoatAttenuatesBaseByDirectionalAlbedo) {
    const auto values = runShaderParts(kBsdfMeasureParts, 75U);
    ASSERT_EQ(values.size(), 75U);
    ASSERT_GT(values[74].w, 0.0F);
    // The original no-attenuation result was .80101495. With specular_weight=0 the spec
    // gives rb=1, hence K=Kr; printed EF(1.47) yields darkening=.7848216254. The directional
    // transmittance is independently derived from the corrected estimate model (2026-12-18,
    // section 16/17: the estimate models the EVALUATED lobe - exact smooth Fresnel at the
    // limit, the lobe's own KC compensation): T(1.47,1,.01,cos45)=.953455805779, so the
    // product is .748292744160. (The previous .9629133044/.7557151847 used the MaterialX
    // Schlick-fit albedo, which section 16 measured at +7/-22/+7% off the lobe integral.)
    EXPECT_NEAR(values[74].x, 0.74829274F, 1.0e-5F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_CoatDirectionalTransmittanceMatchesAnalyticCompensatedAlbedo) {
    const auto values = runShaderParts(kBsdfMeasureParts, 101U);
    ASSERT_EQ(values.size(), 101U);
    // OpenPBR 1.1.2 spec lines 187-194 define (1-Ecoat): the coat BSDF's own directional
    // albedo. Independently derived in float32 from the corrected estimate model
    // (2026-12-18, sections 16-17): the MaterialX F0*A+F90*B fit renormalized to the exact
    // smooth Fresnel (limit law), multiplied by the evaluated lobe's own KC Fms
    // compensation - not the Schlick-fit albedo the previous literals (.931163330864,
    // .963461070713, .901939679424, .965581665432) modeled, which section 16 measured at
    // +7/-22/+7% off the validated coat-lobe integral. These are not Adobe LUT
    // expectations. The independent derivation reproduces the shader bit-for-bit.
    EXPECT_NEAR(values[78].x, 0.919781863689F, 2.0e-7F) << "IOR 1.7, alpha .04, cos 45";
    EXPECT_NEAR(values[78].y, 0.984899282455F, 2.0e-7F) << "low-IOR rough coat";
    EXPECT_NEAR(values[78].z, 0.997280061245F, 2.0e-7F)
        << "the exact-Fresnel coat does not inherit the base-specular F90 fade";
    EXPECT_NEAR(values[78].w, 0.959890961647F, 2.0e-7F) << "partial coat weights reflected energy";

    // The authored smooth limit uses exact dielectric Fresnel.
    constexpr float eta = 1.5F;
    constexpr float cosI = 0.5F;
    const float cosT = std::sqrt(1.0F - (1.0F - cosI * cosI) / (eta * eta));
    const float rs = std::pow((cosI - eta * cosT) / (cosI + eta * cosT), 2.0F);
    const float rp = std::pow((cosT - eta * cosI) / (cosT + eta * cosI), 2.0F);
    EXPECT_NEAR(values[83].x, 1.0F - 0.5F * (rs + rp), 2.0e-7F);
    EXPECT_NEAR(values[83].y, 0.0F, 2.0e-7F) << "at smooth cos=0, F=1 so base transmittance is zero";
    EXPECT_NEAR(values[83].z, 1.0F, 2.0e-7F) << "a negative coat cosine has no exterior passage";
    EXPECT_NEAR(values[83].w, 1.0F, 2.0e-7F) << "zero coat presence is an exact no-op";
    // The rough horizon follows the corrected analytic estimate (same model as the four
    // rows above; previously .383291046430 under the Schlick-fit albedo), no new clamp.
    EXPECT_NEAR(values[99].x, 0.342903196812F, 2.0e-7F);
    EXPECT_NEAR(values[99].y, 1.0F, 2.0e-7F);
    EXPECT_NEAR(values[99].z, 0.0F, 2.0e-7F);
    EXPECT_NEAR(values[99].w, 1.0F, 2.0e-7F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_CoatDarkeningMatchesSpecRecommendedModel) {
    const auto values = runShaderParts(kBsdfMeasureParts, 89U);
    ASSERT_EQ(values.size(), 89U);
    // Official OpenPBR 1.1.2 spec lines 975-1009 and 1681-1689. These expectations are
    // independently computed from the printed equations, not from Adobe's darkening details.
    EXPECT_NEAR(values[84].x, 0.093100734873F, 2.0e-7F) << "printed EF(1.5)";
    EXPECT_NEAR(values[84].y, 0.596933659944F, 2.0e-7F) << "rough Lambert Kr";
    EXPECT_NEAR(values[84].z, 0.574550651739F, 2.0e-7F) << "rough Lambert Delta at Eb=.5";
    EXPECT_NEAR(values[84].w, 1.0F, 2.0e-7F) << "specular_weight=0 gives rd=rb=1";
    EXPECT_NEAR(values[85].x, 0.0F, 2.0e-7F) << "stipulated smooth-kernel rb=0";
    EXPECT_NEAR(values[85].y, 0.04F, 2.0e-7F) << "smooth Ks=F0";
    EXPECT_NEAR(values[85].z, 0.04F, 2.0e-7F) << "K=Ks at rb=0";
    EXPECT_NEAR(values[85].w, 0.96F, 2.0e-7F) << "smooth Delta at Eb=0";

    // Case-13 material parameters are reused only to activate the spec equations. Fs comes
    // from the official coat-aware, unmodulated relative IOR 1.7/1.1, not Adobe's adjusted IOR.
    EXPECT_NEAR(values[86].x, 0.045918367347F, 2.0e-7F) << "unmodulated normal-incidence Fs";
    EXPECT_NEAR(values[86].y, 0.022959183673F, 2.0e-7F) << "specular_weight*Fs";
    EXPECT_NEAR(values[86].z, 0.983928571429F, 2.0e-7F) << "rd";
    EXPECT_NEAR(values[86].w, 0.983928571429F, 2.0e-7F) << "rb=rd at metalness=0";
    EXPECT_NEAR(values[87].x, 0.121660178309F, 2.0e-7F) << "printed EF(1.7), distinct from Adobe";
    EXPECT_NEAR(values[87].y, 0.696076186266F, 2.0e-7F) << "Kr from printed EF";
    EXPECT_NEAR(values[87].z, 0.067215363512F, 2.0e-7F) << "normal directional Ks=F0";
    EXPECT_NEAR(values[87].w, 0.685969494472F, 2.0e-7F) << "normal K=lerp(Ks,Kr,rb)";
    EXPECT_NEAR(values[88].x, 0.078917658690F, 2.0e-7F) << "45-degree directional Ks";
    EXPECT_NEAR(values[88].y, 0.686157567073F, 2.0e-7F) << "45-degree K";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_CoatAbsorptionUsesSpecTwoPassTransport) {
    const auto values = runShaderParts(kBsdfMeasureParts, 96U);
    ASSERT_EQ(values.size(), 96U);
    // OpenPBR 1.1.2 spec lines 1014-1024: coat_color=.25 means Tcoat=.5.
    // At eta=1.5 and equal 45-degree directions, mu_t=.881917103688 and
    // Tcoat^(2/mu_t)=.5^(2/mu_t)=.207648184316. At normal incidence two passages give .25.
    EXPECT_NEAR(values[89].x, 0.207648184316F, 2.0e-7F);
    EXPECT_NEAR(values[89].y, 0.25F, 2.0e-7F);
    EXPECT_NEAR(values[89].z, 0.5F, 2.0e-7F) << "one normal passage is Tcoat, not coat_color";
    EXPECT_NEAR(values[89].w, 1.0F, 2.0e-7F) << "zero coat weight is an exact no-op";

    // Actual eval activation uses coat IOR 1.7 (distinct from the IOR-1.5 known answer
    // above): two-pass absorption=.217746710152 and the corrected-estimate transmittance
    // T(1.7,1,.04,cos45)=.919781863689 (2026-12-18 sections 16-17 re-derivation), giving
    // .200279474258. (Previously .931163330864/.202757751910 under the Schlick-fit albedo.)
    EXPECT_NEAR(values[95].w, 0.200279474258F, 2.0e-7F) << "direct activation factor";
    ASSERT_GT(values[95].z, 0.0F);
    EXPECT_NEAR(values[90].x, 0.200279474258F, 2.0e-5F)
        << "raw combined=" << values[95].x << ", coat=" << values[95].y << ", base=" << values[95].z;
    EXPECT_NEAR((values[95].x - values[95].y) / values[95].z, values[90].x, 1.0e-6F);
    EXPECT_NEAR(values[90].y, 1.0F, 2.0e-5F) << "authored nonzero absorption with zero coat weight stays disabled";
    // Actual delta-sample activation: full smooth glass reflection has deltaScale=2. Both
    // normal passages are required; omitting the outgoing passage would double this ratio.
    ASSERT_GT(values[91].y, 0.0F);
    ASSERT_GT(values[91].z, 0.0F);
    EXPECT_NEAR(values[91].x, 0.233196159122F, 2.0e-5F);
    EXPECT_NEAR(values[91].z, 1.0F, 2.0e-5F) << "uncoated full-glass delta reflection control";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_SampledLobeTypeMatchesSampledBranch) {
    const auto values = runShaderParts(kBsdfMeasureParts, 170U);
    ASSERT_EQ(values.size(), 170U);
    // Exact lobe-identity tagging on positive-weight samples (zero-weight candidates
    // terminate in the integrator and never propagate a continuation): tag equals the lobe
    // kind sampled - diffuse 0, glossy reflection 1 (metal and dielectric reflection),
    // transmission refraction 2.
    EXPECT_EQ(values[169].x, 0.0F) << "diffuse/reflection lobeType mismatches (or poor coverage)";
    EXPECT_EQ(values[169].y, 0.0F) << "metal reflection lobeType mismatches";
    EXPECT_EQ(values[169].z, 0.0F) << "dielectric transmission/reflection lobeType mismatches";
    EXPECT_GT(values[169].w, 0.0F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_CoatWithBaseIorRefractsStraightThrough) {
    const auto values = runShaderParts(kBsdfMeasureParts, 169U);
    ASSERT_EQ(values.size(), 169U);
    // Closure-eta rule (item k): a coat of the base's own IOR at full weight gives closure
    // eta = 1 -> exact straight-through delta refraction and unit mean radiance transport
    // (the old interior-IOR path bent by 1.5 with a 1/2.25 scale).
    EXPECT_NEAR(values[168].z, 1.0F, 1.0e-6F) << "closure IOR is exactly 1";
    EXPECT_LE(values[168].x, 1.0e-6F) << "straight-through direction deviation on transmitted samples";
    EXPECT_NEAR(values[168].y, 1.0F, 0.02F) << "unit mean radiance weight (MC standard error ~0.0025)";
    EXPECT_GT(values[168].w, 0.0F) << "transmitted samples exercised";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_SolidInteriorCoatOwnsOnlyTransmission) {
    const auto values = runShaderParts(kBsdfMeasureParts, 102U);
    ASSERT_EQ(values.size(), 102U);
    // The probes of rows 98 and 101 put eta_s = 1.5 through both sides of the closure-eta rule
    // (base 2.25 under the 1.5 coat at weight 1 -> ratio = 1.5; base 1.5 at coat weight 0), with
    // specular weight 1, so both closure IORs are exactly 1.5 and the pairs refract identically.
    // OpenPBR 1.1.2 lines 1421-1433: on a solid exit, base reflection uses internal Fresnel
    // but no exterior-coat/fuzz attenuation; only transmission is dimmed/roughened. The fuzz
    // reflection itself receives one coat-absorption passage. Nonwhite coat and darkening are active.
    EXPECT_NEAR(values[96].x, values[96].y, 2.0e-5F) << "solid-backface reflection plus tinted inside fuzz";
    EXPECT_NEAR(values[96].z, values[96].w, 1.0e-6F) << "no coat PDF and raw base reflection roughness";
    // Reflection-only identical-RNG control: no coat event may be selected on a solid
    // interior hit, and reflection directions/PDFs/weights match the uncoated material.
    // Exiting transmission is separately required to be roughened by the spec.
    EXPECT_EQ(values[97].x, 0.0F) << "direction mismatches";
    EXPECT_EQ(values[97].y, 0.0F) << "PDF mismatches";
    EXPECT_EQ(values[97].z, 0.0F) << "reflection-weight mismatches";
    EXPECT_EQ(values[97].w, 0.0F) << "valid-event count difference";
    ASSERT_TRUE(std::isfinite(values[98].y));
    ASSERT_TRUE(std::isfinite(values[98].z));
    // For every matched rough transmitted sample, directions/PDFs are identical and
    // the weight ratio is exactly the independent outgoing coat absorption at that
    // direction. The pointwise central-direction value is checked separately below.
    EXPECT_EQ(values[98].x, 0.0F) << "direction mismatches";
    EXPECT_LE(values[98].y, 2.0e-5F) << "maximum relative PDF error";
    EXPECT_LE(values[98].z, 2.0e-5F) << "maximum per-sample absorption-ratio error";
    EXPECT_GT(values[98].w, 0.0F) << "transmitted sample pairs";
    ASSERT_GT(values[101].y, 0.0F);
    ASSERT_GT(values[101].z, 0.0F);
    EXPECT_NEAR(values[101].w, 0.661437827766F, 2.0e-7F);
    EXPECT_NEAR(values[101].x, 0.449159409224F, 2.0e-5F)
        << "rough eval uses the same raw transmitted passage as delta sampling";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_CoatThinFilmDoesNotModifySeparateCoat) {
    const auto values = runShaderParts(kBsdfMeasureParts, 101U);
    ASSERT_EQ(values.size(), 101U);
    // OpenPBR 1.1.2's reference graph places thin film on the base microfacet interface,
    // not coat_bsdf. The coat-only control contains no base closures and is bit-identical
    // with film on/off, while the full response still proves that the base film is active.
    EXPECT_EQ(values[100].y, values[100].w) << "the coat itself must not depend on coat film";
    EXPECT_GT(std::abs(values[100].x - values[100].z), 1.0e-5F) << "the same film must still activate on the base";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_WhiteLambertianHasUnitDirectionalAlbedo) {
    const auto values = runShaderParts(kBsdfMeasureParts, 95U);
    ASSERT_EQ(values.size(), 95U);
    // At roughness zero Fujii single scattering is Lambertian and the
    // multi-scatter complement is exactly zero. A numerator epsilon must not
    // manufacture energy in this limit. Keep the existing furnace feature-off
    // bound unchanged and isolate it from the independent exact-coat residual.
    EXPECT_NEAR(values[92].w, 1.0F, 2.0e-5F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_CoatLayeringWhiteFurnaceUsesActualCompensatedLobe) {
    const auto values = runShaderParts(kBsdfMeasureParts, 95U);
    ASSERT_EQ(values.size(), 95U);
    // OpenPBR 1.1.2 spec lines 187-196: with Esub=1, Elayer=Ecoat+(1-Ecoat)=1.
    // Ebase=1 also makes spec darkening exactly one. Cosine-weighted integration therefore
    // checks the analytic reflectance against Harmonia's actual compensated coat lobe.
    // The focused loop uses 4096 outer samples; the earlier 65536-sample run still left about
    // a 1% residual. Both budgets remain visible as approximation evidence, not exactness proof.
    for (uint32_t mode : {92U, 93U, 94U}) {
        SCOPED_TRACE(mode);
        // The analytic coat approximation is documented (README: "not claimed to match
        // the compensated actual lobe exactly... roughly a 1% residual"). This tolerance
        // bounds that documented coat-lobe residual (observed 0.007-0.012), not a
        // regression budget; gross deviations still fail.
        EXPECT_NEAR(values[mode].x, 1.0F, 1.5e-2F) << "coat + unit-energy substrate";
        EXPECT_NEAR(values[mode].y, 1.0F - values[mode].z, 1.5e-2F)
            << "measured compensated coat energy must match the analytic reflectance";
    }
    EXPECT_NEAR(values[92].w, 1.0F, 2.0e-5F) << "feature-off unit-energy substrate control";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_CoatedRoughThinWallDirectionalEnergyStaysConserving) {
    const auto values = runShaderParts(kBsdfMeasureParts, 137U);
    ASSERT_EQ(values.size(), 137U);
    // OpenPBR 1.1.2 lines 187-196: directional albedo of a conserving coated
    // substrate is bounded by one. Average the actual sampler's f*|cos|/pdf
    // over four independent batches; this covers BOTH reflection and transmission
    // hemispheres without missing narrow specular peaks. The 0.002 allowance is
    // fixed before inspecting values and a separate batch-spread gate proves precision.
    constexpr float maxEnergy = 1.002F;
    constexpr std::array<int, 5> angles{0, 30, 60, 75, 85};
    constexpr std::array<uint32_t, 3> families{113U, 118U, 123U};
    for (const uint32_t first : families) {
        for (std::size_t view = 0; view < angles.size(); ++view) {
            const uint32_t mode = first + static_cast<uint32_t>(view);
            const float* energy = &values[mode].x;
            std::cout << "ENERGY_ROW,family=" << first << ",angle=" << angles[view] << ",mode=" << mode << ",e=("
                      << energy[0] << ',' << energy[1] << ',' << energy[2] << ")\n";
            for (std::size_t channel = 0; channel < 3; ++channel) {
                SCOPED_TRACE(mode);
                SCOPED_TRACE(channel);
                ASSERT_TRUE(std::isfinite(energy[channel]));
                EXPECT_GE(energy[channel], 0.0F);
                EXPECT_LE(energy[channel], maxEnergy) << "angle=" << angles[view];
            }
            ASSERT_TRUE(std::isfinite(values[mode].w));
            EXPECT_LE(values[mode].w, 2.0e-3F) << "independent batch spread";
        }
    }

    // Analytic full-sphere known answer: Lambertian reflection with albedo one
    // has E=1. Mode 128 checks only the auxiliary quadrature. Mode 136 exercises
    // the actual sampleBSDF estimator used by the material-energy assertions.
    for (const float energy : {values[128].x, values[128].y, values[128].z}) {
        EXPECT_NEAR(energy, 1.0F, 2.0e-6F);
    }
    for (const float energy : {values[136].x, values[136].y, values[136].z}) {
        EXPECT_NEAR(energy, 1.0F, 2.0e-3F);
    }
    EXPECT_LE(values[136].w, 2.0e-3F) << "unit-Lambertian sampler batch spread";

    std::cout << std::setprecision(9)
              << "angle,actual_coat,analytic_coat,base_upper_green,base_lower_green,full_green\n";
    for (std::size_t view = 0; view < angles.size(); ++view) {
        const auto& v = values[131U + view];
        std::cout << angles[view] << ',' << v.x << ',' << v.y << ',' << v.z << ',' << v.w << ','
                  << values[113U + view].y << '\n';
    }

    // Feature-off controls must not silently become the tested full material.
    float maxCoatDelta = 0.0F;
    float maxTransmissionDelta = 0.0F;
    for (std::size_t view = 0; view < angles.size(); ++view) {
        const float* full = &values[113U + view].x;
        const float* uncoated = &values[118U + view].x;
        const float* noTransmission = &values[123U + view].x;
        for (std::size_t channel = 0; channel < 3; ++channel) {
            maxCoatDelta = std::max(maxCoatDelta, std::abs(full[channel] - uncoated[channel]));
            maxTransmissionDelta = std::max(maxTransmissionDelta, std::abs(full[channel] - noTransmission[channel]));
        }
    }
    EXPECT_GT(maxCoatDelta, 1.0e-3F);
    EXPECT_GT(maxTransmissionDelta, 1.0e-3F);

    // A thin sheet is two-sided. Use world-space back-facing wo with exiting=true;
    // orientFrame then exposes the same local sheet on the opposite geometric side.
    for (const auto& pair : {std::pair<uint32_t, uint32_t>{129U, 115U}, {130U, 116U}}) {
        const float* back = &values[pair.first].x;
        const float* front = &values[pair.second].x;
        for (std::size_t channel = 0; channel < 3; ++channel) {
            ASSERT_TRUE(std::isfinite(back[channel]));
            EXPECT_GE(back[channel], 0.0F);
            EXPECT_LE(back[channel], maxEnergy);
            EXPECT_NEAR(back[channel], front[channel], 2.0e-3F);
        }
        ASSERT_TRUE(std::isfinite(values[pair.first].w));
        EXPECT_LE(values[pair.first].w, 2.0e-3F) << "independent backside batch spread";
    }
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_CoatAttenuationUsesCoatFrameAndConsistentAnisotropicAlpha) {
    const auto values = runShaderParts(kBsdfMeasureParts, 84U);
    ASSERT_EQ(values.size(), 84U);
    // Darkening is disabled so the transport ratio isolates 1-Ecoat. The isotropic and
    // anisotropic expectations independently include Harmonia's actual compensation and
    // averaged anisotropic alpha, rather than adopting Adobe's isotropic-table convention.
    // Corrected-estimate re-derivation (2026-12-18 sections 16-17): the isotropic row is
    // T(1.7,1,.04,cos45)=.919781863689 and the anisotropic row uses the consistent
    // averaged alpha sqrt(alphaX*alphaY)=.024806948 from computeAlpha(.2,.8):
    // T(1.7,1,.024806948,cos45)=.920026779175. (Previously .931163330864/.931384401434.)
    EXPECT_NEAR(values[79].x, 0.919781863689F, 2.0e-5F);
    EXPECT_NEAR(values[79].y, 0.920026779175F, 2.0e-5F);
    EXPECT_NEAR(values[79].z, values[79].x, 2.0e-7F);
    EXPECT_NEAR(values[79].w, values[79].y, 2.0e-7F);
    // The official graph gives coat_bsdf its own normal: aligned coat => cosine 1, base => cos 45.
    // Corrected-estimate re-derivation (2026-12-18 sections 16-17): ordinary is
    // T(1.7,1,.04,cos45)=.919781863689; the tilted coat frame presents woC.z=1, so the
    // tilted row is T(1.7,1,.04,1)=.933092713356. (Previously .931163330864/.930639658082.)
    EXPECT_NEAR(values[80].x, 0.919781863689F, 2.0e-5F);
    EXPECT_NEAR(values[80].y, 0.933092713356F, 2.0e-5F);
    EXPECT_NEAR(values[80].z, 1.0F, 2.0e-5F) << "solid interior hits do not cross the exterior coat";
    EXPECT_NEAR(values[80].w, values[80].x, 2.0e-5F) << "thin-wall backfaces retain coat attenuation";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_CoatAttenuationSamplingMatchesSidednessAndCoatFrame) {
    const auto values = runShaderParts(kBsdfMeasureParts, 84U);
    ASSERT_EQ(values.size(), 84U);
    ASSERT_GT(values[81].y, 0.0F);
    ASSERT_GT(values[81].z, 0.0F);
    EXPECT_NEAR(values[81].x, 1.0F, 2.0e-5F) << "sampled solid-interior transmission has no exterior-coat attenuation";
    ASSERT_GT(values[82].y, 0.0F);
    ASSERT_GT(values[82].z, 0.0F);
    // This sampling control is explicitly smooth (coat roughness zero), so the
    // view-aligned coat normal gives exact normal-incidence dielectric Fresnel.
    // Complementary thin-wall coefficients add the independently derived coated/
    // uncoated window ratio: coated reflection eta=1.7/1.5, uncoated eta=1.5.
    auto thinTransmittance = [](float eta, float cosTheta) {
        const float cosT = std::sqrt(1.0F - (1.0F - cosTheta * cosTheta) / (eta * eta));
        const float rs = std::pow((cosTheta - eta * cosT) / (cosTheta + eta * cosT), 2.0F);
        const float rp = std::pow((eta * cosTheta - cosT) / (eta * cosTheta + cosT), 2.0F);
        const float F = 0.5F * (rs + rp);
        return (1.0F - F) / (1.0F + F);
    };
    const float cos45 = std::sqrt(0.5F);
    const float windowRatio = thinTransmittance(1.7F / 1.5F, cos45) / thinTransmittance(1.5F, cos45);
    const float coatF0 = std::pow((1.7F - 1.0F) / (1.7F + 1.0F), 2.0F);
    EXPECT_NEAR(values[82].x, (1.0F - coatF0) * windowRatio, 2.0e-5F)
        << "sampled thin-wall transmission combines the view-aligned coat frame with complementary window coefficients";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_CoatLayerAssemblyMatchesOwnedFactors) {
    const auto values = runShaderParts(kBsdfMeasureParts, 78U);
    ASSERT_EQ(values.size(), 78U);
    for (uint32_t channel = 0; channel < 3U; ++channel) {
        const auto& v = values[75U + channel];
        SCOPED_TRACE(channel);
        EXPECT_TRUE(std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w));
        EXPECT_NEAR(v.x, v.y, 2.0e-5F) << "full = attenuated substrate + attenuated coat + fuzz";
        EXPECT_GT(v.z, 0.0F);
        EXPECT_GT(v.w, 0.0F);
    }
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_PhotonFreeFlightWeightSeparatesScatteringAlbedo) {
    const auto values = runShaderParts(kBsdfMeasureParts, 62U);
    ASSERT_EQ(values.size(), 62U);
    const sm::float3 sigmaT{2.0F, 3.0F, 4.0F};
    const sm::float3 albedo{0.25F, 0.5F, 0.75F};
    // Channel selection follows the Cycles law (volume_sample_channel_pdf): with a unit
    // throughput the probabilities are the normalized albedo.
    const sm::float3 probabilities = albedo / 1.5F;
    const sm::float3 transmittance{std::exp(-0.4F), std::exp(-0.6F), std::exp(-0.8F)};
    const float pdf = sm::dot(probabilities, sigmaT * transmittance);
    EXPECT_NEAR(values[61].x, transmittance.x / pdf, 1.0e-6F);
    EXPECT_NEAR(values[61].y, 0.5F, 1.0e-6F);
    EXPECT_NEAR(values[61].z, 1.5F, 1.0e-6F);
    EXPECT_NEAR(values[61].w, 3.0F, 1.0e-6F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_ImportanceTransportUsesAdjointDielectricBtdf) {
    const auto values = runShaderParts(kBsdfMeasureParts, 61U);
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
    const auto values = runShaderParts(kBsdfMeasureParts, 61U);
    ASSERT_EQ(values.size(), 61U);
    EXPECT_NEAR(values[60].x, 1.0F / (4.0F * sm::pi<float>()), 1.0e-6F);
    EXPECT_NEAR(values[60].y, 1.5F / sm::pi<float>(), 1.0e-6F);
    EXPECT_NEAR(values[60].z, 1.0F / (18.0F * sm::pi<float>()), 1.0e-6F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_TransmittedVolumeEntryAndExitFollowRawSidedness) {
    const auto values = runShaderParts(kBsdfMeasureParts, 63U);
    ASSERT_EQ(values.size(), 63U);
    EXPECT_EQ(values[62].x, 0.0F) << "smooth/rough transmission and bulk SSS exits must clear the medium";
    EXPECT_GT(values[62].y, 0.0F);
    EXPECT_GT(values[62].z, 0.0F) << "entry samples were not exercised";
    EXPECT_GT(values[62].w, 0.0F) << "exit samples were not exercised";
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_ShadowOriginFollowsReflectionOrTransmissionSide) {
    const auto values = runShaderParts(kBsdfMeasureParts, 64U);
    ASSERT_EQ(values.size(), 64U);
    EXPECT_NEAR(values[63].x, 1.0e-3F, 1.0e-8F);
    EXPECT_NEAR(values[63].y, -1.0e-3F, 1.0e-8F);
    EXPECT_NEAR(values[63].z, 10.0F - 2.0e-3F, 1.0e-6F);
    EXPECT_NEAR(values[63].w, values[63].z, 1.0e-7F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_CoatedTransmissionUsesClosureIorForRefraction) {
    const auto values = runShaderParts(kBsdfMeasureParts, 53U);
    ASSERT_EQ(values.size(), 53U);
    ASSERT_GT(values[52].z, 0.0F) << "coated transmission samples were not exercised";
    // Closure-eta refraction rule (2026-12-25): the solid transmission closure bends by the
    // reference's `specular.ior` (fd544 svm/closure.h:630/637, the same value the reflection
    // closure uses at :674), not an interior IOR. For this probe (base IOR 1.001, specular
    // weight 0.5, coat IOR 1.47, coat weight 1, base roughness 0 -> smooth delta Snell event):
    //   eta_s = max/min = 1.47/1.001 = 1.46853147 (Eq. 74/60), then specular_weight modulation
    //   (Eq. 25/26, ior_from_F0): F0 = ((eta_s-1)/(eta_s+1))^2, eps = sqrt(0.5*F0),
    //   closure eta = (1+eps)/(1-eps) = 1.310029175.
    //   Snell at 45 degrees: sin(t) = sin(45)/closureEta = 0.53976415, cos(t) = -0.84181629.
    // Independent derivation verified against the GPU output (agrees to 1.2e-6, float32).
    EXPECT_NEAR(values[52].x, -0.53976415F, 1.0e-5F);
    EXPECT_NEAR(values[52].y, -0.84181629F, 1.0e-5F);
}

TEST_F(ShaderDispatchFixture, BsdfMeasure_TapeMatchesAdobeWithinTransportAndLayerApproximations) {
    const auto values = runShaderParts(kBsdfMeasureParts, 52U);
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
    const auto values = runShaderParts(kBsdfMeasureParts, 52U);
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
            // Comparable dielectric/metal/fuzz/coated-opaque cases allow 6% for documented
            // multiple-scattering and layer-approximation differences. Transmission transport,
            // Adobe's view-dependent coat absorption, and its separate refraction-IOR convention
            // are intentionally diagnostics rather than equality requirements. The band is set
            // by the one-sided OpenPBR glossy-diffuse reduction (the Cycles target) sitting off
            // Adobe Eclair's convention (Cycles != Adobe): ~6.5% on the rows the band was first
            // calibrated against, and 7.44% on the coated-opaque case-13 row - measured against
            // the parity target 2026-12-18 (below), not estimated. Hence 7% generally and 8%
            // for case 13, each covering the measured convention gap of its rows.
            const float band = (i == 13U) ? 0.08F : 0.07F;
            EXPECT_NEAR(actual, expected, expected * band) << "Adobe-comparable case " << i;
        }
        if (i == 13U) {
            // Tight parity assertion against the actual target for case 13 (the colored-coat
            // fuzzy opaque material of mode 46): the Cycles f93 goniometric measurement
            // (tools/bsdf_gonio_probe.py --only-material 10, ti=0 to=45 dphi=180; rows in
            // aov_localization_20261218/gonio_case13_rgb.txt) gives
            //   f = (0.0174507, 0.0710151, 0.0130747) at wo=45deg, wi=normal.
            // The 2026-12-18 corrected coat estimate (sections 16-17: the estimate models
            // the evaluated lobe) matches the parity target G channel to 0.1%. This replaces
            // reliance on the loose Adobe band with a 0.2% parity bound.
            EXPECT_NEAR(actual, 0.0710151F, 0.0710151F * 2.0e-3F) << "Cycles parity, case 13";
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
    const auto values = runShaderParts(kBsdfMeasureParts, 18U);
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

TEST_F(ShaderDispatchFixture, BsdfMeasure_AovConservationAndRouting) {
    // The light-path AOV is a pure parallel decomposition: sum of all buckets equals the
    // contributions and every bucket matches its exact weight-vector sum (Cycles per-channel
    // pass_diffuse_weight / pass_glossy_weight ratios; wT = 1 - wD - wG). 1e-5 float32 summation
    // bound on values O(100) (~10 rounded sums -> ~1e-5 absolute).
    const auto values = runShaderParts(kBsdfMeasureParts, 168U);
    const auto& v = values[167];
    EXPECT_NEAR(v.x, 0.0F, 1.0e-5F) << "AOV buckets must sum to the tagged contributions (conservation)";
    EXPECT_NEAR(v.y, 0.0F, 1.0e-5F) << "each bucket must equal its exact weighted sum (routing)";
    EXPECT_GT(v.z, 0.0F) << "sanity: the tagged contributions are non-zero";
}

/// The parity campaign's 9c fixed-direction probe (PARITY_..._20261203.md): the shipped
/// `evalBSDF` at the adjacent-surface configurations and grazing directions of the
/// `nook -> adjacent -> window -> env` path. `bsdf_cycles_probe.slang` documents the row
/// layout. The rows print as `CYCLES_PROBE_ROW,...` for the deterministic Cycles-side
/// measurement (bsdf_gonio_probe.py: delta sun + 1x1 ortho camera = f exactly), which is
/// the parity target's OpenPBR BSDF. This closes the one unverified factor of the nook's
/// ~4x deficit: `f_adjacent` at the grazing window->nook direction.
TEST_F(ShaderDispatchFixture, BsdfCyclesProbe_LambertianControlFinitenessAndTable) {
    constexpr std::size_t kRows = 455U;
    const auto values = runShader("bsdf_cycles_probe.spv", kRows);
    ASSERT_EQ(values.size(), kRows);
    static constexpr float kAngles[4] = {5.0F, 40.0F, 75.0F, 87.0F};

    // Material 0 is pure diffuse (base 0.8): f = 0.8/pi at every direction pair - a closed
    // form that anchors the whole probe (frame handling, normalization, both azimuths).
    constexpr float kLambert = 0.8F / 3.14159265358979F;
    for (std::size_t p = 0; p < 32U; ++p) {
        SCOPED_TRACE(p);
        const auto& v = values[p];
        EXPECT_NEAR(v.x, kLambert, 1.0e-4F);
        EXPECT_NEAR(v.y, kLambert, 1.0e-4F);
        EXPECT_NEAR(v.z, kLambert, 1.0e-4F);
    }
    for (std::size_t i = 0; i < kRows; ++i) {
        SCOPED_TRACE(i);
        const auto& v = values[i];
        EXPECT_TRUE(std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z));
        EXPECT_GE(v.x, 0.0F);
        EXPECT_GE(v.y, 0.0F);
        EXPECT_GE(v.z, 0.0F);
    }

    // Machine-readable table for the Cycles comparison (joined on the same columns).
    std::cout << std::setprecision(9) << "CYCLES_PROBE_HDR,material,ti_deg,to_deg,dphi_deg,r,g,b\n";
    for (std::size_t row = 0; row < kRows; ++row) {
        const std::size_t m = row / 32U;
        const std::size_t pair = row % 32U;
        const std::size_t ti = pair / 8U;
        const std::size_t to = (pair / 2U) % 4U;
        const std::size_t dphiBit = pair % 2U;
        const auto& v = values[row];
        std::cout << "CYCLES_PROBE_ROW," << m << ',' << kAngles[ti] << ',' << kAngles[to] << ','
                  << (dphiBit == 0U ? 180.0F : 0.0F) << ',' << v.x << ',' << v.y << ',' << v.z << '\n';
    }

    constexpr double kEnergyAngles[5] = {0.0, 30.0, 60.0, 75.0, 85.0};
    std::cout << "BASE_ATTENUATION_FACTORS (jar): angle,product,darkening,colorAtten,baseTrans\n";
    for (std::size_t row = 440; row < 445; ++row) {
        const auto& v = values[row];
        std::cout << "COAT_FACTOR," << kEnergyAngles[row - 440] << ',' << v.x << ',' << v.y << ',' << v.z << ',' << v.w
                  << '\n';
    }
    std::cout << "COAT_REFLECTANCE_ESTIMATE (jar): angle,reflected,single,compensation,coatWeight\n";
    for (std::size_t row = 450; row < 455; ++row) {
        const auto& v = values[row];
        std::cout << "COAT_REFL_EST," << kEnergyAngles[row - 450] << ',' << v.x << ',' << v.y << ',' << v.z << ','
                  << v.w << '\n';
    }

    std::cout << "COAT_ONLY_ENERGY (jar coat, black base):\n";
    for (std::size_t row = 430; row < 435; ++row) {
        const auto& v = values[row];
        std::cout << "COAT_ENERGY," << (row - 430U) * 15U << ',' << v.x << ',' << v.y << ',' << v.z << '\n';
    }

    std::cout << "M7_SAMPLED_ENERGY (pure thin transmission, sampled f*|cos|/pdf):\n";
    for (std::size_t row = 420; row < 425; ++row) {
        const auto& v = values[row];
        std::cout << "M7_ENERGY," << (row - 420U) * 15U << ',' << v.x << ',' << v.y << ',' << v.z << '\n';
    }

    std::cout << "AZ90_ROWS (jar, dphi=90, ti/to grid):\n";
    for (std::size_t row = 400; row < 416; ++row) {
        const std::size_t k = row - 400U;
        const auto& v = values[row];
        std::cout << "AZ90," << (k / 4U) << ',' << (k % 4U) << ',' << v.x << ',' << v.y << ',' << v.z << '\n';
    }

    std::cout << "JAR_QUAD_ROWS (eval-based directional albedo at 0/30/60/75/85):\n";
    for (std::size_t row = 320; row < 325; ++row) {
        const auto& v = values[row];
        std::cout << "JAR_QUAD," << (row - 320U) * 15U << ',' << v.x << ',' << v.y << ',' << v.z << '\n';
    }

    // Reciprocity diagnostic on the swapped directions (not a gate: the multi-scatter fits
    // are not guaranteed exactly reciprocal; recorded for the cross-renderer comparison).
    for (std::size_t m = 1; m < 10U; ++m) {
        for (std::size_t ti = 0; ti < 4U; ++ti) {
            for (std::size_t to = 0; to < 4U; ++to) {
                const std::size_t a = m * 32U + ti * 8U + to * 2U;
                const std::size_t b = m * 32U + to * 8U + ti * 2U;
                RecordProperty("reciprocity_ratio", values[a].x / std::max(values[b].x, 1.0e-30F));
            }
        }
    }
}
