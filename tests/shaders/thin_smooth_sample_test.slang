// thin_smooth_sample_test.slang — sampler/pdf support & energy consistency for smooth thin-walled dielectrics.
//
// Executes production `sampleBSDF` and `pdfBSDF` on GPU across thin-walled dielectric materials
// with roughness {0, 0.01} and t {0, 0.5, 1} at view angles {30, 75, 88, 89.95} deg (including
// grazing ~89.95 deg, where thin-walled rough=0 previously produced continuous VNDF samples at
// alpha=1e-8 whose reflectionPdf was zeroed by float32 noise while diffuse-only pdf remained,
// yielding continuous sample weights of ~4e5).
//
// One workgroup of 64 threads per row; 2 rows per config (16 configs -> 32 rows):
//   row 2*c+0: (maxNonDeltaWeight, fracNonDeltaWeightOver4, deltaFrac, deltaFracSe)
//   row 2*c+1: (pdfContinuousIntegral, pdfPlusDeltaMass, meanWeightLuma, meanWeightLumaSe)
// For importance=true (symmetric power transport) on a lossless white sheet (no volume walk:
// depth=0, thin wall never enters medium) E[sample.weight] power expectation = 1 and
// pdfContinuousIntegral + P_delta = 1.

import common;
import math;
import bsdf;
import gpu_types;
import rng;

struct ThinTestPush { float4* outputs; };
[[vk::push_constant]] ThinTestPush pc;

groupshared float4 gRed[64];
groupshared float gRedF[64];

float4 reduceSum4(float4 v, uint lane) {
    gRed[lane] = v;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 32u; stride > 0u; stride >>= 1u) {
        if (lane < stride) gRed[lane] += gRed[lane + stride];
        GroupMemoryBarrierWithGroupSync();
    }
    const float4 r = gRed[0];
    GroupMemoryBarrierWithGroupSync();
    return r;
}

float reduceMaxF(float v, uint lane) {
    gRedF[lane] = v;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 32u; stride > 0u; stride >>= 1u) {
        if (lane < stride) gRedF[lane] = max(gRedF[lane], gRedF[lane + stride]);
        GroupMemoryBarrierWithGroupSync();
    }
    const float r = gRedF[0];
    GroupMemoryBarrierWithGroupSync();
    return r;
}

GpuMaterial thinMat(float t, float rough) {
    GpuMaterial m = {};
    m.baseColorWeight = float4(1.0, 1.0, 1.0, 1.0);
    m.baseMetalnessDiffRough = float4(0.0, 0.0, 0.0, 0.0);
    m.specularColorWeight = float4(1.0, 1.0, 1.0, 1.0);
    m.specularRoughAnisoIor = float4(rough, 0.0, 1.5, 0.0);
    m.transmissionColorWeight = float4(1.0, 1.0, 1.0, t);
    m.transmissionParams = float4(0.0, 0.0, 0.0, 20.0);
    m.transmissionScatter = float4(0.0, 0.0, 0.0, 0.0);
    m.subsurfaceColorWeight = float4(1.0, 1.0, 1.0, 0.0);
    m.subsurfaceRadiusScale = float4(1.0, 1.0, 1.0, 0.0);
    m.thinFilmParams = float4(0.0, 1.5, 0.0, 0.0);
    m.coatColorWeight = float4(1.0, 1.0, 1.0, 0.0);
    m.coatRoughAnisoIorDark = float4(0.1, 0.0, 1.5, 0.0);
    m.fuzzColorWeight = float4(1.0, 1.0, 1.0, 0.0);
    m.fuzzRoughPad = float4(0.3, 0.0, 0.0, 0.0);
    m.emissionColorLum = float4(0.0, 0.0, 0.0, 0.0);
    m.opacityFlagsPad = float4(1.0, 0.0, 0.0, 1.0); // opacity 1, thin-walled = true
    m.textureIndices = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices2 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices3 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices4 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices5 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    return m;
}

float luma3bs(float3 c) {
    return 0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z;
}

float pdfLumIntegral(GpuMaterial mat, float3 wo, uint lane) {
    const float3 n = float3(0, 0, 1), t = float3(1, 0, 0), b = float3(0, 1, 0);
    float3 Ns, Ts, Bs;
    orientFrame(wo, n, t, b, Ns, Ts, Bs);
    const uint nD = 1024u;
    const float dx = 2.0 / float(nD);
    float sumP = 0.0;
    // Both hemispheres integrated exactly via projected disk (dw = dx dy / |localWi.z|).
    for (uint pass = 0u; pass < 2u; ++pass) {
        const float sgn = (pass == 0u) ? 1.0 : -1.0;
        for (uint iy = lane; iy < nD; iy += 64u) {
            const float y = (float(iy) + 0.5) * dx - 1.0;
            for (uint ix = 0u; ix < nD; ++ix) {
                const float x = (float(ix) + 0.5) * dx - 1.0;
                const float r2 = x * x + y * y;
                if (r2 >= 1.0) continue;
                const float lz = sgn * sqrt(1.0 - r2);
                const float3 localWi = float3(x, y, lz);
                const float3 wi = toWorld(localWi, Ts, Bs, Ns);
                sumP += pdfBSDF(mat, wo, wi, n, t, b, n, t, b, false) * dx * dx / abs(lz);
            }
        }
    }
    return reduceSum4(float4(sumP, 0.0, 0.0, 0.0), lane).x;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    const uint row = group.x;
    if (row >= 36u) return;

    if (row >= 32u) {
        // Exact local vectors captured from the exploding vertex of sample 812 (lampBulb thin-walled rough=0).
        const float3 n = float3(0, 0, 1), t = float3(1, 0, 0), b = float3(0, 1, 0);
        const float3 woE = float3(-0.79241383, 0.60998321, 0.00079289);
        const float3 wiE = float3(0.79241395, -0.60998327, 0.00079295);
        GpuMaterial m = thinMat(0.0, 0.0);
        if (row == 32u) {
            if (lane == 0u) {
                const float3 f = evalBSDF(m, woE, wiE, n, t, b, n, t, b, false);
                const float p = pdfBSDF(m, woE, wiE, n, t, b, n, t, b, false);
                pc.outputs[32] = float4(luma3bs(f), p, abs(wiE.z), max(f.x, max(f.y, f.z)));
            }
            return;
        }
        // rows 33..35: MC sampleBSDF at exact woE with N=(0,0,1) — rows 33 imp=false, 34 imp=true, 35 coarse integral
        const bool imp = (row != 33u);
        float sW = 0.0, sW2 = 0.0, sBig = 0.0, sDelta = 0.0;
        float localMax = 0.0;
        const uint N = 131072u;
        for (uint s = lane; s < N; s += 64u) {
            RngState rng = makeRngState(13579u + row * 13u, s);
            BSDFSample bs = sampleBSDF(m, woE, n, t, b, n, t, b, false, rng, imp);
            float w = bs.weight.x; // gray/achromatic material -> x channel
            if (!isfinite(w)) w = 1.0e30;
            sW += w;
            sW2 += w * w;
            if (!bs.isDelta) {
                localMax = max(localMax, w);
                if (w > 100.0) sBig += 1.0;
            }
            sDelta += bs.isDelta ? 1.0 : 0.0;
        }
        const float maxW = reduceMaxF(localMax, lane);
        const float4 r = reduceSum4(float4(sW, sW2, sBig, sDelta), lane);
        const float invN = 1.0 / float(N);
        if (lane == 0u) pc.outputs[row] = float4(maxW, r.x * invN, r.z * invN, r.w * invN);
        return;
    }
    const uint c = row / 2u;
    const uint sub = row % 2u;

    static const float ts[4] = {0.0, 0.5, 1.0, 0.5};
    static const float rgs[4] = {0.0, 0.0, 0.0, 0.35};
    static const float degs[4] = {30.0, 75.0, 88.0, 89.95};
    const float tW = ts[c / 4u];
    const float rough = rgs[c / 4u];
    const float deg = degs[c % 4u];
    const float th = radians(deg);
    const float3 wo = float3(sin(th), 0.0, cos(th));
    GpuMaterial m = thinMat(tW, rough);
    const float3 n = float3(0, 0, 1), t = float3(1, 0, 0), b = float3(0, 1, 0);

    if (sub == 0u) {
        float localMaxND = 0.0;
        float sumOver4 = 0.0, sumDelta = 0.0, sumDelta2 = 0.0;
        const uint N = 131072u;
        for (uint s = lane; s < N; s += 64u) {
            RngState rng = makeRngState(424242u + c * 97u, s);
            BSDFSample bs = sampleBSDF(m, wo, n, t, b, n, t, b, false, rng, true);
            if (!bs.isDelta) {
                const float mw = max(bs.weight.x, max(bs.weight.y, bs.weight.z));
                if (isfinite(mw)) localMaxND = max(localMaxND, mw); else localMaxND = 1.0e30;
                if (mw > 4.0 || !isfinite(mw)) sumOver4 += 1.0;
            }
            const float d = bs.isDelta ? 1.0 : 0.0;
            sumDelta += d;
            sumDelta2 += d * d;
        }
        const float maxND = reduceMaxF(localMaxND, lane);
        const float4 r = reduceSum4(float4(sumOver4, sumDelta, sumDelta2, 0.0), lane);
        const float invN = 1.0 / float(N);
        const float dFrac = r.y * invN;
        const float dSe = sqrt(max(r.z * invN - dFrac * dFrac, 0.0) * invN);
        if (lane == 0u) pc.outputs[row] = float4(maxND, r.x * invN, dFrac, dSe);
        return;
    }

    const float pdfInt = pdfLumIntegral(m, wo, lane);
    float sW = 0.0, sValid = 0.0;
    const uint N = 131072u;
    for (uint s = lane; s < N; s += 64u) {
        RngState rng = makeRngState(919191u + c * 57u, s);
        BSDFSample bs = sampleBSDF(m, wo, n, t, b, n, t, b, false, rng, true);
        float w = luma3bs(bs.weight);
        if (!all(isfinite(bs.weight))) w = 1.0e30;
        sW += w;
        const float maxW = max(bs.weight.x, max(bs.weight.y, bs.weight.z));
        const bool okC = !bs.isDelta && bs.pdf > 0.0 && maxW > 0.0 && all(isfinite(bs.weight));
        sValid += okC ? 1.0 : 0.0;
    }
    const float4 r = reduceSum4(float4(sW, sValid, 0.0, 0.0), lane);
    const float invN = 1.0 / float(N);
    const float mW = r.x * invN;
    const float pValid = r.y * invN;
    // Bernoulli standard error of the measured valid-continuous fraction.
    const float seBern = sqrt(max(pValid - pValid * pValid, 0.0) * invN);
    if (lane == 0u) pc.outputs[row] = float4(pdfInt, pValid, seBern, mW);
}
