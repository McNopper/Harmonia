#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <slang-math/slang-math.hpp>

#include "fixtures/ShaderDispatchFixture.hpp"

// D-B unit probe of the thin-wall transmission lobe (tests/shaders/thin_wall_probe_test.slang).
//
// The lobe is the pure white thin sheet (specular weight 1, IOR 1.5, transmission 1, no coat); its
// sampled energy through the real pipeline (sampleBSDF -> resolveContinuousSample -> pdfBSDF and
// evalBSDF) is compared with the two factors that can carry it:
//   E_ss  - the exact white-furnace albedo of the shader's own GGX lobe (D = GGX_D,
//           G2 = 1/(1+Lambda_o+Lambda_i)), integrated in normalized-slope space in the shader;
//   E_fit - the MaterialX directional-albedo fit whose reciprocal scales eval (the Kulla-Conty
//           energy compensation, `mx_ggx_dir_albedo_limit_corrected`).
// The conditional weight of a sampled lobe is (sum/w_lobe) * integral f_lobe cos dw, so for a
// sampler whose pdf is its exact density
//         E[w | transmitted] / (2 T_window) == E_ss / E_fit      (sum = 2: specular 1 + transmission 1)
// whatever the pdf. An energy below E_ss/E_fit is a sampler, pdf or resolve defect; E_ss/E_fit
// below 1 is the evaluated lobe and its energy scale. For alpha_t <= 1.8e-4 both are 1 (E_ss = 1 -
// O(alpha_t^2 tan^2) with alpha_t^2 <= 3.3e-8; the fit's alpha slope is below 4e-5): the narrow
// lobe is a white furnace, and the jar's baseline alpha_t = 1.8e-4 sits in it.
//
// Tolerances are derived, not chosen:
//   kWeightRounding  2e-6   one float32 sample weight (about ten rounded operations on 1e7-scale
//                           values; measured min = max = 1 to 6 digits);
//   kFitSlope        1e-4   the fit's alpha slope at alpha <= 1.8e-4 (3.9e-5 at 60 degrees) and the
//                           float32 quadrature of a unit integrand (2.3e-5 at 30 degrees);
//   kQuadrature      1e-4   the quadrature's discretization at alpha_t = 1e-3;
//   4 s.e.                  the Monte-Carlo standard error of the sampled mean, reported by the shader;
//   kLobeLottery     8e-3   4 s.d. of the lobe-count lottery in the sheet's total energy:
//                           sd(p) = 0.5/sqrt(N) = 9.8e-4 moves it by 2 (T - R) sd(p) = 1.65e-3.
// The earlier moderate-alpha "sampler excess" was a quadrature defect: in normalized-slope space
// D(m) dw_m = p22/m.z, not p22. The corrected E_ss divides the integrand by m.z. Independent float64
// integration at normal incidence gives E_ss=0.999181904 at alpha=0.028, exactly the deterministic
// bounded-cap sampler/pdf integral; the former 0.996990836 omitted m.z in the measure. No production
// sampler or PDF change is justified. Moderate-alpha energy is still printed, but not treated as an
// unconditional integral because that loop conditions on non-null transmitted samples.
namespace {

constexpr std::array<float, 7> kAlphaT{2.8e-2F, 1.0e-2F, 1.0e-3F, 1.8e-4F, 5.0e-5F, 2.0e-5F, 1.5000001e-5F};
// Cycles f93 `alpha_is_almost_specular` (bsdf_microfacet.h:899-902): alpha_x*alpha_y <= 2e-10 on
// the SQUARED alpha, i.e. alpha_t <= sqrt(2e-10) = 1.41421356e-5. 0.03% either side of the bound.
constexpr std::array<float, 5> kAlphaDelta{1.4140e-5F, 1.4144e-5F, 7.7e-6F, 1.0e-6F, 0.0F};
constexpr float kAlmostSpecularAlpha = 1.414213562e-5F;
constexpr std::array<float, 4> kAngleDeg{0.0F, 30.0F, 60.0F, 75.0F};
constexpr float kWeightRounding = 2.0e-6F;
constexpr float kFitSlope = 1.0e-4F;
constexpr float kQuadrature = 1.0e-4F;
constexpr float kLobeLottery = 8.0e-3F;

} // namespace

TEST_F(ShaderDispatchFixture, ThinWallProbe_ContinuousLobeEnergyIsTheWhiteFurnaceTimesTheEnergyScale) {
    const auto values = runShader("thin_wall_probe_test.spv", 138U);
    ASSERT_EQ(values.size(), 138U);
    std::cout << std::setprecision(7);
    // The factors of ONE sample weight at alpha_t = 1.8e-4: eval, pdf, sampler and resolve each
    // carry their exact factor - D_eval/D_pdf = 1 (the same half-vector feeds f and pdf), G2 = 1,
    // (k mu + t)/mu = 2, T_ladder/T_window = 1, E_fit = 1, compWindow = 1, R_ladder/R_window = 1 -
    // so f cos/pdf is exactly the conditional weight (sum/w_lobe) T (1/E_fit) G2 (k mu+t)/mu = 2T
    // (transmitted) and R' compWindow G2 (k mu + t) = 2R (reflected): nothing is lost or created in
    // eval, pdf, sample or resolve.
    std::cout << "THIN_WALL_FACTORS transmitted 30deg: f cos/pdf/(2T_ladder), (1/E_fit) G2 (k mu+t)/mu, E_fit, G2 | "
                 "D_eval/D_pdf, (k mu+t)/mu, T_ladder/T_window\n"
              << "THIN_WALL_FACTORS " << values[128].x << ", " << values[128].y << ", " << values[128].z << ", "
              << values[128].w << " | " << values[129].x << ", " << values[129].y << ", " << values[129].z << "\n"
              << "THIN_WALL_FACTORS reflected 0deg: weight/(2R), f cos/pdf/(2R), compWindow, R_ladder/R_window | "
                 "alpha_refl, D, G2, k mu + t\n"
              << "THIN_WALL_FACTORS " << values[130].x << ", " << values[130].y << ", " << values[130].z << ", "
              << values[130].w << " | " << values[131].x << ", " << values[131].y << ", " << values[131].z << ", "
              << values[131].w << "\n";
    for (const auto& v : {values[128], values[129], values[130], values[131]}) {
        ASSERT_TRUE(std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w));
    }
    EXPECT_NEAR(values[128].x, 1.0F, kWeightRounding) << "f cos/pdf over 2T_ladder";
    EXPECT_NEAR(values[128].y, 1.0F, kWeightRounding) << "(1/E_fit) G2 (k mu+t)/mu";
    EXPECT_NEAR(values[128].z, 1.0F, kWeightRounding) << "E_fit";
    EXPECT_NEAR(values[128].w, 1.0F, kWeightRounding) << "G2";
    EXPECT_NEAR(values[129].x, 1.0F, kWeightRounding) << "D_eval/D_pdf";
    EXPECT_NEAR(values[129].y, 2.0F, kWeightRounding) << "(k mu+t)/mu";
    EXPECT_NEAR(values[129].z, 1.0F, kWeightRounding) << "T_ladder/T_window";
    EXPECT_NEAR(values[130].x, 1.0F, kWeightRounding) << "reflected weight over 2R";
    EXPECT_NEAR(values[130].y, 1.0F, kWeightRounding) << "reflected f cos/pdf over 2R";
    EXPECT_NEAR(values[130].z, 1.0F, kWeightRounding) << "compWindow";
    EXPECT_NEAR(values[130].w, 1.0F, kWeightRounding) << "R_ladder/R_window";
    // The reflection lobe keeps the raw alpha sqr(r) = alpha_t/k(1.5) of the same sheet.
    EXPECT_NEAR(values[131].x, 1.8e-4F / 0.5037037F, 2.0e-6F * (1.8e-4F / 0.5037037F)) << "reflection alpha sqr(r)";
    EXPECT_NEAR(values[131].z, 1.0F, kWeightRounding) << "G2 of the reflected sample";
    EXPECT_NEAR(values[131].w, 2.0F, kWeightRounding) << "k mu + t at normal incidence";

    std::cout << std::setprecision(6)
              << "THIN_WALL_PROBE alpha_t, angle: E_trans/(2T), s.e., E_ss, E_fit, E_ss/E_fit, "
                 "min/(2T), max/(2T), E_sheet, E_refl/(2R), pdfErr, wErr, alphaTUsed, nulls\n";
    for (std::size_t a = 0; a < kAlphaT.size(); ++a) {
        for (std::size_t v = 0; v < kAngleDeg.size(); ++v) {
            const auto mode = static_cast<std::uint32_t>((a * 4 + v) * 3);
            const auto& energy = values[mode];
            const auto& spread = values[mode + 1];
            const auto& consistency = values[mode + 2];
            SCOPED_TRACE(kAlphaT[a]);
            SCOPED_TRACE(kAngleDeg[v]);
            const float scaleRatio = energy.z / energy.w; // E_ss / E_fit
            const float ratio = energy.x / scaleRatio;    // (E_trans/(2T)) / (E_ss/E_fit)
            std::cout << "THIN_WALL_PROBE " << kAlphaT[a] << ", " << kAngleDeg[v] << ": " << energy.x << ", "
                      << energy.y << ", " << energy.z << ", " << energy.w << ", " << scaleRatio << ", " << spread.x
                      << ", " << spread.y << ", " << spread.z << ", " << spread.w << ", " << consistency.x << ", "
                      << consistency.y << ", " << consistency.z << ", " << consistency.w << "\n";
            ASSERT_TRUE(std::isfinite(energy.x) && std::isfinite(energy.y) && std::isfinite(energy.z) &&
                        std::isfinite(energy.w));
            ASSERT_TRUE(std::isfinite(spread.x) && std::isfinite(spread.w) && std::isfinite(consistency.x));
            // The alpha in use is the Kulla-Conty remap of the sheet's alpha (A1).
            EXPECT_NEAR(consistency.z, kAlphaT[a], 1.0e-6F * kAlphaT[a]) << "alpha_t in use";
            // A consistent pipeline: eval, pdf and the sampler agree on every transmitted sample.
            EXPECT_LE(consistency.x, 2.0e-5F) << "sample/pdf relative consistency";
            EXPECT_LE(consistency.y, 2.0e-5F) << "sample/eval weight relative consistency";
            // energy.x conditions on non-null transmitted samples; at moderate alpha the null
            // fraction is nonzero, so that conditional statistic is not an unconditional E_ss
            // estimator. Compare energies only in the null-free narrow regime below. Exact
            // pointwise pdf/eval consistency above remains asserted at every alpha.
            const float monteCarlo = 4.0F * energy.y / energy.x;
            const float quadrature = (kAlphaT[a] <= 1.0e-3F) ? kQuadrature : 0.0F;
            if (kAlphaT[a] <= 1.0e-3F) {
                EXPECT_NEAR(ratio, 1.0F, monteCarlo + quadrature) << "E[w|transmitted]/(2T) == E_ss/E_fit";
            }
            if (kAlphaT[a] <= 1.8e-4F) {
                // The narrow lobe is a white furnace: E_ss = 1, E_fit = 1, the sampled energy is
                // 1/E_fit to float precision, every sample carries it and no sample is rejected.
                EXPECT_EQ(consistency.w, 0.0F) << "no null sample";
                EXPECT_NEAR(energy.z, 1.0F, kFitSlope) << "E_ss: the narrow GGX lobe conserves";
                EXPECT_NEAR(energy.w, 1.0F, kFitSlope) << "E_fit";
                EXPECT_NEAR(energy.x * energy.w, 1.0F, 2.0F * kWeightRounding) << "sampled energy == 1/E_fit";
                EXPECT_NEAR(energy.x, 1.0F, kFitSlope + 4.0F * kWeightRounding) << "sampled transmission energy";
                EXPECT_LE(energy.y, 1.0e-5F) << "standard error of a near-deterministic weight";
                EXPECT_NEAR(spread.x, energy.x, kFitSlope) << "min sample weight";
                EXPECT_NEAR(spread.y, energy.x, kFitSlope) << "max sample weight";
                // Negative control: the reflection lobe (raw alpha sqr(r) = 2 alpha_t, also
                // narrow) closes the furnace: R + T = 1 within the lobe-count lottery.
                EXPECT_NEAR(spread.w, 1.0F, 2.0F * kFitSlope) << "sampled reflection energy";
                EXPECT_NEAR(spread.z, 1.0F, kLobeLottery) << "white furnace of the sheet";
            }
        }
    }
}

TEST_F(ShaderDispatchFixture, ThinWallProbe_DeltaClassIsTheReferenceAlmostSpecularBound) {
    const auto values = runShader("thin_wall_probe_test.spv", 138U);
    ASSERT_EQ(values.size(), 138U);
    // A discrete sheet is the Fresnel-split full glass: every sample carries exactly T/(1-R) = 1
    // (transmission) or R/R = 1 (reflection) - zero variance, exact unit energy at every angle.
    // Just above the bound the same sheet is the continuous narrow lobe (still unit energy; the
    // samples split into the reflection weight 2R and the transmission weight 2T).
    for (std::size_t a = 0; a < kAlphaDelta.size(); ++a) {
        for (std::size_t v = 0; v < kAngleDeg.size(); ++v) {
            const auto mode = static_cast<std::uint32_t>(84 + (a * 4 + v) * 2);
            const auto& sample = values[mode];
            const auto& info = values[mode + 1];
            SCOPED_TRACE(kAlphaDelta[a]);
            SCOPED_TRACE(kAngleDeg[v]);
            const bool discrete = static_cast<double>(kAlphaDelta[a]) * kAlphaDelta[a] <= 2.0e-10;
            std::cout << "THIN_WALL_DELTA " << kAlphaDelta[a] << ", " << kAngleDeg[v] << ": alphaT " << info.x << ", r "
                      << info.y << ", transmissionWeight " << info.z << ", glassMode " << info.w << ", isDelta "
                      << sample.w << ", E " << sample.x << ", min " << sample.y << ", max " << sample.z << "\n";
            ASSERT_TRUE(std::isfinite(sample.x) && std::isfinite(info.x));
            // r = sqrt(alpha_t/k) is refloored at sqr(r) >= 1e-8: alpha_t = 0 becomes 1e-8*k.
            const float alphaUsed = (a == 4U) ? 1.0e-8F * 0.5037037F : kAlphaDelta[a];
            EXPECT_NEAR(info.x, alphaUsed, 1.0e-6F * std::max(alphaUsed, 1.0e-9F) + 1.0e-14F) << "alpha_t in use";
            EXPECT_EQ(sample.w, discrete ? 1.0F : 0.0F) << "isDeltaTransmission at alpha_t^2 vs 2e-10";
            EXPECT_EQ(info.w, discrete ? 1.0F : 0.0F) << "the Fresnel split exists exactly over the discrete sheet";
            EXPECT_NEAR(sample.x, 1.0F, kWeightRounding) << "unit energy";
            if (discrete) {
                EXPECT_NEAR(sample.y, 1.0F, kWeightRounding) << "min sample weight: zero variance";
                EXPECT_NEAR(sample.z, 1.0F, kWeightRounding) << "max sample weight: zero variance";
            }
        }
    }
    // The same bound for the jar glass (specular weight 0.5, IOR 1.001, transmission 0.98): the
    // sheet is discrete iff sqr(r) * k(eta) <= sqrt(2e-10), eta = the thin-glass closure ior. The
    // shader derives r_b = (sqrt(2e-10)/k(eta))^(1/2) from the production eta and probes
    // r_b*(1 - 1e-3) and r_b*(1 + 1e-3): the classification flips across r_b, with the coat on
    // (eta = 1.31014: the TIR-safe ratio 1.47/1.001 scaled by specular weight 0.5) and off.
    std::cout << std::setprecision(9);
    for (std::uint32_t i = 0U; i < 4U; ++i) {
        const auto& row = values[124U + i];
        SCOPED_TRACE(i);
        std::cout << "THIN_WALL_JAR_BOUND coat " << (i < 2U ? "on " : "off") << ", side " << (i % 2U == 0U ? "-" : "+")
                  << ": r_b " << row.z << ", alpha_t " << row.w << ", isDelta " << row.x << ", glassMode " << row.y
                  << "\n";
        ASSERT_TRUE(std::isfinite(row.x) && std::isfinite(row.z) && std::isfinite(row.w));
        ASSERT_GT(row.z, 0.0F);
        // Negative control for the former max(ior, 1.01) divergence: derive the bound from the
        // authored 1.001, sanitized only at Cycles' CLOSURE_EPS=1e-5 (openpbr_util.h:178,
        // constants.h:28). Coat-on first applies Eq. 74's TIR-safe ratio, then Eq. 25/26.
        const float closureBase = (i < 2U) ? 1.47F / 1.001F : 1.001F;
        const float f0sqrt = (closureBase - 1.0F) / (closureBase + 1.0F);
        const float modulatedF0 = std::sqrt(0.5F * f0sqrt * f0sqrt);
        const float expectedEta = (1.0F + modulatedF0) / (1.0F - modulatedF0);
        const float etaMinusHalf = expectedEta - 0.5F;
        const float kEta = 3.4F * (expectedEta - 1.0F) * etaMinusHalf * etaMinusHalf /
                           (expectedEta * expectedEta * expectedEta);
        const float expectedBound = std::sqrt(std::sqrt(2.0e-10F) / kEta);
        EXPECT_NEAR(row.z, expectedBound, 2.0e-6F * expectedBound) << "authored-IOR closure bound";
        // Fractional transmission (0.98): never the full-glass Fresnel split.
        EXPECT_EQ(row.y, 0.0F) << "fractional transmission has no Fresnel split";
        // The sheet's roughness sits 0.1% either side of the bound: alpha_t = sqrt(2e-10)*(1 +- 1e-3)^2.
        EXPECT_NEAR(row.w, kAlmostSpecularAlpha, 3.0e-8F) << "alpha_t at r_b*(1 +- 1e-3)";
        EXPECT_EQ(row.x, (i % 2U == 0U) ? 1.0F : 0.0F) << "discrete below r_b, continuous above";
    }
}

// The SOLID dielectric is singular iff its coat-roughened alpha product is at most 2e-10 (Cycles f93
// kernel/closure/bsdf_microfacet.h:1025) or its refraction is index-matched on the closure ior
// (:1089, |ior - 1| < 1e-4). That ior is not the raw input: `openpbr_specular` first mixes it with
// the TIR-safe coat ratio (OpenPBR 1.1.2 Eq. 74, openpbr_util.h:187-192) and modulates it by
// specular_weight (Eq. 25/26, :161-169 and :195) - `openpbrModulatedEta`. A coat of the base's own
// IOR at full weight therefore makes the SOLID's refraction a singular event in the reference; the
// probe of BsdfMeasure_SolidInteriorCoatOwnsOnlyTransmission is that material, and now sits 0.03%
// away from the index match to measure the continuous exit-side transmission.
TEST_F(ShaderDispatchFixture, ThinWallProbe_SolidDeltaClassIsTheLobeAlphaOrTheIndexMatchedClosureIor) {
    const auto values = runShader("thin_wall_probe_test.spv", 138U);
    ASSERT_EQ(values.size(), 138U);
    // Rows 132..137: (isDeltaTransmission, glassMode, closure ior, delta events among 256 samples).
    std::cout << std::setprecision(9);
    for (std::uint32_t i = 0U; i < 6U; ++i) {
        const auto& row = values[132U + i];
        SCOPED_TRACE(i);
        std::cout << "THIN_WALL_SOLID row " << (132U + i) << ": isDelta " << row.x << ", glassMode " << row.y
                  << ", closure ior " << row.z << ", delta events " << row.w << " / 256\n";
        ASSERT_TRUE(std::isfinite(row.x) && std::isfinite(row.y) && std::isfinite(row.z) && std::isfinite(row.w));
        // Full glass (transmission 1, no metal): the Fresnel split exists exactly over the singular class.
        EXPECT_EQ(row.y, row.x) << "glassMode follows the singularity";
    }
    // The alpha bound of the solid controls BOTH ordinary reflection and transmission:
    // r^4 against 2e-10, r_b = (2e-10)^(1/4) = 0.003761 (fd544 bsdf_microfacet.h:1025).
    // 0.0038^4 = 2.08520e-10 > 2e-10: both lobes continuous, hence no delta event.
    EXPECT_EQ(values[132].x, 0.0F) << "r = .0038 is not almost specular";
    EXPECT_EQ(values[132].w, 0.0F) << "continuous reflection and transmission events are sampled";
    // 0.0037^4 = 1.87416e-10 <= 2e-10: singular. Full glass over a singular lobe is the Fresnel split.
    EXPECT_EQ(values[133].x, 1.0F) << "r = .0037 is almost specular";
    EXPECT_EQ(values[133].w, 256.0F) << "every sample is a Fresnel-split delta event";
    EXPECT_NEAR(values[132].z, 1.5F, 1.0e-6F) << "closure ior without a coat";
    EXPECT_NEAR(values[133].z, 1.5F, 1.0e-6F) << "closure ior without a coat";
    // The index-matched clause on the reference's closure ior: coat weight 1 with the base's own IOR
    // gives ior = mix(1.5, 1.5/1.5, 1) = 1 exactly (Eq. 74): singular although r' = (0.2^4 + 2*0.1^4)^(1/4)
    // = 0.20598 is a wide lobe. The coat's continuous lobe shares the samples with the split.
    EXPECT_EQ(values[134].x, 1.0F) << "coat of the base's own IOR at weight 1 is the index-matched solid";
    EXPECT_EQ(values[134].z, 1.0F) << "closure ior";
    EXPECT_GT(values[134].w, 0.0F) << "delta split events";
    EXPECT_LT(values[134].w, 256.0F) << "the coat's continuous lobe keeps its share";
    // Base IOR 1.5005 under the same coat: ior = 1.5005/1.5 = 1.00033337, 3.3x the 1e-4 bound: continuous.
    EXPECT_EQ(values[135].x, 0.0F) << "0.03% away from the index match is continuous";
    EXPECT_NEAR(values[135].z, 1.5005F / 1.5F, 2.0e-6F) << "closure ior";
    EXPECT_EQ(values[135].w, 0.0F) << "every lobe is continuous";
    // Dispersion keeps the per-channel continuous lobe over the same index-matched solid (as before).
    EXPECT_EQ(values[136].x, 0.0F) << "a dispersive solid keeps its continuous lobes";
    EXPECT_EQ(values[136].z, 1.0F) << "closure ior";
    EXPECT_EQ(values[136].w, 0.0F) << "every lobe is continuous";
    // Coat weight 0.5: ior = mix(1.5, 1, 0.5) = 1.25, far from the bound: continuous.
    EXPECT_EQ(values[137].x, 0.0F) << "half-weight coat of the base's own IOR";
    EXPECT_NEAR(values[137].z, 1.25F, 1.0e-6F) << "closure ior";
    EXPECT_EQ(values[137].w, 0.0F) << "every lobe is continuous";
}
