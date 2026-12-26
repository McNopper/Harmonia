// test_bump_terminator.cpp - Cycles fd544 bump/terminator effective BSDF real-shader conformance.

#include <algorithm>
#include <cmath>
#include <iostream>

#include "fixtures/ShaderDispatchFixture.hpp"

namespace {

constexpr std::size_t kGroups = 25U;

float luma(float x, float y, float z) {
    return 0.2126F * x + 0.7152F * y + 0.0722F * z;
}

float maxAbsDiff3(const sm::float4& a, const sm::float4& b) {
    return std::max({std::abs(a.x - b.x), std::abs(a.y - b.y), std::abs(a.z - b.z)});
}

float maxAbs3(const sm::float4& v) {
    return std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)});
}

class BumpTerminatorFixture : public ShaderDispatchFixture {
  protected:
    const std::vector<sm::float4>& values() {
        static std::vector<sm::float4> cache = [this]() {
            return runShader("bump_terminator_test.spv", kGroups * 64U);
        }();
        return cache;
    }

    static const sm::float4& at(const std::vector<sm::float4>& r, std::size_t group, std::size_t s) {
        return r[group * 64U + s];
    }
};

TEST_F(BumpTerminatorFixture, PointwiseEffectiveBsdfMatchesCyclesReference) {
    const auto& r = values();
    ASSERT_EQ(r.size(), kGroups * 64U);

    // Python float64 Cycles fd544 (bsdf.h bump_shadowing_term / bsdf_util.h maybe_ensure_valid_specular_reflection)
    // anchors evaluated independently by ref_cycles_bump.py on the exact rounded (wo, wi, N) vectors.
    static const float kPyMPrimary[20] = {
        0.6329307F, 0.7455826F, 0.5249172F, 0.7108556F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F, 0.0F,
        0.0F,       0.0F,       1.0F,       1.0F,       1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F,
    };
    static const sm::float4 kPyNb[20] = {
        {-0.5900171F, -0.3811171F, 0.7117792F, 0.0F}, {-0.3778979F, 0.5410949F, 0.7512719F, 0.0F},
        {-0.3778979F, 0.5410949F, 0.7512719F, 0.0F},  {-0.0011420F, 0.4443222F, 0.8958663F, 0.0F},
        {0.6516255F, 0.0478205F, 0.7570320F, 0.0F},   {-0.2549386F, -0.6448379F, 0.7205487F, 0.0F},
        {-0.5153859F, -0.3658729F, 0.7749286F, 0.0F}, {0.6546255F, -0.1035144F, 0.7488326F, 0.0F},
        {-0.1150370F, 0.7595361F, 0.6402120F, 0.0F},  {-0.7604731F, -0.1675370F, 0.6273851F, 0.0F},
        {0.7312821F, 0.1846660F, 0.6566011F, 0.0F},   {0.1958430F, 0.7403040F, 0.6431140F, 0.0F},
        {-0.2748089F, -0.0288900F, 0.9610647F, 0.0F}, {-0.4754869F, -0.3925289F, 0.7872949F, 0.0F},
        {-0.5236630F, -0.3865796F, 0.7591661F, 0.0F}, {-0.2436069F, -0.4869368F, 0.8387778F, 0.0F},
        {-0.0092571F, 0.6435804F, 0.7653225F, 0.0F},  {-0.5035277F, -0.4433964F, 0.7415251F, 0.0F},
        {0.2469873F, -0.6062116F, 0.7559794F, 0.0F},  {-0.6644308F, -0.0687867F, 0.7441775F, 0.0F},
    };

    for (std::size_t g = 0; g < 20U; ++g) {
        SCOPED_TRACE(g);
        const auto& fFull = at(r, g, 0U);
        const auto& fLeg = at(r, g, 1U);
        const auto& exp = at(r, g, 2U);
        const auto& nb = at(r, g, 3U);
        const auto& cnb = at(r, g, 5U);

        std::cout << "BUMP_PT g=" << g << " fullErr=" << fFull.w << " legacyErr=" << fLeg.w << " mPrimary=" << exp.w
                  << " maxExpected=" << nb.w << " bitDiff=" << cnb.w << "\n";

        ASSERT_TRUE(std::isfinite(fFull.x) && std::isfinite(fFull.y) && std::isfinite(fFull.z));
        ASSERT_TRUE(std::isfinite(exp.x) && std::isfinite(exp.y) && std::isfinite(exp.z));
        EXPECT_LT(fFull.w, 2.0e-3F) << "effective evalBSDF equals Cycles reference (Nb frames, per-lobe M)";

        // Default arguments and meshNormal = 0 must be bit-identical to pre-change evalBSDF.
        EXPECT_FLOAT_EQ(cnb.w, 0.0F) << "default / zero meshNormal evalBSDF is bit-identical to legacy call";

        // Independent Python float64 cross-checks of test-side reference M and Nb (and hence production).
        EXPECT_NEAR(exp.w, kPyMPrimary[g], 2.0e-4F) << "shader reference M matches Python Cycles M";
        EXPECT_LT(maxAbsDiff3(nb, kPyNb[g]), 5.0e-4F) << "shader reference Nb matches Python Cycles Nb";
        if (g < 4U) {
            // Pure diffuse: fFull == fLegacy * Python mDiff directly (no shader reference intermediate).
            const auto fExpectedPy =
                sm::float4{fLeg.x * kPyMPrimary[g], fLeg.y * kPyMPrimary[g], fLeg.z * kPyMPrimary[g], 0.0F};
            EXPECT_LT(maxAbsDiff3(fFull, fExpectedPy) / std::max(maxAbs3(exp), 1.0e-4F), 2.0e-4F)
                << "pure diffuse evalBSDF = legacy diffuse * Python Cycles bump M";
        }

        if (g == 8U || g == 9U) {
            // Diffuse <0 wedge: effective BSDF is exactly zero where legacy evalBSDF is ~0.2.
            EXPECT_FLOAT_EQ(maxAbs3(fFull), 0.0F) << "wedge-gated diffuse is exactly zero";
            EXPECT_GT(maxAbs3(fLeg), 0.05F) << "legacy (pre-fix) evalBSDF is nonzero here -> fails wedge oracle";
        } else if (g == 10U || g == 11U) {
            // Metal <0 wedge: effective BSDF is exactly zero where legacy microfacet eval is ~0.01.
            EXPECT_FLOAT_EQ(maxAbs3(fFull), 0.0F) << "wedge-gated metal reflection is exactly zero";
            EXPECT_GT(maxAbs3(fLeg), 0.005F) << "legacy metal evalBSDF is >=500x the zero bound -> fails wedge oracle";
        } else if (g < 4U) {
            // Diffuse G softening: legacy M=1 differs from M in (0.52, 0.75) by >30%.
            EXPECT_GT(fLeg.w, 0.05F) << "legacy (pre-fix) uncorrected BSDF fails Cycles bump oracle";
        } else {
            EXPECT_GT(fLeg.w, 0.02F) << "legacy BSDF frame/BSDF differs from Cycles effective BSDF";
        }
    }

    // Per-family discrimination strength of legacy (pre-fix) BSDF vs oracle:
    int coatTransStrong = 0;
    for (std::size_t g = 12U; g < 20U; ++g) {
        if (at(r, g, 1U).w > 0.05F)
            ++coatTransStrong;
    }
    EXPECT_EQ(coatTransStrong, 8) << "all 8 coat/transmission pointwise cases reject legacy BSDF by >5%";
}

TEST_F(BumpTerminatorFixture, SampledEffectiveBsdfMeanMatchesQuadratureAndRejectsLegacy) {
    const auto& r = values();
    ASSERT_EQ(r.size(), kGroups * 64U);

    for (std::size_t m = 0; m < 4U; ++m) {
        SCOPED_TRACE(m);
        const std::size_t g = 20U + m;
        const auto& meanR = at(r, g, 0U);
        const auto& seR = at(r, g, 1U);
        const auto& q = at(r, g, 2U);
        const auto& qr = at(r, g, 3U);
        const auto& meanC = at(r, g, 4U);
        const auto& seC = at(r, g, 5U);
        const auto& misc = at(r, g, 6U);

        const float qLuma = luma(q.x, q.y, q.z);
        const float qRawLuma = luma(qr.x, qr.y, qr.z);
        const float zR = std::abs(meanR.w - qLuma) / std::max(seR.w, 1.0e-12F);
        const float zC = std::abs(meanC.w - qRawLuma) / std::max(seC.w, 1.0e-12F);
        std::cout << "BUMP_MC m=" << m << " meanReal=" << meanR.w << " Qeff=" << qLuma << " seReal=" << seR.w
                  << " zReal=" << zR << " | meanCtrl=" << meanC.w << " Qraw=" << qRawLuma << " zCtrl=" << zC
                  << " Qpdf=" << q.w << " pPdfPos=" << qr.w << " seBern=" << misc.z << " bad=" << misc.x << "/"
                  << misc.y << "\n";

        EXPECT_FLOAT_EQ(misc.x, 0.0F) << "zero non-finite real MC samples";
        EXPECT_FLOAT_EQ(misc.y, 0.0F) << "zero non-finite control MC samples";

        // Unbiasedness of sampleBSDF for the effective BSDF: E[sample.weight] == integral f_eff*cos.
        for (int c = 0; c < 3; ++c) {
            const float mv = c == 0 ? meanR.x : (c == 1 ? meanR.y : meanR.z);
            const float sv = c == 0 ? seR.x : (c == 1 ? seR.y : seR.z);
            const float qv = c == 0 ? q.x : (c == 1 ? q.y : q.z);
            EXPECT_LE(std::abs(mv - qv), 5.0F * sv + 0.01F * std::max(qv, 0.05F))
                << "RGB channel " << c << " MC mean matches quadrature of effective evalBSDF";
        }
        EXPECT_LE(std::abs(meanR.w - qLuma), 5.0F * seR.w + 0.008F * qLuma)
            << "luma MC mean matches independent quadrature of effective BSDF within 5 SE (+ quad allowance)";

        // Control path (legacy default sampleBSDF) still integrates legacy BSDF consistently.
        EXPECT_LE(std::abs(meanC.w - qRawLuma), 5.0F * seC.w + 0.01F * qRawLuma)
            << "legacy control sampleBSDF mean matches quadrature of legacy evalBSDF";

        // pdfBSDF mass conservation vs sampler proposal pdf>0 probability.
        const float pdfTol = (m == 1U) ? 0.005F : 0.03F; // pure metal has exact support match
        EXPECT_LE(std::abs(q.w - qr.w), 5.0F * misc.z + pdfTol)
            << "integral of pdfBSDF equals sampler valid continuous proposal probability";
        EXPECT_GT(q.w, 0.0F);
        EXPECT_LT(q.w, 1.05F);

        if (m <= 2U) {
            // Negative controls: legacy uncorrected BSDF must fail the effective target decisively.
            EXPECT_GT(std::abs(qRawLuma - qLuma), 0.08F * qLuma)
                << "fixture setup: legacy and effective BSDF integrals are well separated";
            EXPECT_GT(std::abs(meanC.w - qLuma), 8.0F * std::sqrt(seC.w * seC.w + seR.w * seR.w) + 0.02F * qLuma)
                << "negative control: legacy (pre-fix) BSDF sample mean rejects Cycles effective target";
        }
    }
}

TEST_F(BumpTerminatorFixture, DirectionalNeeUsesEffectiveBsdfWithoutOuterChiang) {
    const auto& r = values();
    ASSERT_EQ(r.size(), kGroups * 64U);
    const auto& lc = at(r, 24U, 0U);
    const auto& expLc = at(r, 24U, 1U);
    const auto& diff = at(r, 24U, 2U);

    std::cout << "BUMP_NEE valid=" << lc.w << " relLc=" << expLc.w << " relVsPreFix=" << diff.x << " chOld=" << diff.y
              << " wiErr=" << diff.z << " fRatio=" << diff.w << "\n";

    EXPECT_FLOAT_EQ(lc.w, 1.0F);
    EXPECT_LT(expLc.w, 1.0e-4F) << "evalAnalyticLightNEEOne returns effective evalBSDF * Li * |cos|";
    EXPECT_LT(diff.z, 1.0e-5F) << "directional wiOut matches light direction";
    EXPECT_GT(diff.x, 0.2F) << "NEE does not apply legacy outer Chiang factor (pre-fix NEE differs by >20%)";
    EXPECT_NEAR(diff.w, 0.5249172F, 2.0e-4F) << "NEE effective f ratio matches Python Cycles M_diff";
}

TEST_F(BumpTerminatorFixture, DefaultArgsBitIdenticalAndBumpNeverCreatesWhiteEnergy) {
    const auto& r = values();
    ASSERT_EQ(r.size(), kGroups * 64U);

    const auto& bit = at(r, 24U, 3U);
    EXPECT_FLOAT_EQ(bit.x, 0.0F) << "evalBSDF default args == explicit zero meshNormal bit-for-bit";
    EXPECT_FLOAT_EQ(bit.y, 0.0F) << "sampleBSDF direction bit-identical";
    EXPECT_FLOAT_EQ(bit.z, 0.0F) << "sampleBSDF weight bit-identical";
    EXPECT_FLOAT_EQ(bit.w, 0.0F) << "sampleBSDF pdf and RNG state dim bit-identical";

    const auto& furn = at(r, 24U, 4U);
    std::cout << "BUMP_FURN qEff=" << furn.x << " qRaw=" << furn.y << "\n";
    EXPECT_NEAR(furn.y, 1.0F, 0.005F) << "white Lambertian quadrature normalization sanity";
    EXPECT_LE(furn.x, 1.0F + 0.003F) << "bump correction never creates energy above albedo 1";
    EXPECT_LE(furn.x, furn.y + 1.0e-4F) << "M <= 1 pointwise => Q_eff <= Q_raw";
    EXPECT_LT(furn.x, furn.y - 0.05F) << "tilted normal map G factor measurably shapes effective BSDF";

    const auto& nm5 = at(r, 24U, 5U);
    const auto& nm6 = at(r, 24U, 6U);
    std::cout << "BUMP_NM_NE_NG err=" << nm5.w << " mDiff=" << nm6.w << "\n";
    EXPECT_LT(nm5.w, 2.0e-3F) << "diffuse bump uses unperturbed smooth normal meshNormal (sd->N), not Ng";
    EXPECT_NEAR(nm6.w, 0.74476514F, 2.0e-4F) << "mDiff for Nm != Ng matches Python Cycles bump_shadowing_term";
}

} // namespace
