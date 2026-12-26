// bump_terminator_test.slang - Cycles fd544 bump/normal-map & smooth-normal terminator effective BSDF oracle.
//
// Exercises production `evalBSDF`, `pdfBSDF`, `sampleBSDF` and `evalAnalyticLightNEEOne` on GPU:
//   workgroups 0..19: deterministic pointwise oracle (20 groups: diffuse G softening, metal maybe_ensure
//     valid normal Nb, diffuse & metal <0 wedge M==0, independent coat normal cN != N frames & masks,
//     rough solid transmission in Nb frame). Also cross-checks default-arg bit-identity.
//   workgroups 20..23: Monte Carlo sampleBSDF mean vs independent (256x512 dyadic spherical grid)
//     quadrature of evalBSDF*cos, sampleBSDF vs legacy (meshNormal=0) negative control, and pdfBSDF
//     continuous mass vs sampler valid-pdf probability.
//   workgroup 24: directional-light NEE site check (no outer Chiang multiplier; differs from pre-fix
//     fLegacy * Li * cos * chiang by >20%), default-arg bit-identity of evalBSDF/sampleBSDF, white-Lambertian
//     energy bound (Q_eff <= Q_raw and Q_eff <= 1), and tilted smooth normal Nm != Ng diffuse identity.
//
// Layout: ShaderDispatchFixture push constant is one float4* pointer. Each workgroup of 64 threads
// owns output slots [group*64, (group+1)*64); lane 0 writes the slots after uniform barriers.

import common;
import math;
import bsdf;
import gpu_types;
import rng;
import path_integrator;

struct BumpTestPush { float4* outputs; };
[[vk::push_constant]] BumpTestPush pc;

groupshared float4 gRedB[64];
groupshared float4 gWmB[64];
groupshared float4 gM2B[64];

float4 reduceSum4B(float4 v, uint lane) {
    gRedB[lane] = v;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 32u; stride > 0u; stride >>= 1u) {
        if (lane < stride) gRedB[lane] += gRedB[lane + stride];
        GroupMemoryBarrierWithGroupSync();
    }
    const float4 r = gRedB[0];
    GroupMemoryBarrierWithGroupSync();
    return r;
}

struct UnshadowedBumpTracer : ITracer {
    float traceTransmittance(float3 origin, float3 direction, float tMax) { return 1.0; }
};

float maxAbs3(float3 v) {
    return max(abs(v.x), max(abs(v.y), abs(v.z)));
}

float errScaled(float3 a, float3 e) {
    return maxAbs3(a - e) / max(maxAbs3(e), 0.05);
}

// --- Independent test-side reference transcriptions of Cycles fd544 -------------------------
// bsdf_util.h:327-398 ensure_valid_specular_reflection (I = direction toward viewer = wo).
float3 refEnsureSpecRefl(float3 Ng, float3 wo, float3 N) {
    const float3 R = 2.0 * dot(N, wo) * N - wo;
    const float Iz = dot(wo, Ng);
    const float threshold = min(0.9 * Iz, 0.01);
    if (dot(Ng, R) >= threshold) return N;
    const float3 Xraw = N - dot(N, Ng) * Ng;
    const float xl = length(Xraw);
    const float3 X = xl != 0.0 ? Xraw * (1.0 / xl) : N;
    const float Ix = dot(wo, X);
    const float a = Ix * Ix + Iz * Iz;
    const float b = 2.0 * (a + Iz * threshold);
    const float c = (threshold + Iz) * (threshold + Iz);
    const float disc = max(b * b - 4.0 * a * c, 0.0);
    const float Nz2 = (Ix < 0.0) ? (0.25 * (b + sqrt(disc)) / max(a, 1e-20))
                                 : (0.25 * (b - sqrt(disc)) / max(a, 1e-20));
    return sqrt(max(1.0 - Nz2, 0.0)) * X + sqrt(max(Nz2, 0.0)) * Ng;
}

float3 refMaybeEnsure(float3 Ng, float3 wo, float3 N) {
    if (all(Ng == N)) return N;
    return refEnsureSpecRefl(Ng, wo, N);
}

// bsdf.h:94-156 bump_shadowing_term with is_eval=true wedge rule (symmetric M in eval and sample).
float refBumpShadow(float3 Nm, float3 scN, float3 I, bool isDiff) {
    if (all(scN == Nm)) return 1.0;
    const float cosNsI = dot(Nm, I);
    const float cosNsN = dot(Nm, scN);
    const float cosNI = dot(scN, I);
    if (cosNsI * cosNsN * cosNI < 0.0) return 0.0;
    if (!isDiff) return 1.0;
    const float cos_i = abs(cosNsI);
    const float cos_d = abs(cosNsN);
    if (cos_d >= 1.0 || cos_i >= 1.0) return 1.0;
    if (cos_i < 1.0e-6) return 0.0;
    const float tan2_d = 1.0 / (cos_d * cos_d) - 1.0;
    const float bumpAlpha2 = saturate(0.125 * tan2_d);
    const float lam = 0.5 * (sqrt(1.0 + bumpAlpha2 * max(1.0 / (cos_i * cos_i) - 1.0, 0.0)) - 1.0);
    return 1.0 / (1.0 + lam);
}

float refChiang(float3 Ns, float3 Ng, float3 wi) {
    const float cosNsI = dot(Ns, wi);
    const float3 NgS = (cosNsI < 0.0) ? -Ng : Ng;
    const float denom = cosNsI * dot(NgS, Ns);
    const float g = (abs(denom) > 1.0e-12) ? (dot(NgS, wi) / denom) : 0.0;
    if (g >= 1.0) return 1.0;
    if (g <= 0.0) return 0.0;
    return ((-g + 1.0) * g + 1.0) * g;
}

// Cycles sample/mapping.h make_orthonormals_tangent: b = normalize(cross(N,T)); a = cross(b,N).
void refOrthoTangent(float3 N, float3 T, out float3 X, out float3 Y) {
    float3 b = cross(N, T);
    if (dot(b, b) < 1.0e-20) {
        b = cross(N, abs(N.x) < 0.9 ? float3(1.0, 0.0, 0.0) : float3(0.0, 1.0, 0.0));
    }
    Y = normalize(b);
    X = cross(Y, N);
}

void refValidFrame(float3 wo, float3 Nb, float3 T, out float3 NsV, out float3 TsV, out float3 BsV) {
    NsV = (dot(Nb, wo) < 0.0) ? -Nb : Nb;
    refOrthoTangent(NsV, T, TsV, BsV);
}

// --- Materials ------------------------------------------------------------------------------
GpuMaterial baseMat() {
    GpuMaterial m = {};
    m.baseColorWeight = float4(1.0, 1.0, 1.0, 1.0);
    m.baseMetalnessDiffRough = float4(0.0, 0.0, 0.0, 0.0);
    m.specularColorWeight = float4(1.0, 1.0, 1.0, 1.0);
    m.specularRoughAnisoIor = float4(0.3, 0.0, 1.5, 0.0);
    m.transmissionColorWeight = float4(1.0, 1.0, 1.0, 0.0);
    m.transmissionParams = float4(0.0, 0.0, 0.0, 20.0);
    m.transmissionScatter = float4(0.0, 0.0, 0.0, 0.0);
    m.subsurfaceColorWeight = float4(0.8, 0.8, 0.8, 0.0);
    m.subsurfaceRadiusScale = float4(1.0, 1.0, 1.0, 0.0);
    m.thinFilmParams = float4(0.0, 1.4, 0.0, 0.0);
    m.coatColorWeight = float4(1.0, 1.0, 1.0, 0.0);
    m.coatRoughAnisoIorDark = float4(0.25, 0.0, 1.6, 1.0);
    m.fuzzColorWeight = float4(1.0, 1.0, 1.0, 0.0);
    m.fuzzRoughPad = float4(0.3, 0.0, 0.0, 0.0);
    m.emissionColorLum = float4(0.0, 0.0, 0.0, 0.0);
    m.opacityFlagsPad = float4(1.0, 0.0, 0.0, 0.0);
    m.textureIndices = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices2 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices3 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices4 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices5 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    return m;
}

GpuMaterial matDiffPure() {
    GpuMaterial m = baseMat();
    m.baseColorWeight = float4(0.7, 0.5, 0.3, 1.0);
    m.baseMetalnessDiffRough = float4(0.0, 0.2, 0.0, 0.0);
    m.specularColorWeight = float4(1.0, 1.0, 1.0, 0.0); // specular_weight 0 -> F=0
    return m;
}

GpuMaterial matMetalPure(float rough) {
    GpuMaterial m = baseMat();
    m.baseColorWeight = float4(0.8, 0.6, 0.4, 1.0);
    m.baseMetalnessDiffRough = float4(1.0, 0.0, 0.0, 0.0);
    m.specularColorWeight = float4(0.9, 0.85, 0.8, 1.0);
    m.specularRoughAnisoIor = float4(rough, 0.0, 1.5, 0.0);
    return m;
}

GpuMaterial matCoatSpec() {
    GpuMaterial m = baseMat();
    m.baseColorWeight = float4(0.5, 0.4, 0.3, 1.0);
    m.baseMetalnessDiffRough = float4(0.0, 0.1, 0.0, 0.0);
    m.specularColorWeight = float4(1.0, 1.0, 1.0, 1.0);
    m.specularRoughAnisoIor = float4(0.3, 0.4, 1.5, 0.0); // anisotropic specular tests tangent frame
    m.coatColorWeight = float4(0.9, 0.95, 1.0, 0.6);
    m.coatRoughAnisoIorDark = float4(0.25, 0.0, 1.5, 1.0);
    return m;
}

GpuMaterial matGlassRough() {
    GpuMaterial m = baseMat();
    m.baseColorWeight = float4(0.5, 0.5, 0.5, 1.0);
    m.baseMetalnessDiffRough = float4(0.0, 0.0, 0.0, 0.0);
    m.specularColorWeight = float4(1.0, 1.0, 1.0, 1.0);
    m.specularRoughAnisoIor = float4(0.28, 0.0, 1.5, 0.0);
    m.transmissionColorWeight = float4(0.9, 0.85, 0.8, 0.8);
    return m;
}

// Pointwise case table: kind 0 diffuse, 1 metal, 2 coat+spec glossy mask, 3 wedge diffuse,
// 4 wedge metal, 5 rough transmission trans mask.
void pointCase(uint g, out GpuMaterial mat, out float3 wo, out float3 wi, out float3 N,
               out float3 cN, out uint kind, out int mask) {
    static const float3 kWoDiff[4] = {
        float3(-0.317205, 0.386287, 0.86612), float3(-0.516784, 0.669015, 0.534185),
        float3(-0.516784, 0.669015, 0.534185), float3(-0.548693, 0.577458, 0.604548)};
    static const float3 kWiDiff[4] = {
        float3(-0.927233, -0.328777, 0.179289), float3(-0.398781, 0.889334, 0.223737),
        float3(-0.906785, 0.404902, 0.117451), float3(0.432441, 0.894281, 0.115135)};
    static const float3 kNDiff[4] = {
        float3(-0.590017, -0.381117, 0.711779), float3(-0.377898, 0.541095, 0.751272),
        float3(-0.377898, 0.541095, 0.751272), float3(-0.001142, 0.444322, 0.895866)};

    static const float3 kWoME[4] = {
        float3(-0.149871, 0.611346, 0.777043), float3(-0.485774, 0.21627, 0.846906),
        float3(0.425155, -0.315815, 0.848236), float3(-0.020621, 0.488671, 0.872224)};
    static const float3 kWiME[4] = {
        float3(0.864501, -0.496778, 0.076486), float3(0.155713, -0.980827, 0.117182),
        float3(-0.977498, -0.203466, 0.055664), float3(0.84216, -0.533146, 0.080762)};
    static const float3 kNME[4] = {
        float3(0.75131, 0.055136, 0.657642), float3(-0.29559, -0.747661, 0.594668),
        float3(-0.63469, -0.450567, 0.627819), float3(0.785846, -0.124264, 0.605809)};

    static const float3 kWoDW[2] = {
        float3(-0.787205, 0.453471, 0.417938), float3(-0.553616, -0.207655, 0.806467)};
    static const float3 kWiDW[2] = {
        float3(0.302671, 0.951274, -0.0589), float3(-0.993347, -0.108818, -0.037688)};
    static const float3 kNDW[2] = {
        float3(-0.115037, 0.759536, 0.640212), float3(-0.760473, -0.167537, 0.627385)};

    static const float3 kWoMW[2] = {
        float3(0.870226, -0.086241, 0.485045), float3(0.876639, -0.112244, 0.467874)};
    static const float3 kWiMW[2] = {
        float3(0.993666, -0.030425, -0.10818), float3(0.606315, 0.790756, -0.084188)};
    static const float3 kNMW[2] = {
        float3(0.731282, 0.184666, 0.656601), float3(0.195843, 0.740304, 0.643114)};

    static const float3 kWoC[4] = {
        float3(0.438793, 0.076887, 0.895293), float3(-0.260562, 0.576494, 0.774443),
        float3(-0.217367, 0.496059, 0.840641), float3(0.42776, 0.211696, 0.878752)};
    static const float3 kWiC[4] = {
        float3(-0.991609, -0.026057, 0.126619), float3(0.002749, -0.99231, 0.123744),
        float3(-0.230682, -0.962515, 0.142654), float3(-0.598507, -0.794029, 0.106335)};
    static const float3 kNC[4] = {
        float3(-0.274809, -0.02889, 0.961065), float3(-0.475487, -0.392529, 0.787295),
        float3(-0.602339, -0.44466, 0.662921), float3(-0.29017, -0.58001, 0.761176)};
    static const float3 kCN[4] = {
        float3(-0.622262, -0.030076, 0.782231), float3(-0.496667, -0.483493, 0.720802),
        float3(-0.646086, -0.083981, 0.758631), float3(-0.258754, -0.420537, 0.869595)};

    static const float3 kWoT[4] = {
        float3(0.5962, -0.119437, 0.793902), float3(-0.326125, 0.478756, 0.815129),
        float3(0.5072, 0.320558, 0.799994), float3(0.138314, -0.634194, 0.760702)};
    static const float3 kWiT[4] = {
        float3(-0.160445, -0.422128, -0.892225), float3(0.55973, 0.107287, -0.821701),
        float3(-0.309739, 0.322542, -0.894443), float3(0.491417, 0.312131, -0.813071)};
    static const float3 kNT[4] = {
        float3(-0.011114, 0.772676, 0.634704), float3(-0.584499, -0.514698, 0.627254),
        float3(0.281838, -0.69175, 0.664868), float3(-0.780722, -0.080826, 0.619629)};

    cN = float3(0.0, 0.0, 1.0);
    mask = -1;
    if (g < 4u) {
        mat = matDiffPure();
        wo = normalize(kWoDiff[g]); wi = normalize(kWiDiff[g]); N = normalize(kNDiff[g]);
        kind = 0u;
    } else if (g < 8u) {
        uint j = g - 4u;
        mat = matMetalPure(0.35);
        wo = normalize(kWoME[j]); wi = normalize(kWiME[j]); N = normalize(kNME[j]);
        kind = 1u;
    } else if (g < 10u) {
        uint j = g - 8u;
        mat = matDiffPure();
        wo = normalize(kWoDW[j]); wi = normalize(kWiDW[j]); N = normalize(kNDW[j]);
        kind = 3u;
    } else if (g < 12u) {
        uint j = g - 10u;
        mat = matMetalPure(0.35);
        wo = normalize(kWoMW[j]); wi = normalize(kWiMW[j]); N = normalize(kNMW[j]);
        kind = 4u;
    } else if (g < 16u) {
        uint j = g - 12u;
        mat = matCoatSpec();
        wo = normalize(kWoC[j]); wi = normalize(kWiC[j]); N = normalize(kNC[j]);
        cN = normalize(kCN[j]);
        kind = 2u;
        mask = 2; // kAovMaskGlossy
    } else {
        uint j = g - 16u;
        mat = matGlassRough();
        wo = normalize(kWoT[j]); wi = normalize(kWiT[j]); N = normalize(kNT[j]);
        kind = 5u;
        mask = 4; // kAovMaskTrans
    }
}

// Independent expected f at (wo, wi) built from reference Cycles normals, make_orthonormals_tangent
// frames and bump factors + production microfacet lobe primitives at those reference coordinates.
float3 refExpectedPoint(uint kind, int mask, GpuMaterial mat, float3 wo, float3 wi,
                        float3 N, float3 T, float3 B, float3 cN, float3 cT, float3 cB,
                        float3 fLegacy, out float mPrimary, out float3 NbOut, out float3 cNbOut) {
    float3 Ns, Ts, Bs, cNs, cTs, cBs;
    orientFrame(wo, N, T, B, Ns, Ts, Bs);
    orientFrame(wo, cN, cT, cB, cNs, cTs, cBs);
    const float3 Nm = float3(0.0, 0.0, 1.0);
    const float3 Ng = float3(0.0, 0.0, 1.0);
    const float3 Nb = refMaybeEnsure(Ng, wo, Ns);
    const float3 cNb = refMaybeEnsure(Ng, wo, cNs);
    NbOut = Nb;
    cNbOut = cNb;

    float3 TsV, BsV, cTsV, cBsV;
    refOrthoTangent(Nb, Ts, TsV, BsV);
    refOrthoTangent(cNb, cTs, cTsV, cBsV);
    const float3 woLV = toLocal(wo, TsV, BsV, Nb);
    const float3 wiLV = toLocal(wi, TsV, BsV, Nb);
    const float3 woCV = toLocal(wo, cTsV, cBsV, cNb);
    const float3 wiCV = toLocal(wi, cTsV, cBsV, cNb);
    const float3 woL = toLocal(wo, Ts, Bs, Ns);
    const float3 wiL = toLocal(wi, Ts, Bs, Ns);
    const float3 woC = toLocal(wo, cTs, cBs, cNs);
    const float3 wiC = toLocal(wi, cTs, cBs, cNs);

    mPrimary = refBumpShadow(Nm, Ns, wi, true);
    const float mBase = refBumpShadow(Nm, Nb, wi, false);
    const float mCoat = refBumpShadow(Nm, cNb, wi, false);
    if (kind != 0u && kind != 3u) mPrimary = mBase;

    if (kind == 0u || kind == 3u) {
        return fLegacy * mPrimary;
    }

    // Layer scales identical to evalBSDF non-solidExiting branch.
    float baseRough = mat.specularRoughAnisoIor.x;
    float baseAniso = mat.specularRoughAnisoIor.y;
    float coatRough = mat.coatRoughAnisoIorDark.x;
    float coatAniso = mat.coatRoughAnisoIorDark.y;
    float coatWeight = saturate(mat.coatColorWeight.w);
    float coatEta = openpbrClosureIor(mat.coatRoughAnisoIorDark.z);
    float effSpecRough = openpbrEffectiveSpecularRoughness(baseRough, coatRough, coatWeight);
    float alphaX, alphaY;
    computeAlpha(effSpecRough, baseAniso, alphaX, alphaY);
    float coatAlphaX, coatAlphaY;
    computeAlpha(coatRough, coatAniso, coatAlphaX, coatAlphaY);
    const float coatDirectionalAlpha = coatRough <= 0.0 ? 0.0 : sqrt(max(coatAlphaX * coatAlphaY, 1.0e-8));
    const OpenPbrCoatDarkening coatDarkening = openpbrCoatDarkening(mat, coatEta, woC.z);
    const float coatBaseTransmittance = openpbrCoatDirectionalTransmittance(coatEta, coatWeight, coatDirectionalAlpha, woC.z);
    const float fuzzAtten = 1.0 - mx_zeltner_sheen_dir_albedo(woL.z, saturate(mat.fuzzRoughPad.x))
                                      * saturate(mat.fuzzColorWeight.w);
    const float3 baseLayerScale = coatDarkening.value
        * openpbrCoatColorAttenuation(saturate3(mat.coatColorWeight.xyz), coatWeight, coatEta, woC.z, wiC.z)
        * fuzzAtten * coatBaseTransmittance;

    const float3 baseColor = saturate3(mat.baseColorWeight.xyz);
    const float3 specColor = saturate3(mat.specularColorWeight.xyz);
    const float3 transColor = saturate3(mat.transmissionColorWeight.xyz);
    const float eta = openpbrModulatedEta(openpbrClosureIor(mat.specularRoughAnisoIor.z),
        max(mat.specularColorWeight.w, 0.0), coatEta, saturate(mat.coatColorWeight.w));

    if (kind == 1u) {
        float dW, sW, sssW, mW, tW, cW, fW, dtW;
        bool mir, gls;
        computeLobeWeights(mat, dW, sssW, sW, mW, tW, cW, fW, dtW, mir, gls);
        return baseLayerScale * mW * evalReflectionMicrofacetThinFilm(
            eta, specColor, baseColor, specColor, 1.0, woLV, wiLV, alphaX, alphaY,
            mat.thinFilmParams.x, max(mat.thinFilmParams.y, 1.0), mat.thinFilmParams.z) * mBase;
    }
    if (kind == 2u) {
        float dW, sssW, sW, mW, tW, cW, fW, dtW;
        bool mir, gls;
        computeLobeWeights(mat, dW, sssW, sW, mW, tW, cW, fW, dtW, mir, gls);
        float3 eSpec = 0.0.xxx;
        if (woL.z > 0.0 && wiL.z > 0.0 && sW > 0.0) {
            eSpec = baseLayerScale * sW * evalReflectionMicrofacetThinFilm(
                eta, specColor, baseColor, specColor, 0.0, woLV, wiLV, alphaX, alphaY,
                mat.thinFilmParams.x, max(mat.thinFilmParams.y, 1.0), mat.thinFilmParams.z) * mBase;
        }
        float3 eCoat = 0.0.xxx;
        const float coatLobeW = cW;
        if (coatLobeW > 0.0 && woL.z > 0.0 && wiL.z > 0.0 && woCV.z > 0.0 && wiCV.z > 0.0) {
            eCoat = fuzzAtten * coatLobeW * evalReflectionMicrofacetDielectric(
                coatEta, 1.0.xxx, woCV, wiCV, coatAlphaX, coatAlphaY) * mCoat;
        }
        return eSpec + eCoat;
    }
    // kind == 5u: rough solid transmission masked by kAovMaskTrans
    float transmissionAlphaX, transmissionAlphaY;
    computeAlpha(effSpecRough, baseAniso, transmissionAlphaX, transmissionAlphaY);
    const float transmissionEtaS = openpbrClosureEta(mat);
    float dW2, sssW2, sW2, mW2, tW2, cW2, fW2, dtW2;
    bool mir2, gls2;
    computeLobeWeights(mat, dW2, sssW2, sW2, mW2, tW2, cW2, fW2, dtW2, mir2, gls2);
    const float surfaceTransW = openpbrSurfaceTransmissionWeight(mat, tW2, sssW2, false);
    const float3 eTrans = baseLayerScale * surfaceTransW
        * evalTransmissionMicrofacet(transColor, mat.transmissionParams.x, transmissionEtaS, transmissionEtaS,
            transmissionAlphaX, transmissionAlphaY, woLV, wiLV, false,
            mat.thinFilmParams.x, max(mat.thinFilmParams.y, 1.0), mat.thinFilmParams.z, specColor) * mBase;
    return eTrans;
}

void buildTangent(float3 N, out float3 T, out float3 B) {
    float3 Tt = float3(1.0, 0.3, 0.0) - N * dot(N, float3(1.0, 0.3, 0.0));
    if (dot(Tt, Tt) < 1.0e-10) {
        Tt = float3(0.0, 1.0, 0.0) - N * N.y;
    }
    T = normalize(Tt);
    B = cross(N, T);
}

struct McStats {
    float4 s1;   // per-lane running sum of channels (R,G,B,luma)
    float4 s2;   // per-lane sum of squares
    uint nPdfPos;
    uint nBad;
    float maxAbsW;
};

void mcSampleSum(bool useMesh, GpuMaterial mat, float3 wo, float3 N, float3 T, float3 B,
                 float3 Nm, float3 Ng, uint lane, uint seedBase, out float4 meanOut, out float4 seOut,
                 out float pPdf, out float seBern, out uint nBadTotal) {
    const uint N_MC = 262144u;
    const uint perLane = N_MC / 64u;
    float4 wm = 0.0.xxxx;
    float4 wM2 = 0.0.xxxx;
    uint nPdf = 0u;
    uint nBad = 0u;
    for (uint i = 1u; i <= perLane; ++i) {
        const uint s = (i - 1u) * 64u + lane;
        RngState rng = makeRngState(seedBase, s);
        BSDFSample bs = useMesh
            ? sampleBSDF(mat, wo, N, T, B, N, T, B, false, rng, false, Nm, Ng)
            : sampleBSDF(mat, wo, N, T, B, N, T, B, false, rng, false);
        const float luma = 0.2126 * bs.weight.x + 0.7152 * bs.weight.y + 0.0722 * bs.weight.z;
        float4 x = float4(bs.weight, luma);
        if (!all(isfinite(bs.weight)) || !isfinite(bs.pdf)) {
            nBad += 1u;
            x = 0.0.xxxx;
        }
        const float fi = float(i);
        const float4 d = x - wm;
        wm += d * (1.0 / fi);
        wM2 += d * (x - wm);
        if (bs.pdf > 0.0) nPdf += 1u;
    }
    // Combine equal-size Welford groups in an exact power-of-two tree.
    gWmB[lane] = wm;
    gM2B[lane] = wM2;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 32u; stride > 0u; stride >>= 1u) {
        if (lane < stride) {
            const float nA = float(stride) * float(perLane);
            const float4 delta = gWmB[lane + stride] - gWmB[lane];
            gWmB[lane] = gWmB[lane] + 0.5 * delta;
            gM2B[lane] = gM2B[lane] + gM2B[lane + stride] + delta * delta * (0.5 * nA);
        }
        GroupMemoryBarrierWithGroupSync();
    }
    // nPdf / nBad counts reduced separately in uniform control flow.
    const float4 rc = reduceSum4B(float4(float(nPdf), float(nBad), 0.0, 0.0), lane);
    meanOut = gWmB[0];
    const float4 variance = gM2B[0] / float(N_MC - 1u);
    seOut = sqrt(max(variance, 0.0.xxxx) * (1.0 / float(N_MC)));
    pPdf = rc.x / float(N_MC);
    seBern = sqrt(max(pPdf * (1.0 - pPdf), 0.0) / float(N_MC));
    nBadTotal = uint(rc.y + 0.5);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 gid : SV_GroupID, uint3 tid : SV_DispatchThreadID) {
    const uint g = gid.x;
    const uint lane = tid.x % 64u;
    if (g >= 25u) return;
    const uint base = g * 64u;

    if (g < 20u) {
        GpuMaterial mat; float3 wo, wi, N, cN; uint kind; int mask;
        pointCase(g, mat, wo, wi, N, cN, kind, mask);
        float3 T, B, cT, cB;
        buildTangent(N, T, B);
        buildTangent(cN, cT, cB);
        const float3 Nm = float3(0.0, 0.0, 1.0);
        const float3 Ng = float3(0.0, 0.0, 1.0);

        const float3 fFull = evalBSDF(mat, wo, wi, N, T, B, cN, cT, cB, false, false, mask, Nm, Ng);
        const float3 fLegacy = evalBSDF(mat, wo, wi, N, T, B, cN, cT, cB, false, false, mask);
        const float3 fZeroMesh = evalBSDF(mat, wo, wi, N, T, B, cN, cT, cB, false, false, mask, float3(0.0, 0.0, 0.0), Ng);
        float bitDiff = maxAbs3(fZeroMesh - fLegacy);
        if (mask == -1) {
            const float3 fDefault = evalBSDF(mat, wo, wi, N, T, B, cN, cT, cB, false);
            bitDiff = max(bitDiff, maxAbs3(fDefault - fLegacy));
        }
        float mPrimary;
        float3 NbOut, cNbOut;
        const float3 expected = refExpectedPoint(kind, mask, mat, wo, wi, N, T, B, cN, cT, cB, fLegacy,
                                                 mPrimary, NbOut, cNbOut);
        if (lane == 0u) {
            pc.outputs[base + 0u] = float4(fFull, errScaled(fFull, expected));
            pc.outputs[base + 1u] = float4(fLegacy, errScaled(fLegacy, expected));
            pc.outputs[base + 2u] = float4(expected, mPrimary);
            pc.outputs[base + 3u] = float4(NbOut, maxAbs3(expected));
            pc.outputs[base + 5u] = float4(cNbOut, bitDiff);
        }
        return;
    }

    if (g < 24u) {
        const uint m = g - 20u;
        GpuMaterial mat;
        float3 wo, N;
        if (m == 0u) {
            mat = baseMat();
            mat.baseColorWeight = float4(1.0, 1.0, 1.0, 1.0);
            mat.baseMetalnessDiffRough = float4(0.0, 0.0, 0.0, 0.0);
            mat.specularColorWeight = float4(1.0, 1.0, 1.0, 0.0);
            wo = normalize(float3(0.620458, 0.210155, 0.755557));
            N = normalize(float3(-0.520645, 0.340422, 0.78297));
        } else if (m == 1u) {
            mat = matMetalPure(0.3);
            wo = normalize(float3(-0.06791, 0.67566, 0.734078));
            N = normalize(float3(0.393161, 0.810062, 0.434999));
        } else if (m == 2u) {
            mat = baseMat();
            mat.baseColorWeight = float4(0.6, 0.6, 0.6, 0.6);
            mat.specularRoughAnisoIor = float4(0.3, 0.0, 1.5, 0.0);
            wo = normalize(float3(-0.550744, 0.420568, 0.720974));
            N = normalize(float3(0.578833, 0.309376, 0.754479));
        } else {
            mat = baseMat();
            mat.transmissionColorWeight = float4(0.95, 0.97, 1.0, 1.0);
            mat.specularRoughAnisoIor = float4(0.3, 0.0, 1.5, 0.0);
            wo = normalize(float3(-0.245872, 0.65771, 0.712014));
            N = normalize(float3(0.826004, 0.097922, 0.555093));
        }
        const float3 Nm = float3(0.0, 0.0, 1.0);
        const float3 Ng = float3(0.0, 0.0, 1.0);
        float3 T, B;
        buildTangent(N, T, B);
        float3 Ns, Ts, Bs;
        orientFrame(wo, N, T, B, Ns, Ts, Bs);

        float4 meanReal, seReal, meanCtrl, seCtrl;
        float pPdfReal, seBernReal, pDummy, sDummy;
        uint nBadReal, nBadCtrl;
        mcSampleSum(true, mat, wo, N, T, B, Nm, Ng, lane, 91001u + m * 7919u,
                    meanReal, seReal, pPdfReal, seBernReal, nBadReal);
        mcSampleSum(false, mat, wo, N, T, B, Nm, Ng, lane, 77003u + m * 104729u,
                    meanCtrl, seCtrl, pDummy, sDummy, nBadCtrl);

        // Independent dyadic (256 z-rings x 512 azimuths) quadrature over full sphere 4*pi.
        const uint D_QUAD = 131072u;
        float3 qE = 0.0.xxx;
        float3 qR = 0.0.xxx;
        float qP = 0.0;
        for (uint q = lane; q < D_QUAD; q += 64u) {
            const uint i = q >> 9u;
            const uint j = q & 511u;
            const float uz = (float(i) + 0.5) * (1.0 / 256.0);
            const float z = 1.0 - 2.0 * uz;
            const float uPhi = (float(j) + 0.5) * (1.0 / 512.0) + float(i & 1u) * (0.5 / 512.0);
            const float phi = 6.28318530718 * uPhi;
            const float rxy = sqrt(max(0.0, 1.0 - z * z));
            const float3 W = float3(rxy * cos(phi), rxy * sin(phi), z);
            const float ct = abs(dot(W, Ns));
            const float3 fE = evalBSDF(mat, wo, W, N, T, B, N, T, B, false, false, -1, Nm, Ng);
            const float3 fR = evalBSDF(mat, wo, W, N, T, B, N, T, B, false, false, -1);
            const float pB = pdfBSDF(mat, wo, W, N, T, B, N, T, B, false, Nm, Ng);
            qE += fE * ct;
            qR += fR * ct;
            qP += pB;
        }
        const float4 rQ1 = reduceSum4B(float4(qE.x, qE.y, qE.z, qP), lane);
        const float4 rQ2 = reduceSum4B(float4(qR.x, qR.y, qR.z, 0.0), lane);
        const float dw = 4.0 * 3.14159265359 / float(D_QUAD);
        const float3 Qeff = rQ1.xyz * dw;
        const float Qpdf = rQ1.w * dw;
        const float3 QrawRGB = rQ2.xyz * dw;
        const float QlumaEff = 0.2126 * Qeff.x + 0.7152 * Qeff.y + 0.0722 * Qeff.z;
        const float QlumaRaw = 0.2126 * QrawRGB.x + 0.7152 * QrawRGB.y + 0.0722 * QrawRGB.z;

        if (lane == 0u) {
            pc.outputs[base + 0u] = float4(meanReal.xyz, meanReal.w);
            pc.outputs[base + 1u] = float4(seReal.xyz, seReal.w);
            pc.outputs[base + 2u] = float4(Qeff, Qpdf);
            pc.outputs[base + 3u] = float4(QrawRGB, pPdfReal);
            pc.outputs[base + 4u] = float4(meanCtrl.xyz, meanCtrl.w);
            pc.outputs[base + 5u] = float4(seCtrl.xyz, seCtrl.w);
            pc.outputs[base + 6u] = float4(float(nBadReal), float(nBadCtrl), seBernReal, QlumaEff - QlumaRaw);
        }
        return;
    }

    // Workgroup 24: NEE site, default-arg bit-identity, white furnace, Nm != Ng diffuse identity.
    if (lane == 0u) {
        // 1) Directional NEE site (pure diffuse material -> closed-form M_diff times legacy f).
        const GpuMaterial matNee = matDiffPure();
        const float3 woNee = normalize(float3(-0.516784, 0.669015, 0.534185));
        const float3 wiDir = normalize(float3(-0.906785, 0.404902, 0.117451));
        const float3 NNee = normalize(float3(-0.377898, 0.541095, 0.751272));
        const float3 NmZ = float3(0.0, 0.0, 1.0);
        float3 TN, BN;
        buildTangent(NNee, TN, BN);
        SurfaceHit surf = {};
        surf.position = float3(0.0, 0.0, 0.0);
        surf.shadowPos = surf.position;
        surf.normal = NNee;
        surf.geoNormal = NmZ;
        surf.meshNormal = NmZ;
        surf.backface = false;
        surf.T = TN; surf.B = BN;
        surf.coatN = NNee; surf.coatT = TN; surf.coatB = BN;
        surf.mat = matNee;
        surf.wo = woNee;
        surf.matte = false;

        GpuLight light = {};
        light.position = wiDir * 10.0;
        light.typeF = asfloat(kLightDirectional);
        light.direction = -wiDir; // NEE uses wi = -normalize(direction)
        light.color = float3(1.3, 1.1, 0.9);
        light.intensity = 2.5;

        RngState rngNee = makeRngState(12345u, 0u);
        float3 wiOut = 0.0.xxx;
        bool valid = false;
        UnshadowedBumpTracer ut;
        const float3 lc = evalAnalyticLightNEEOne(ut, surf, light, rngNee, wiOut, valid);
        const float3 fFullNee = evalBSDF(matNee, woNee, wiDir, NNee, TN, BN, NNee, TN, BN, false, false, -1, NmZ, NmZ);
        const float3 expectedLc = fFullNee * (light.color * light.intensity) * abs(dot(NNee, wiDir));
        const float3 fLegNee = evalBSDF(matNee, woNee, wiDir, NNee, TN, BN, NNee, TN, BN, false);
        const float chOld = refChiang(NNee, NmZ, wiDir);
        const float3 preFixLc = fLegNee * (light.color * light.intensity) * abs(dot(NNee, wiDir)) * chOld;
        const float relLc = maxAbs3(lc - expectedLc) / max(maxAbs3(expectedLc), 1.0e-6);
        const float relPre = maxAbs3(lc - preFixLc) / max(maxAbs3(lc), 1.0e-6);
        pc.outputs[base + 0u] = float4(lc, valid ? 1.0 : 0.0);
        pc.outputs[base + 1u] = float4(expectedLc, relLc);
        pc.outputs[base + 2u] = float4(relPre, chOld, maxAbs3(wiOut - wiDir), fFullNee.x / max(fLegNee.x, 1.0e-6));

        // 2) Default / zero meshNormal bit-identity of evalBSDF and sampleBSDF.
        const GpuMaterial matBit = matMetalPure(0.35);
        const float3 woB = normalize(float3(-0.149871, 0.611346, 0.777043));
        const float3 wiB = normalize(float3(0.864501, -0.496778, 0.076486));
        const float3 NB = normalize(float3(0.75131, 0.055136, 0.657642));
        float3 TB, BB;
        buildTangent(NB, TB, BB);
        const float dE0 = maxAbs3(evalBSDF(matBit, woB, wiB, NB, TB, BB, NB, TB, BB, false)
                                - evalBSDF(matBit, woB, wiB, NB, TB, BB, NB, TB, BB, false, false, -1, float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0)));
        RngState rs0 = makeRngState(777u, 1u);
        RngState rs1 = makeRngState(777u, 1u);
        const BSDFSample bs0 = sampleBSDF(matBit, woB, NB, TB, BB, NB, TB, BB, false, rs0, false);
        const BSDFSample bs1 = sampleBSDF(matBit, woB, NB, TB, BB, NB, TB, BB, false, rs1, false, float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0));
        const float dSeed = abs(float(rs0.dim) - float(rs1.dim));
        pc.outputs[base + 3u] = float4(dE0, maxAbs3(bs0.direction - bs1.direction), maxAbs3(bs0.weight - bs1.weight),
                                       abs(bs0.pdf - bs1.pdf) + dSeed);

        // 3) Nm != Ng smooth normal diffuse identity: mDiff uses meshNormal (sd->N), not Ng.
        const GpuMaterial matD = matDiffPure();
        const float3 wo_nm = normalize(float3(0.450124, 0.250069, 0.857236));
        const float3 N_nm = normalize(float3(-0.349128, 0.399004, 0.847883));
        const float3 Nm_t = normalize(float3(0.250326, -0.180234, 0.951237));
        const float3 wi_nm = normalize(float3(0.337139, 0.860154, 0.382718));
        float3 Tnm, Bnm;
        buildTangent(N_nm, Tnm, Bnm);
        const float3 fLeg_nm = evalBSDF(matD, wo_nm, wi_nm, N_nm, Tnm, Bnm, N_nm, Tnm, Bnm, false);
        const float3 fFull_nm = evalBSDF(matD, wo_nm, wi_nm, N_nm, Tnm, Bnm, N_nm, Tnm, Bnm, false, false, -1, Nm_t, NmZ);
        const float mDiff_nm = refBumpShadow(Nm_t, N_nm, wi_nm, true);
        const float3 exp_nm = fLeg_nm * mDiff_nm;
        pc.outputs[base + 5u] = float4(fFull_nm, errScaled(fFull_nm, exp_nm));
        pc.outputs[base + 6u] = float4(exp_nm, mDiff_nm);
    }

    // 4) White-Lambertian furnace (all 64 lanes execute quadrature uniformly).
    GpuMaterial matWhite = baseMat();
    matWhite.baseColorWeight = float4(1.0, 1.0, 1.0, 1.0);
    matWhite.baseMetalnessDiffRough = float4(0.0, 0.0, 0.0, 0.0);
    matWhite.specularColorWeight = float4(1.0, 1.0, 1.0, 0.0);
    const float3 woW = normalize(float3(0.620458, 0.210155, 0.755557));
    const float3 NW = normalize(float3(-0.520645, 0.340422, 0.78297));
    float3 TW, BW, NsW, TsW, BsW;
    buildTangent(NW, TW, BW);
    orientFrame(woW, NW, TW, BW, NsW, TsW, BsW);
    float qWE = 0.0;
    float qWR = 0.0;
    for (uint q = lane; q < 65536u; q += 64u) {
        const uint i = q >> 8u;
        const uint j = q & 255u;
        const float uz = (float(i) + 0.5) * (1.0 / 256.0);
        const float z = 1.0 - 2.0 * uz;
        const float uPhi = (float(j) + 0.5) * (1.0 / 256.0) + float(i & 1u) * (0.5 / 256.0);
        const float phi = 6.28318530718 * uPhi;
        const float rxy = sqrt(max(0.0, 1.0 - z * z));
        const float3 W = float3(rxy * cos(phi), rxy * sin(phi), z);
        const float ct = abs(dot(W, NsW));
        qWE += evalBSDF(matWhite, woW, W, NW, TW, BW, NW, TW, BW, false, false, -1, float3(0.0, 0.0, 1.0), float3(0.0, 0.0, 1.0)).x * ct;
        qWR += evalBSDF(matWhite, woW, W, NW, TW, BW, NW, TW, BW, false, false, -1).x * ct;
    }
    const float4 rF = reduceSum4B(float4(qWE, qWR, 0.0, 0.0), lane);
    const float dwF = 4.0 * 3.14159265359 / 65536.0;
    if (lane == 0u) {
        pc.outputs[base + 4u] = float4(rF.x * dwF, rF.y * dwF, 0.0, 0.0);
    }
}
