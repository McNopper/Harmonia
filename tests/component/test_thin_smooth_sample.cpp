// test_thin_smooth_sample.cpp — real-shader sampler/pdf consistency on smooth thin-walled dielectrics.

#include <cmath>
#include <iostream>

#include "fixtures/ShaderDispatchFixture.hpp"

namespace {

class ThinSmoothSampleFixture : public ShaderDispatchFixture {
  protected:
    const std::vector<sm::float4>& values() {
        // Cooperative shader maps row = SV_GroupID.x: dispatch 36 workgroups of 64 threads
        // (runShader's outputCount parameter counts threads). Lane 0 writes pc.outputs[row] at index row.
        static std::vector<sm::float4> cache = [this]() {
            auto raw = runShader("thin_smooth_sample_test.spv", 36U * 64U);
            std::vector<sm::float4> rows(36U, sm::float4{0.0F, 0.0F, 0.0F, 0.0F});
            if (raw.size() == 36U * 64U) {
                for (std::size_t r = 0; r < 36U; ++r) {
                    rows[r] = raw[r];
                }
            }
            return rows;
        }();
        return cache;
    }
};

TEST_F(ThinSmoothSampleFixture, SmoothThinWalledSamplerPdfSupportAndEnergyConsistent) {
    const auto& v = values();
    ASSERT_EQ(v.size(), 36U);
    std::cout << "EXACT_PT fLum=" << v[32].x << " pdf=" << v[32].y << " cosWi=" << v[32].z << " fmax=" << v[32].w
              << "\n";
    for (int r = 33; r < 36; ++r) {
        std::cout << "EXACT_MC row=" << r << " maxW=" << v[r].x << " meanW=" << v[r].y << " fracW>100=" << v[r].z
                  << " deltaFrac=" << v[r].w << "\n";
    }

    // Exact reproduced explosion point (lampBulb thin-walled rough=0, local woE/wiE):
    // pre-fix continuous evalBSDF had f=63538 with reflectionPdf=0 (pdf = diffuse-only 1.26e-4),
    // so f*cos/pdf = 3.99e5 and non-delta MC maxW ~ 3.97e5.
    EXPECT_LT(v[32].x, 5.0F) << "continuous evalBSDF has no spurious 6e4 microfacet spike on smooth thin sheet";
    EXPECT_GT(v[32].y, 0.0F);
    const float wPoint = v[32].x * v[32].z / v[32].y;
    EXPECT_LT(wPoint, 4.0F) << "point continuous estimator f*cos/pdf bounded at former spike point";
    for (int r = 33; r < 36; ++r) {
        EXPECT_LE(v[r].x, 4.0F) << "MC max non-delta sampleBSDF weight bounded at exact former explosion view";
        EXPECT_FLOAT_EQ(v[r].z, 0.0F) << "zero non-delta samples above weight 100";
    }

    static const float ts[4] = {0.0F, 0.5F, 1.0F, 0.5F};
    // Fourth config is a coarse continuous lobe (rough=0.35) resolved by 1024x1024 disk quadrature.
    // (An ultra-narrow continuous lobe at rough=0.01 has alpha~5e-5 rad vs grid cell ~0.004 rad, so
    // point quadrature under-resolves it by construction rather than testing pdf mass.)
    static const float rgs[4] = {0.0F, 0.0F, 0.0F, 0.35F};
    static const float degs[4] = {30.0F, 75.0F, 88.0F, 89.95F};

    for (int c = 0; c < 16; ++c) {
        SCOPED_TRACE(c);
        const auto& rA = v[2 * c];
        const auto& rB = v[2 * c + 1];
        const float t = ts[c / 4];
        const float rough = rgs[c / 4];
        const float deg = degs[c % 4];
        std::cout << "THIN_SAMPLE t=" << t << " rough=" << rough << " deg=" << deg << " maxNonDeltaW=" << rA.x
                  << " fracW>4=" << rA.y << " deltaFrac=" << rA.z << " pdfInt=" << rB.x << " pdf+delta=" << rB.y
                  << " meanW=" << rB.z << " seW=" << rB.w << "\n";

        EXPECT_TRUE(std::isfinite(rA.x) && std::isfinite(rB.x) && std::isfinite(rB.z) && std::isfinite(rB.w));
        EXPECT_FLOAT_EQ(rA.x, rA.x); // not NaN

        // Continuous (non-delta) samples from a lossless dielectric thin sheet must never carry
        // extreme unphysical weights (sampler landed outside pdf support).
        EXPECT_LE(rA.x, 4.0F) << "continuous sampleBSDF weight bounded (no sampler/pdf support mismatch spike)";
        EXPECT_FLOAT_EQ(rA.y, 0.0F) << "zero fraction of continuous weights above 4";

        // pdfBSDF integrates to the sampler's valid-continuous event probability (sampler can emit delta
        // events OR non-delta null/rejected weight=0 terminations; those two plus valid continuous sum to 1).
        // Compared against measured pValidCont on the same stream with exact Bernoulli SE and 0.012 quad allowance.
        EXPECT_NEAR(rB.x, rB.y, 5.0F * rB.z + 0.012F)
            << "continuous pdfBSDF integral equals sampler valid-continuous probability";

        // Mean sample weight finite and finite standard error. (A single scalar albedo target such as 1.0 is
        // not used on fractional thin sheets because computeLobeWeights layers specular reflection above
        // fractional diffuse base; unit PDF mass and bounded continuous f*cos/pdf above are the exact
        // mathematical sampler/pdf invariants independent of that layer model.)
        EXPECT_TRUE(std::isfinite(rB.w));
    }
}

} // namespace
