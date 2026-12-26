// aov_light_pass_test.slang — real-shader light-path AOV oracles (Cycles light_passes.h rules).
//
// Tests production `evalBSDFPassWeights`, `aovAccumNeeContribution`, `aov_types.slang` weight
// helpers, and `integrateSurface` AOV parallel accumulation directly on the GPU:
//
// Rows 0..63 (64 independent seeds): two-bounce `integrateSurface` runs with `aovEnabled` = 0 and
//   1 from identical `RngState` and initial state. Beauty/RNG fields (`radiance`, `throughput`,
//   `seed.key/index/dim`, `terminated`, `specularBounce`, `lastBsdfPdf`, `nextOrigin`,
//   `nextDirection`) must be BIT-IDENTICAL after both bounces; carried `aovPassDiffuse` set at
//   depth 0 must NOT be overwritten by the depth-1 BSDF sample (Cycles `shade_surface.h:600`
//   `if (bounce == 0)`); and `sum(aov buckets)` must equal `state.radiance` (conservation).
//   Output row tid: (bitMismatchCount, consRelErr, radianceLuma, aovPassDiffuseAfterB0_x).
//
// Cases c = 0..31 in rows 64 + 4*c + k (4 rows per case):
//   matIdx = c / 8 in 0..3:
//     0: glossy-diffuse wall (base=(0.8,0.6,0.4), spec=1, rough=0.3, ior=1.5, t=0)
//     1: fractional dielectric (base=1, spec=1, rough=0.2, ior=1.5, t=0.5)
//     2: thin-wall SSS sheet (thin_walled=1, sss=1, t=0, g=0 -> diffuseTrans on back hemisphere)
//     3: index-matched diffuse control (base=0.8, specIor=1.0 -> F=0 so pure diffuse)
//   dirIdx = (c % 8) / 2 in 0..3:
//     0: reflection oblique wi = normalize(0.3, 0.1, 0.9)   (wiL.z > 0)
//     1: transmission below wi = normalize(0.15, 0.0, -0.98) (wiL.z < 0)
//     2: back shallow wi = normalize(0.4, 0.0, -0.9)         (wiL.z < 0)
//     3: reflection grazing wi = normalize(0.8, 0.0, 0.6)    (wiL.z > 0)
//   k = 0: (wD.rgb, partitionRelErr)      wD from evalBSDFPassWeights
//   k = 1: (wG.rgb, minWTrans)            wG from evalBSDFPassWeights, min_c(1 - wD - wG)
//   k = 2: (neeDepth0MaxAbsErr, actualDiffDirR, actualGlossDirR, actualTransDirR)
//          aovAccumNeeContribution at depth=0 with carried=(9,8,7) (must be ignored) and
//          contrib=(2,3,4) vs expected built from wD*contrib, wG*contrib, (1-wD-wG)*contrib.
//   k = 3: (neeDepth2MaxAbsErr, actualDiffIndR, actualGlossIndR, actualTransIndR)
//          aovAccumNeeContribution at depth=2 with carried wD=(0.2,0.3,0.4), wG=(0.5,0.2,0.1)
//          (must be used verbatim) into indirect buckets.

import common;
import math;
import bsdf;
import gpu_types;
import rng;
import path_integrator;

struct AovProbePush { float4* outputs; };
[[vk::push_constant]] AovProbePush pc;

[[vk::binding(0, 0)]] StructuredBuffer<GpuEmissiveTriangle> dummyEmissive;
[[vk::binding(1, 0)]] StructuredBuffer<float> dummyEmissiveCdf;
[[vk::binding(2, 0)]] StructuredBuffer<float> dummyMarginalCdf;
[[vk::binding(3, 0)]] StructuredBuffer<float> dummyConditionalCdf;
[[vk::binding(4, 0)]] Texture2D<float4> dummyEnv;
[[vk::binding(0, 0)]] SamplerState dummySampler;
[[vk::binding(5, 0)]] StructuredBuffer<GpuLight> dummyLights;

struct UnshadowedTracer : ITracer {
    float traceTransmittance(float3 origin, float3 direction, float tMax) { return 1.0; }
};

bool bitsEq3(float3 a, float3 b) {
    return all(asuint(a) == asuint(b));
}

float bucketSumMax(AovBuckets a) {
    const float3 s = a.diffuseDirect + a.diffuseIndirect + a.glossyDirect + a.glossyIndirect +
                     a.transmissionDirect + a.transmissionIndirect + a.environment + a.emit;
    return maxComp(s);
}

float3 bucketSumRGB(AovBuckets a) {
    return a.diffuseDirect + a.diffuseIndirect + a.glossyDirect + a.glossyIndirect +
           a.transmissionDirect + a.transmissionIndirect + a.environment + a.emit;
}

SurfaceHit makeAovSurf(GpuMaterial mat, float3 wo, uint depth) {
    SurfaceHit s = {};
    s.position = float3(0.0, 0.0, 0.1 * float(depth));
    s.shadowPos = s.position;
    s.normal = s.geoNormal = s.coatN = float3(0, 0, 1);
    s.T = s.coatT = float3(1, 0, 0);
    s.B = s.coatB = float3(0, 1, 0);
    s.wo = wo;
    s.backface = dot(wo, s.normal) < 0.0;
    s.mat = mat;
    s.matte = false;
    return s;
}

PathState initAovPathState(RngState seed, uint aovOn) {
    PathState s = {};
    s.radiance = 0.0.xxx;
    s.throughput = float3(1.0, 0.95, 1.05);
    s.depth = 0u;
    s.seed = seed;
    s.terminated = false;
    s.specularBounce = false;
    s.passedThrough = false;
    s.matteHoldout = false;
    s.lastBsdfPdf = 0.0;
    s.insideMedium = false;
    s.mediumBulkSss = false;
    s.captureRe = 0u;
    s.reCaptured = 0u;
    s.surfaceCount = 0u;
    s.captureTarget = kCaptureNone;
    s.disableRR = 1u;
    s.captureHybridMode = 0u;
    s.sampledAlphaPrev = 0.0;
    s.lastLobeType = 0u;
    s.arrivalDist = 0.0;
    s.prevPosition = 0.0.xxx;
    s.prevNormal = float3(0, 0, 1);
    s.rec = makeEmptyReconnectionCapture();
    s.aov = aovEmpty();
    s.aovPassDiffuse = float3(1.0, 0.0, 0.0);
    s.aovPassGlossy = 0.0.xxx;
    s.aovEnabled = aovOn;
    return s;
}

uint compareEstimatorStates(PathState a, PathState b) {
    uint mism = 0u;
    if (!bitsEq3(a.radiance, b.radiance)) ++mism;
    if (!bitsEq3(a.throughput, b.throughput)) ++mism;
    if (a.seed.key != b.seed.key || a.seed.index != b.seed.index || a.seed.dim != b.seed.dim) ++mism;
    if (a.terminated != b.terminated) ++mism;
    if (a.specularBounce != b.specularBounce) ++mism;
    if (asuint(a.lastBsdfPdf) != asuint(b.lastBsdfPdf)) ++mism;
    if (!bitsEq3(a.nextOrigin, b.nextOrigin)) ++mism;
    if (!bitsEq3(a.nextDirection, b.nextDirection)) ++mism;
    return mism;
}

GpuMaterial makeAovMaterial(uint matIdx) {
    GpuMaterial m = {};
    m.baseColorWeight = float4(0.8, 0.6, 0.4, 1.0);
    m.baseMetalnessDiffRough = float4(0.0, 0.0, 0.0, 0.0);
    m.specularColorWeight = float4(1.0, 1.0, 1.0, 1.0);
    m.specularRoughAnisoIor = float4(0.3, 0.0, 1.5, 0.0);
    m.transmissionColorWeight = float4(1.0, 1.0, 1.0, 0.0);
    m.transmissionParams = float4(0.0, 0.3, 0.0, 20.0);
    m.transmissionScatter = float4(0.0, 0.0, 0.0, 0.0);
    m.subsurfaceColorWeight = float4(1.0, 1.0, 1.0, 0.0);
    m.subsurfaceRadiusScale = float4(1.0, 1.0, 1.0, 0.01);
    m.thinFilmParams = float4(0.0, 1.5, 0.0, 0.0);
    m.coatColorWeight = float4(1.0, 1.0, 1.0, 0.0);
    m.coatRoughAnisoIorDark = float4(0.0, 0.0, 1.5, 0.0);
    m.fuzzColorWeight = float4(1.0, 1.0, 1.0, 0.0);
    m.fuzzRoughPad = float4(0.5, 0.0, 0.0, 0.0);
    m.emissionColorLum = float4(0.0, 0.0, 0.0, 0.0);
    m.opacityFlagsPad = float4(1.0, 0.0, 0.0, 0.0);
    m.textureIndices = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices2 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices3 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices4 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices5 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);

    if (matIdx == 1u) {
        m.baseColorWeight = float4(1.0, 1.0, 1.0, 1.0);
        m.specularRoughAnisoIor = float4(0.2, 0.0, 1.5, 0.0);
        m.transmissionColorWeight.w = 0.5;
        m.transmissionParams.y = 0.2;
    } else if (matIdx == 2u) {
        m.subsurfaceColorWeight = float4(0.8, 0.4, 0.2, 1.0);
        m.opacityFlagsPad = float4(1.0, 0.0, 0.0, 1.0);
    } else if (matIdx == 3u) {
        m.specularRoughAnisoIor.z = 1.0; // index-matched: Fresnel identically 0, pure diffuse
    }
    return m;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    const uint tid = id.x;
    if (tid >= 192u) {
        return;
    }

    if (tid < 64u) {
        const GpuMaterial mat = makeAovMaterial(0u);
        GpuMaterial emitMat = mat;
        emitMat.emissionColorLum = float4(0.3, 0.2, 0.4, 1.5);
        const SurfaceHit s0 = makeAovSurf(emitMat, normalize(float3(0.3, 0.0, 1.0)), 0u);
        UnshadowedTracer tracer;

        PathState off = initAovPathState(makeRngState(4242u, tid), 0u);
        PathState on  = initAovPathState(makeRngState(4242u, tid), 1u);

        integrateSurface(tracer, s0, 0u, dummyEmissive, dummyEmissiveCdf,
            dummyMarginalCdf, dummyConditionalCdf, 0u, 0u, false, 0.0, float4(0, 0, 0, 1),
            dummyEnv, dummySampler, dummyLights, 0u, false, off);
        integrateSurface(tracer, s0, 0u, dummyEmissive, dummyEmissiveCdf,
            dummyMarginalCdf, dummyConditionalCdf, 0u, 0u, false, 0.0, float4(0, 0, 0, 1),
            dummyEnv, dummySampler, dummyLights, 0u, false, on);

        uint mism = compareEstimatorStates(off, on);
        const float3 passDAfterB0 = on.aovPassDiffuse;
        const float3 passGAfterB0 = on.aovPassGlossy;

        if (!off.terminated && !on.terminated) {
            SurfaceHit s1 = makeAovSurf(mat, normalize(float3(-0.2, 0.1, 1.0)), 1u);
            PathState off1 = off;
            PathState on1 = on;
            off1.depth = 1u;
            on1.depth = 1u;
            integrateSurface(tracer, s1, 0u, dummyEmissive, dummyEmissiveCdf,
                dummyMarginalCdf, dummyConditionalCdf, 0u, 0u, false, 0.0, float4(0, 0, 0, 1),
                dummyEnv, dummySampler, dummyLights, 0u, false, off1);
            integrateSurface(tracer, s1, 0u, dummyEmissive, dummyEmissiveCdf,
                dummyMarginalCdf, dummyConditionalCdf, 0u, 0u, false, 0.0, float4(0, 0, 0, 1),
                dummyEnv, dummySampler, dummyLights, 0u, false, on1);
            mism += compareEstimatorStates(off1, on1);
            off = off1;
            on = on1;
            // Cycles shade_surface.h:600 only updates pass weights at bounce == 0.
            if (!bitsEq3(passDAfterB0, on.aovPassDiffuse) || !bitsEq3(passGAfterB0, on.aovPassGlossy)) {
                ++mism;
            }
        }

        const float3 bSum = bucketSumRGB(on.aov);
        const float consErr = maxComp(abs(bSum - on.radiance)) / max(maxComp(abs(on.radiance)), 1.0e-3);
        pc.outputs[tid] = float4(float(mism), consErr, maxComp(on.radiance), passDAfterB0.x);
        return;
    }

    const uint c = tid - 64u;
    if (c >= 32u) {
        return;
    }
    const uint matIdx = c / 8u;
    const uint rem = c % 8u;
    const uint dirIdx = rem / 2u;
    const uint kCase = rem % 2u; // 0: weights direct check, 1: NEE check at depth 0 and 2

    const GpuMaterial mat = makeAovMaterial(matIdx);
    const float3 n = float3(0.0, 0.0, 1.0), t = float3(1.0, 0.0, 0.0), b = float3(0.0, 1.0, 0.0);
    const float3 wo = normalize(float3(0.4, 0.1, 1.0));
    float3 wi = normalize(float3(0.3, 0.1, 0.9));
    if (dirIdx == 1u) wi = normalize(float3(0.15, 0.0, -0.98));
    else if (dirIdx == 2u) wi = normalize(float3(0.4, 0.0, -0.9));
    else if (dirIdx == 3u) wi = normalize(float3(0.8, 0.0, 0.6));

    float3 wD, wG;
    evalBSDFPassWeights(mat, wo, wi, n, t, b, n, t, b, false, wD, wG);
    const float3 fD = evalBSDF(mat, wo, wi, n, t, b, n, t, b, false, false, kAovMaskDiffuse);
    const float3 fG = evalBSDF(mat, wo, wi, n, t, b, n, t, b, false, false, kAovMaskGlossy);
    const float3 fT = evalBSDF(mat, wo, wi, n, t, b, n, t, b, false, false, kAovMaskTrans);
    const float3 fAll = evalBSDF(mat, wo, wi, n, t, b, n, t, b, false, false, -1);
    const float partErr = maxComp(abs((fD + fG + fT) - fAll)) / max(maxComp(fAll), 1.0e-6);
    const float3 wT = 1.0.xxx - wD - wG;
    const float minWT = min(wT.x, min(wT.y, wT.z));

    const float3 contrib = float3(2.0, 3.0, 4.0);
    AovBuckets nee0 = aovEmpty();
    const float3 bogusCarriedD = float3(0.9, 0.8, 0.7);
    const float3 bogusCarriedG = float3(0.05, 0.1, 0.0);
    aovAccumNeeContribution(mat, wo, wi, n, t, b, n, t, b, false, 0u, bogusCarriedD, bogusCarriedG, nee0, contrib);
    const float3 expD0 = wD * contrib;
    const float3 expG0 = wG * contrib;
    const float3 expT0 = wT * contrib;
    float nee0Err = maxComp(abs(nee0.diffuseDirect - expD0));
    nee0Err += maxComp(abs(nee0.glossyDirect - expG0));
    nee0Err += maxComp(abs(nee0.transmissionDirect - expT0));
    nee0Err += maxComp(nee0.diffuseIndirect) + maxComp(nee0.glossyIndirect) + maxComp(nee0.transmissionIndirect);
    nee0Err += maxComp(nee0.environment) + maxComp(nee0.emit);

    const float3 carriedD2 = float3(0.2, 0.3, 0.4);
    const float3 carriedG2 = float3(0.5, 0.2, 0.1);
    AovBuckets nee2 = aovEmpty();
    aovAccumNeeContribution(mat, wo, wi, n, t, b, n, t, b, false, 2u, carriedD2, carriedG2, nee2, contrib);
    const float3 expD2 = carriedD2 * contrib;
    const float3 expG2 = carriedG2 * contrib;
    const float3 expT2 = (1.0.xxx - carriedD2 - carriedG2) * contrib;
    float nee2Err = maxComp(abs(nee2.diffuseIndirect - expD2));
    nee2Err += maxComp(abs(nee2.glossyIndirect - expG2));
    nee2Err += maxComp(abs(nee2.transmissionIndirect - expT2));
    nee2Err += maxComp(nee2.diffuseDirect) + maxComp(nee2.glossyDirect) + maxComp(nee2.transmissionDirect);
    nee2Err += maxComp(nee2.environment) + maxComp(nee2.emit);

    const uint outBase = 64u + c * 4u;
    pc.outputs[outBase + 0u] = float4(wD, partErr);
    pc.outputs[outBase + 1u] = float4(wG, minWT);
    pc.outputs[outBase + 2u] = float4(nee0Err, nee0.diffuseDirect.x, nee0.glossyDirect.x, nee0.transmissionDirect.x);
    pc.outputs[outBase + 3u] = float4(nee2Err, nee2.diffuseIndirect.x, nee2.glossyIndirect.x, nee2.transmissionIndirect.x);
}
