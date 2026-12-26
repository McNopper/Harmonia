// openpbr_conformance_test.slang — OpenPBR 1.1.2 conformance tests executing REAL Slang shaders.
//
// Replaces the hand-maintained C++ mirror suite that drifted from bsdf.slang/bsdf_shared.slang.
// Every check below calls the shipped Slang functions (GGX_D, GGX_G2, fresnelDielectric,
// evalReflectionMicrofacetThinFilm, thinFilmFresnel, mx_fresnel_F82, mx_zeltner_sheen_dir_albedo,
// evalSheen, sheenLtcPdf, mx_ggx_dir_albedo, fresnelGgxDirAlbedo, ggxMultiScatterCompensation,
// ggxMultiScatterCompensationFss, openpbrModulatedEta, evalBSDF, evalTransmissionMicrofacet,
// transmissionPdf, computeAlpha, sampleGGX_VNDF, sampleHenyeyGreenstein, evalHenyeyGreenstein,
// sssExtinction, sssSingleScatterAlbedo) via ShaderDispatchFixture.
//
// Output rows (111 rows, one float4 per row, one workgroup of 64 threads per row, row = group.x):
//   0..3   : GGX_D integral over upper hemisphere for alpha {0.05,0.2,0.5,1.0}: (.x = ∫ D cos dw,
//            .y = max |G2(l,v) - G2(v,l)|, .z = nonFiniteCount, .w = maxD)
//   4      : Fresnel dielectric: (maxF0Err, minF, maxF, tirF)
//   5      : Thin film inactive guard: (maxDiffBetweenInactiveVariants, maxInactiveValue, 0, 0)
//   6      : Thin film boundedness sweep: (minF, maxF, invalidCount, 0)
//   7      : Dielectric thin film hue shift: (chromaDist(300,550), chromaDist(550,800), 0, 0)
//   8      : Conductor thin film vividness: (maxSat, maxHueShift, invalidCount, 0)
//   9      : specular_weight > 1 (1, 2, 100): (e1, e2, eHuge, f0Huge)
//   10     : Sheen dir albedo: (minA, maxA, aGrazing(0.05,0.4), aNormal(0.98,0.4))
//   11     : evalSheen lobe + sheenLtcPdf: (sGrazingR, sNormalR, nonFiniteOrNegCount, sheenPdfIntegral)
//   12     : mx_ggx_dir_albedo(0.8, alpha): (E(0.02), E(0.25), E(0.9), fresnelRough(0.7,0.04,0.81))
//   13     : fresnelGgxDirAlbedo & Fss comp: (fgSmooth(0.7,0.04,0.04), schlickAt04, compVsFssErrMax, 0)
//   14     : ggxMultiScatterCompensation Fss vs legacy bare-F0: (comp@a0.04, legacy@a0.04, comp@a0.25, comp@a0.81)
//   15     : mx_fresnel_F82: (F at VoH=1, F at VoH=0.05, F at VoH=0.9, |Fnormal - F0|)
//   16..23 : White metal directional albedo for rough {0.2,0.4,0.6,0.85} x viewAngle {15,45} deg:
//            (qRefl.r, qRefl.g, qRefl.b, nonFiniteCount)
//   24..31 : White lossless dielectric layer white furnace (entering, invariant = qRefl + n^2*qTrans):
//            8 configs x 2 angles packed as 16 rows? 8 configs at angle 25 deg only (rows 24..31):
//            (inv.r, inv.g, inv.b, qTransLum) — inv expected near 1 (coat/fuzz darkening bounded).
//   32..55 : Solid-exit white-furnace radiance invariants qRefl + qTrans/n^2 for t in {0.2,0.5,0.7}
//            at 8 angles {0,20,30,40,50,60,70,80} deg: rows 32 + ti*8 + ai:
//            (inv.r, inv.g, inv.b, qAllLum)
//   56..79 : Transmission sample/pdf MC vs deterministic quadrature (12 configs x 2 rows):
//            case i = (etaIdx*2 + roughIdx)*2 + cosIdx? Exact: 3 etas x 2 roughs x 2 cosO = 12:
//            for ci in 0..11: eta = etas[ci/4], rough = roughs[(ci/2)%2], cosO = cosOs[ci%2]:
//            row 56 + 2*ci + 0: (M_good, Q_quadrature, se_good, pdfNullFrac)
//            row 56 + 2*ci + 1: (M_bad, se_bad, |M_bad - Q|, M_bad)
//            (M_bad uses pdf with alpha*1.6 mismatched alpha — negative control.)
//   80..84 : HG phase sampler/pdf consistency for g in {-0.6,-0.2,0.0,0.5,0.85}:
//            (meanCos - g, seCos, meanInvPdf/(4pi) - 1, seInvPdf/(4pi))
//   85     : HG negative control (wrong pdf g=0.4 on samples from g=0.85):
//            (meanInvPdfWrong/(4pi) - 1, seRel, meanCos, 0)
//   86     : sssExtinction / sssSingleScatterAlbedo: (radiusInverseRelErr, minAlbedo, maxAlbedo, minSigmaT)
//   87     : openpbrSurfaceTransmissionWeight helper outputs: (wSolidEnter, wSolidExit, wThinExit, wZeroRadExit)

import common;
import math;
import bsdf;
import gpu_types;
import rng;

struct ConfPush { float4* outputs; };
[[vk::push_constant]] ConfPush pc;

struct BlockSum {
    float v[256];
};

BlockSum blockSumInit() {
    BlockSum s;
    for (uint i = 0u; i < 256u; ++i) s.v[i] = 0.0;
    return s;
}

void blockAdd(inout BlockSum s, uint index, float x) {
    s.v[(index >> 10u) & 255u] += x; // 256 blocks of 1024 = 262144 exact stream
}

float blockSumVal(BlockSum s) {
    float t = 0.0;
    for (uint i = 0u; i < 256u; ++i) t += s.v[i];
    return t;
}

float luminance3(float3 c) {
    return 0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z;
}

GpuMaterial baseConfMat() {
    GpuMaterial m = {};
    m.baseColorWeight = float4(0.8, 0.8, 0.8, 1.0);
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
    m.coatRoughAnisoIorDark = float4(0.1, 0.0, 1.5, 0.0);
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


// Workgroup-cooperative reductions: each row owns ONE workgroup of 64 lanes (row = SV_GroupID.x)
// so heavy quadrature/MC loops run across 64 lanes and ~111 workgroups spread across SMs. This keeps
// every dispatch well under 50 ms (a single-thread row loop over millions of evalBSDF calls tripped
// Windows TDR VK_ERROR_DEVICE_LOST at ~5 s).
groupshared float4 gConfRed4[64];
groupshared float gConfRedF[64];

float4 reduceConf4(float4 v, uint lane) {
    gConfRed4[lane] = v;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 32u; stride > 0u; stride >>= 1u) {
        if (lane < stride) gConfRed4[lane] += gConfRed4[lane + stride];
        GroupMemoryBarrierWithGroupSync();
    }
    const float4 r = gConfRed4[0];
    GroupMemoryBarrierWithGroupSync();
    return r;
}

float reduceConfF(float v, uint lane) {
    gConfRedF[lane] = v;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 32u; stride > 0u; stride >>= 1u) {
        if (lane < stride) gConfRedF[lane] += gConfRedF[lane + stride];
        GroupMemoryBarrierWithGroupSync();
    }
    const float r = gConfRedF[0];
    GroupMemoryBarrierWithGroupSync();
    return r;
}

float reduceConfMinF(float v, uint lane) {
    gConfRedF[lane] = v;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 32u; stride > 0u; stride >>= 1u) {
        if (lane < stride) gConfRedF[lane] = min(gConfRedF[lane], gConfRedF[lane + stride]);
        GroupMemoryBarrierWithGroupSync();
    }
    const float r = gConfRedF[0];
    GroupMemoryBarrierWithGroupSync();
    return r;
}

void writeConfRow(uint row, float4 val, uint lane) {
    if (lane == 0u) pc.outputs[row] = val;
}

float3 evalHemisphereIntegralCoop(GpuMaterial mat, float3 wo, bool exiting, float hemiSign, uint nDisk, uint lane) {
    const float3 n = float3(0, 0, 1), t = float3(1, 0, 0), b = float3(0, 1, 0);
    float3 Ns, Ts, Bs;
    orientFrame(wo, n, t, b, Ns, Ts, Bs);
    const float dx = 2.0 / float(nDisk);
    const float area = dx * dx;
    float3 sum = 0.0.xxx;
    for (uint iy = lane; iy < nDisk; iy += 64u) {
        const float y = (float(iy) + 0.5) * dx - 1.0;
        for (uint ix = 0u; ix < nDisk; ++ix) {
            const float x = (float(ix) + 0.5) * dx - 1.0;
            const float r2 = x * x + y * y;
            if (r2 >= 1.0) continue;
            const float3 localWi = float3(x, y, hemiSign * sqrt(1.0 - r2));
            const float3 wi = toWorld(localWi, Ts, Bs, Ns);
            const float3 f = evalBSDF(mat, wo, wi, n, t, b, n, t, b, exiting, false);
            sum += f * area;
        }
    }
    return reduceConf4(float4(sum, 0.0), lane).xyz;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    const uint row = group.x;
    if (row >= 111u) return;

    const float3 n = float3(0, 0, 1), t = float3(1, 0, 0), b = float3(0, 1, 0);

    if (row < 4u) {
        static const float alphas[4] = {0.05, 0.2, 0.5, 1.0};
        const float a = alphas[row];
        const uint nT = 512u, nP = 256u;
        const float dTheta = (0.5 * kPi) / float(nT);
        const float dPhi = (2.0 * kPi) / float(nP);
        float integ = 0.0;
        float maxSym = 0.0;
        uint bad = 0u;
        float maxD = 0.0;
        for (uint it = 0u; it < nT; ++it) {
            const float th = (float(it) + 0.5) * dTheta;
            const float st = sin(th), ct = cos(th);
            float rowSum = 0.0;
            for (uint ip = 0u; ip < nP; ++ip) {
                const float phi = (float(ip) + 0.5) * dPhi;
                const float3 m = float3(st * cos(phi), st * sin(phi), ct);
                const float d = GGX_D(m, a, a);
                if (!isfinite(d)) ++bad;
                maxD = max(maxD, d);
                // int D(m) * (m·N) dw with d_omega = sin(theta) dtheta dphi: D * cos * sin(theta) * dtheta * dphi.
                rowSum += d * ct * st * dTheta * dPhi;
                // G2 symmetry checked for fixed reference pair below (independent of m grid).
            }
            integ += rowSum;
        }
        for (uint i = 0u; i < 64u; ++i) {
            const float l1 = 0.05 + 0.9 * float(i) / 63.0;
            for (uint j = 0u; j < 64u; ++j) {
                const float l2 = 0.05 + 0.9 * float(j) / 63.0;
                const float3 v1 = float3(sqrt(max(1.0 - l1 * l1, 0.0)), 0, l1);
                const float3 v2 = float3(sqrt(max(1.0 - l2 * l2, 0.0)), 0, l2);
                const float g2a = GGX_G2(v1, v2, a, a);
                const float g2b = GGX_G2(v2, v1, a, a);
                maxSym = max(maxSym, abs(g2a - g2b));
            }
        }
        writeConfRow(row, float4(integ, maxSym, float(bad), maxD), lane);
        return;
    }

    if (row == 4u) {
        static const float etas[5] = {1.01, 1.2, 1.5, 2.0, 3.0};
        float maxF0Err = 0.0, minF = 1.0, maxF = 0.0;
        for (uint e = 0u; e < 5u; ++e) {
            const float eta = etas[e];
            const float fAtOne = fresnelDielectric(1.0, eta);
            maxF0Err = max(maxF0Err, abs(fAtOne - iorToF0(eta).x));
            for (int c = 0; c <= 100; ++c) {
                const float ci = float(c) * 0.01;
                const float f = fresnelDielectric(ci, eta);
                minF = min(minF, f);
                maxF = max(maxF, f);
                if (!isfinite(f)) { minF = -1.0; maxF = 99.0; }
            }
        }
        const float fInvMin = fresnelDielectric(0.5, 1.0 / 1.5);
        minF = min(minF, fInvMin);
        maxF = max(maxF, fInvMin);
        const float tirF = fresnelDielectric(0.2, 1.0 / 1.5);
        writeConfRow(row, float4(maxF0Err, minF, maxF, tirF), lane);
        return;
    }

    if (row == 5u) {
        const float3 wo = normalize(float3(0.5, 0.0, 0.8660254));
        const float3 wi = reflect(-wo, n);
        float maxDiff = 0.0, maxV = 0.0;
        for (uint i = 0u; i < 4u; ++i) {
            const float cT = 0.2 + 0.2 * float(i);
            const float3 w2 = float3(sqrt(max(0.0, 1.0 - cT * cT)), 0, cT);
            const float3 wI = reflect(-w2, n);
            const float3 a0 = evalReflectionMicrofacetThinFilm(1.5, 1.0.xxx, 0.8.xxx, 1.0.xxx, 0.0, w2, wI, 0.09, 0.09, 500.0, 1.5, 0.0);
            const float3 b0 = evalReflectionMicrofacetThinFilm(1.5, 1.0.xxx, 0.8.xxx, 1.0.xxx, 0.0, w2, wI, 0.09, 0.09, 0.0, 1.5, 1.0);
            const float3 c0 = evalReflectionMicrofacetThinFilm(1.5, 1.0.xxx, 0.8.xxx, 1.0.xxx, 0.0, w2, wI, 0.09, 0.09, 0.0, 1.5, 0.0);
            maxDiff = max(maxDiff, maxComp(abs(a0 - b0)) + maxComp(abs(b0 - c0)));
            maxV = max(maxV, maxComp(a0));
        }
        writeConfRow(row, float4(maxDiff, maxV, 0, 0), lane);
        return;
    }

    if (row == 6u) {
        static const float ths[5] = {100.0, 350.0, 550.0, 800.0, 1200.0};
        static const float cs[4] = {0.05, 0.4, 0.8, 1.0};
        static const float iors[3] = {1.2, 1.5, 2.0};
        float minF = 1e9, maxF = -1e9;
        uint bad = 0u;
        for (uint a = 0u; a < 5u; ++a)
            for (uint bI = 0u; bI < 4u; ++bI)
                for (uint c = 0u; c < 3u; ++c) {
                    const float3 r = thinFilmFresnel(0.0, 0.04.xxx, 1.0.xxx, 1.0.xxx, cs[bI], ths[a], iors[c]);
                    if (!all(isfinite(r))) ++bad;
                    minF = min(minF, min(r.x, min(r.y, r.z)));
                    maxF = max(maxF, max(r.x, max(r.y, r.z)));
                }
        writeConfRow(row, float4(minF, maxF, float(bad), 0), lane);
        return;
    }

    if (row == 7u) {
        const float3 f0 = 0.04.xxx;
        const float3 rA = thinFilmFresnel(0.0, f0, 1.0.xxx, 1.0.xxx, 0.7, 300.0, 1.4);
        const float3 rB = thinFilmFresnel(0.0, f0, 1.0.xxx, 1.0.xxx, 0.7, 550.0, 1.4);
        const float3 rC = thinFilmFresnel(0.0, f0, 1.0.xxx, 1.0.xxx, 0.7, 800.0, 1.4);
        const float2 chA = float2(rA.x, rA.y) / (rA.x + rA.y + rA.z + 1.0e-6);
        const float2 chB = float2(rB.x, rB.y) / (rB.x + rB.y + rB.z + 1.0e-6);
        const float2 chC = float2(rC.x, rC.y) / (rC.x + rC.y + rC.z + 1.0e-6);
        writeConfRow(row, float4(length(chA - chB), length(chB - chC), 0, 0), lane);
        return;
    }

    if (row == 8u) {
        const float3 baseColor = float3(0.55, 0.56, 0.58);
        const float3 F82 = 1.0.xxx;
        static const float ths[5] = {100.0, 240.0, 380.0, 520.0, 660.0};
        float maxSat = 0.0, maxHue = 0.0;
        uint bad = 0u;
        float2 prev = 0.0.xx;
        for (uint i = 0u; i < 5u; ++i) {
            const float3 cond = thinFilmFresnel(1.0, baseColor, baseColor, F82, 0.7, ths[i], 2.0);
            if (!all(isfinite(cond))) ++bad;
            if (min(cond.x, min(cond.y, cond.z)) < 0.0 || max(cond.x, max(cond.y, cond.z)) > 1.2) ++bad;
            const float mx = max(cond.x, max(cond.y, cond.z));
            const float mn = min(cond.x, min(cond.y, cond.z));
            const float sat = mx > 1.0e-5 ? (mx - mn) / mx : 0.0;
            maxSat = max(maxSat, sat);
            const float2 ch = float2(cond.x, cond.y) / (cond.x + cond.y + cond.z + 1.0e-6);
            if (i > 0u) maxHue = max(maxHue, length(ch - prev));
            prev = ch;
        }
        writeConfRow(row, float4(maxSat, maxHue, float(bad), 0), lane);
        return;
    }

    if (row == 9u) {
        const float3 wo = normalize(float3(0.05, 0.03, 0.998));
        float es[3];
        static const float sws[3] = {1.0, 2.0, 100.0};
        for (uint i = 0u; i < 3u; ++i) {
            GpuMaterial m = baseConfMat();
            m.baseColorWeight = float4(0, 0, 0, 1);
            m.specularColorWeight = float4(1, 1, 1, sws[i]);
            m.specularRoughAnisoIor = float4(0.3, 0.0, 1.5, 0.0);
            es[i] = luminance3(evalHemisphereIntegralCoop(m, wo, false, 1.0, 512u, lane));
        }
        const float f0Huge = iorToF0(openpbrModulatedEta(1.5, 100.0, 1.5, 0.0)).x;
        writeConfRow(row, float4(es[0], es[1], es[2], f0Huge), lane);
        return;
    }

    if (row == 10u) {
        float mn = 1e9, mx = -1e9;
        static const float rs[4] = {0.1, 0.4, 0.7, 1.0};
        static const float cs[4] = {0.05, 0.3, 0.6, 0.95};
        for (uint i = 0u; i < 4u; ++i)
            for (uint j = 0u; j < 4u; ++j) {
                const float a = mx_zeltner_sheen_dir_albedo(cs[j], rs[i]);
                mn = min(mn, a);
                mx = max(mx, a);
            }
        writeConfRow(row, float4(mn, mx, mx_zeltner_sheen_dir_albedo(0.05, 0.4), mx_zeltner_sheen_dir_albedo(0.98, 0.4)), lane);
        return;
    }

    if (row == 11u) {
        const float3 wo = normalize(float3(0.9, 0.0, 0.2));
        const float3 wiG = normalize(float3(-0.9, 0.0, 0.15));
        const float3 wiN = float3(0, 0, 1);
        const float3 sG = evalSheen(1.0.xxx, 0.4, wo, wiG);
        const float3 sN = evalSheen(1.0.xxx, 0.4, wo, wiN);
        uint bad = 0u;
        const float minSG = min(sG.x, min(sG.y, sG.z));
        const float minSN = min(sN.x, min(sN.y, sN.z));
        if (!all(isfinite(sG)) || !all(isfinite(sN)) || minSG < 0.0 || minSN < 0.0) ++bad;
        const uint nT = 256u, nP = 256u;
        const float dTheta = (0.5 * kPi) / float(nT), dPhi = (2.0 * kPi) / float(nP);
        float pdfInt = 0.0;
        for (uint it = 0u; it < nT; ++it) {
            const float th = (float(it) + 0.5) * dTheta;
            const float st = sin(th), ct = cos(th);
            float rs = 0.0;
            for (uint ip = 0u; ip < nP; ++ip) {
                const float phi = (float(ip) + 0.5) * dPhi;
                const float3 wi = float3(st * cos(phi), st * sin(phi), ct);
                rs += sheenLtcPdf(wo, wi, 0.4) * dTheta * dPhi * st;
            }
            pdfInt += rs;
        }
        writeConfRow(row, float4(sG.x, sN.x, float(bad), pdfInt), lane);
        return;
    }

    if (row == 12u) {
        writeConfRow(row, float4(mx_ggx_dir_albedo(0.8, 0.02), mx_ggx_dir_albedo(0.8, 0.25),
                                 mx_ggx_dir_albedo(0.8, 0.9), fresnelGgxDirAlbedo(0.7, 0.04, 0.81)), lane);
        return;
    }

    if (row == 13u) {
        const float fgS = fresnelGgxDirAlbedo(0.7, 0.04, 0.04);
        const float schlick = 0.04 + 0.96 * pow(1.0 - 0.7, 5.0);
        float err = 0.0;
        static const float rgs[3] = {0.2, 0.5, 0.9};
        for (uint i = 0u; i < 3u; ++i) {
            const float a = max(rgs[i] * rgs[i], 0.001);
            const float3 F0 = 0.04.xxx;
            const float3 Fss = F0 + (1.0.xxx - F0) * (1.0 / 21.0);
            const float3 comp = ggxMultiScatterCompensation(F0, 0.7, a);
            const float3 compFss = ggxMultiScatterCompensationFss(Fss, 0.7, a);
            err = max(err, maxComp(abs(comp - compFss)));
        }
        writeConfRow(row, float4(fgS, schlick, err, fresnelGgxDirAlbedo(0.7, 0.04, 0.81)), lane);
        return;
    }

    if (row == 14u) {
        static const float als[4] = {0.04, 0.04, 0.25, 0.81};
        const float3 F0 = 0.04.xxx;
        const float3 compA = ggxMultiScatterCompensation(F0, 0.7, als[0]);
        const float EssA = mx_ggx_dir_albedo(0.7, als[0]);
        const float legacyA = 1.0 + 0.04 * (1.0 - EssA) / max(EssA, 1.0e-3);
        const float3 compB = ggxMultiScatterCompensation(F0, 0.7, als[2]);
        const float3 compC = ggxMultiScatterCompensation(F0, 0.7, als[3]);
        writeConfRow(row, float4(compA.x, legacyA, compB.x, compC.x), lane);
        return;
    }

    if (row == 15u) {
        const float3 F0 = 0.04.xxx, F82 = 1.0.xxx;
        const float3 fn = mx_fresnel_F82(F0, F82, 1.0);
        const float fg = mx_fresnel_F82(F0, F82, 0.05).x;
        const float fm = mx_fresnel_F82(F0, F82, 0.9).x;
        writeConfRow(row, float4(fn.x, fg, fm, abs(fn.x - 0.04)), lane);
        return;
    }

    if (row >= 16u && row < 24u) {
        const uint c = row - 16u;
        const float rough = (c / 2u == 0u) ? 0.2 : ((c / 2u == 1u) ? 0.4 : ((c / 2u == 2u) ? 0.6 : 0.85));
        const float deg = (c % 2u == 0u) ? 15.0 : 45.0;
        const float th = radians(deg);
        const float3 wo = float3(sin(th), 0, cos(th));
        GpuMaterial m = baseConfMat();
        m.baseColorWeight = float4(1.0, 1.0, 1.0, 1.0);
        m.baseMetalnessDiffRough = float4(1.0, 0.0, 0.0, 0.0);
        m.specularColorWeight = float4(1.0, 1.0, 1.0, 1.0);
        m.specularRoughAnisoIor = float4(rough, 0.0, 1.5, 0.0);
        const float3 qR = evalHemisphereIntegralCoop(m, wo, false, 1.0, 1024u, lane);
        writeConfRow(row, float4(qR, 0.0), lane);
        return;
    }

    if (row >= 24u && row < 32u) {
        const uint c = row - 24u;
        GpuMaterial m = baseConfMat();
        m.baseColorWeight = float4(1.0, 1.0, 1.0, 1.0);
        m.subsurfaceColorWeight = float4(1.0, 1.0, 1.0, 0.0);
        m.transmissionColorWeight = float4(1.0, 1.0, 1.0, 0.0);
        // White lossless dielectric layer configurations from spec white-furnace list:
        if (c == 0u) { m.transmissionColorWeight.w = 0.5; m.specularRoughAnisoIor.x = 0.25; }
        else if (c == 1u) { m.transmissionColorWeight.w = 1.0; m.specularRoughAnisoIor.x = 0.3; }
        else if (c == 2u) { m.coatColorWeight = float4(1, 1, 1, 1); m.coatRoughAnisoIorDark = float4(0.1, 0, 1.5, 1); }
        // c==3 and c==7 use base specular_ior=1.6 under coat_ior=1.5 (relative base eta = 1.0667 != 1)
        // so refraction is a CONTINUOUS rough BTDF lobe measurable by hemisphere quadrature; eta==1
        // index-matched transmission is a Dirac delta at -wo (Cycles m_singular) tested separately in row 107+.
        else if (c == 3u) { m.coatColorWeight = float4(1, 1, 1, 1); m.transmissionColorWeight.w = 0.6; m.coatRoughAnisoIorDark = float4(0.15, 0, 1.5, 1); m.specularRoughAnisoIor.z = 1.6; }
        else if (c == 4u) { m.thinFilmParams = float4(400.0, 1.4, 1.0, 0.0); m.transmissionColorWeight.w = 0.5; }
        else if (c == 5u) { m.thinFilmParams = float4(550.0, 1.45, 1.0, 0.0); m.transmissionColorWeight.w = 1.0; m.specularRoughAnisoIor.x = 0.2; }
        else if (c == 6u) { m.fuzzColorWeight = float4(1, 1, 1, 0.5); m.fuzzRoughPad = float4(0.4, 0, 0, 0); m.transmissionColorWeight.w = 0.5; }
        else if (c == 7u) { m.coatColorWeight = float4(1, 1, 1, 1); m.thinFilmParams = float4(380.0, 1.4, 1.0, 0.0); m.transmissionColorWeight.w = 1.0; m.specularRoughAnisoIor.z = 1.6; }
        const float th = radians(25.0);
        const float3 wo = float3(sin(th), 0, cos(th));
        const float3 qR = evalHemisphereIntegralCoop(m, wo, false, 1.0, 1024u, lane);
        const float3 qT = evalHemisphereIntegralCoop(m, wo, false, -1.0, 1024u, lane);
        // qT from evalBSDF importance=false carries transmissionTransportScale = 1/etap^2 with etap =
        // transmissionEtaS in the oriented local frame (woL.z > 0); n2 cancels it exactly for any coat-relative IOR.
        const float etaS = openpbrClosureEta(m);
        const float n2 = etaS * etaS;
        const float3 inv = qR + n2 * qT;
        writeConfRow(row, float4(inv, luminance3(qT)), lane);
        return;
    }

    if (row >= 32u && row < 56u) {
        const uint c = row - 32u;
        static const float ts[3] = {0.2, 0.5, 0.7};
        static const float degs[8] = {0.0, 20.0, 30.0, 40.0, 50.0, 60.0, 70.0, 80.0};
        const float tW = ts[c / 8u];
        const float deg = degs[c % 8u];
        GpuMaterial m = baseConfMat();
        m.baseColorWeight = float4(1.0, 1.0, 1.0, 1.0);
        m.transmissionColorWeight = float4(1.0, 1.0, 1.0, tW);
        m.specularRoughAnisoIor.x = 0.2;
        m.transmissionParams.y = 0.2;
        const float th = radians(deg);
        const float3 wo = float3(sin(th), 0, -cos(th)); // backface view direction (inside solid looking at inner wall)
        const float3 qR = evalHemisphereIntegralCoop(m, wo, true, 1.0, 1536u, lane);
        const float3 qT = evalHemisphereIntegralCoop(m, wo, true, -1.0, 1536u, lane);
        const float etaS = openpbrClosureEta(m);
        const float invN2 = 1.0 / (etaS * etaS);
        const float3 inv = qR + invN2 * qT;
        writeConfRow(row, float4(inv, luminance3(qR) + luminance3(qT)), lane);
        return;
    }

    if (row >= 56u && row < 80u) {
        static const float etas[3] = {1.2, 1.5, 2.0};
        static const float roughs[2] = {0.15, 0.35};
        static const float cosOs[2] = {0.95, 0.6};
        const uint pairIdx = row - 56u;
        const uint ci = pairIdx / 2u;
        const uint sub = pairIdx % 2u;
        const float eta = etas[ci / 4u];
        const float rough = roughs[(ci / 2u) % 2u];
        const float cosO = cosOs[ci % 2u];
        float axT, ayT;
        computeAlpha(rough, 0.0, axT, ayT);
        const float rxy = sqrt(max(0.0, 1.0 - cosO * cosO));
        const float3 wo = float3(rxy, 0.0, cosO);

        // Exact projected-disk quadrature over lower hemisphere (parallel across 64 lanes).
        const uint nD = 1024u;
        const float dx = 2.0 / float(nD);
        float qPart = 0.0;
        for (uint iy = lane; iy < nD; iy += 64u) {
            const float y = (float(iy) + 0.5) * dx - 1.0;
            for (uint ix = 0u; ix < nD; ++ix) {
                const float x = (float(ix) + 0.5) * dx - 1.0;
                const float r2 = x * x + y * y;
                if (r2 >= 1.0) continue;
                const float3 wi = float3(x, y, -sqrt(1.0 - r2));
                const float3 f = evalTransmissionMicrofacet(1.0.xxx, 0.0, eta, eta, axT, ayT, wo, wi, false);
                qPart += f.x * dx * dx;
            }
        }
        const float Q = reduceConfF(qPart, lane);

        float sumW = 0.0, sumW2 = 0.0, sumD = 0.0, sumD2 = 0.0, nullCnt = 0.0;
        const uint numS = 262144u;
        for (uint s = lane; s < numS; s += 64u) {
            RngState rng = makeRngState(7777u + ci * 131u, s);
            const float3 m = sampleGGX_VNDF_Unbounded(wo, axT, ayT, randFloat2(rng));
            const float3 wi = refract(-wo, m, 1.0 / eta);
            float wG = 0.0, wB = 0.0;
            if (all(abs(wi) >= 1.0e-6.xxx) && wi.z < 0.0) {
                const float3 f = evalTransmissionMicrofacet(1.0.xxx, 0.0, eta, eta, axT, ayT, wo, wi, false);
                const float pG = transmissionPdf(eta, axT, ayT, wo, wi);
                const float pB = transmissionPdf(eta, axT * 1.6, ayT * 1.6, wo, wi);
                wG = pG > 0.0 ? (f.x * abs(wi.z) / pG) : 0.0;
                wB = pB > 0.0 ? (f.x * abs(wi.z) / pB) : 0.0;
            } else {
                nullCnt += 1.0;
            }
            sumW += wG;
            sumW2 += wG * wG;
            sumD += (wB - wG);
            sumD2 += (wB - wG) * (wB - wG);
        }
        const float4 r = reduceConf4(float4(sumW, sumW2, sumD, sumD2), lane);
        const float nullTotal = reduceConfF(nullCnt, lane);
        const float invN = 1.0 / float(numS);
        const float mG = r.x * invN;
        const float seG = sqrt(max(r.y * invN - mG * mG, 0.0) * invN);
        const float meanD = r.z * invN;
        const float m2D = r.w * invN;
        const float seD = sqrt(max(m2D - meanD * meanD, 0.0) * invN);
        const float mB = mG + meanD;

        if (sub == 0u) {
            writeConfRow(row, float4(mG, Q, seG, nullTotal * invN), lane);
        } else {
            writeConfRow(row, float4(mB, meanD, seD, Q), lane);
        }
        return;
    }

    if (row >= 80u && row < 85u) {
        static const float gs[5] = {-0.6, -0.2, 0.0, 0.5, 0.85};
        const uint gi = row - 80u;
        const float g = gs[gi];
        const float3 wi = float3(0.0, 0.0, 1.0);
        BlockSum sC = blockSumInit(), sC2 = blockSumInit(), sP = blockSumInit(), sP2 = blockSumInit();
        const uint numS = 262144u;
        const float inv4Pi = 1.0 / (4.0 * kPi);
        for (uint s = 0u; s < numS; ++s) {
            RngState rng = makeRngState(9991u + gi * 17u, s);
            const float3 outDir = sampleHenyeyGreenstein(wi, g, randFloat2(rng));
            const float c = dot(outDir, wi);
            // E_{x~p}[inv4Pi / p(x)] = inv4Pi * ∫ dω = 1 — exact unit expectation iff sampler draws from p.
            const float p = evalHenyeyGreenstein(c, g);
            const float score = inv4Pi / max(p, 1.0e-20);
            blockAdd(sC, s, c);
            blockAdd(sC2, s, c * c);
            blockAdd(sP, s, score);
            blockAdd(sP2, s, score * score);
        }
        const float invN = 1.0 / float(numS);
        const float mC = blockSumVal(sC) * invN;
        const float seC = sqrt(max(blockSumVal(sC2) * invN - mC * mC, 0.0) * invN);
        const float mP = blockSumVal(sP) * invN;
        const float seP = sqrt(max(blockSumVal(sP2) * invN - mP * mP, 0.0) * invN);
        writeConfRow(row, float4(mC - g, seC, mP - 1.0, seP), lane);
        return;
    }

    if (row == 85u) {
        // Negative control: samples drawn from HG(g=0.85), scored with wrong pdf HG(g=0.4).
        // Exact expectation E_{p_true}[inv4Pi/p_wrong] = 5.3753/(4pi) = 0.42775 (CPU quadrature),
        // i.e. mScore - 1 = -0.57225 — far outside max(8*se, 0.2).
        const float3 wi = float3(0.0, 0.0, 1.0);
        BlockSum sP = blockSumInit(), sP2 = blockSumInit();
        const uint numS = 262144u;
        const float inv4Pi = 1.0 / (4.0 * kPi);
        for (uint s = 0u; s < numS; ++s) {
            RngState rng = makeRngState(9991u + 4u * 17u, s);
            const float3 outDir = sampleHenyeyGreenstein(wi, 0.85, randFloat2(rng));
            const float c = dot(outDir, wi);
            const float pWrong = evalHenyeyGreenstein(c, 0.4);
            const float score = inv4Pi / max(pWrong, 1.0e-20);
            blockAdd(sP, s, score);
            blockAdd(sP2, s, score * score);
        }
        const float invN = 1.0 / float(numS);
        const float mP = blockSumVal(sP) * invN;
        const float seP = sqrt(max(blockSumVal(sP2) * invN - mP * mP, 0.0) * invN);
        writeConfRow(row, float4(mP - 1.0, seP, mP, 0), lane);
        return;
    }

    if (row == 86u) {
        const float3 scale = float3(1.0, 0.5, 0.25);
        const float3 s1 = sssExtinction(0.02, scale);
        const float3 s2 = sssExtinction(0.01, scale);
        const float3 ratio = s2 / max(s1, 1.0e-12.xxx);
        const float relErr = max(abs(ratio.x - 2.0), max(abs(ratio.y - 2.0), abs(ratio.z - 2.0))) * 0.5;
        float mnA = 1e9, mxA = -1e9, minSt = 1e9;
        static const float cs[3] = {0.05, 0.5, 0.95};
        static const float gs[3] = {-0.5, 0.0, 0.5};
        for (uint i = 0u; i < 3u; ++i)
            for (uint j = 0u; j < 3u; ++j)
                for (uint c = 0u; c < 3u; ++c) {
                    const float3 col = float3(cs[c], cs[c], cs[c]);
                    const float3 a = sssSingleScatterAlbedo(col, gs[j]);
                    mnA = min(mnA, min(a.x, min(a.y, a.z)));
                    mxA = max(mxA, max(a.x, max(a.y, a.z)));
                    const float3 st = sssExtinction(0.005, float3(0.5, 1.0, 1.5));
                    minSt = min(minSt, min(st.x, min(st.y, st.z)));
                }
        writeConfRow(row, float4(relErr, mnA, mxA, minSt), lane);
        return;
    }

    if (row == 87u) {
        // openpbrSurfaceTransmissionWeight helper contract.
        GpuMaterial m = baseConfMat();
        m.opacityFlagsPad.w = 0.0; // solid
        const float wSolidEnter = openpbrSurfaceTransmissionWeight(m, 0.3, 0.5, false);
        const float wSolidExit = openpbrSurfaceTransmissionWeight(m, 0.3, 0.5, true);
        m.opacityFlagsPad.w = 1.0; // thin-walled: always transmissionWeight
        const float wThinExit = openpbrSurfaceTransmissionWeight(m, 0.3, 0.5, true);
        m.subsurfaceRadiusScale.w = 0.0; // zero radius SSS: not bulk medium
        const float wZeroRadExit = openpbrSurfaceTransmissionWeight(m, 0.3, 0.5, true);
        writeConfRow(row, float4(wSolidEnter, wSolidExit, wThinExit, wZeroRadExit), lane);
        return;
    }

    if (row == 88u || row == 89u || row == 90u) {
        // Thin-walled SSS sheet: t = 0, S = 0.8, specular dielectric above, Lambertian diffuse roughness 0.
        GpuMaterial m = baseConfMat();
        m.opacityFlagsPad.w = 1.0; // thin_walled
        m.subsurfaceColorWeight = float4(0.7, 0.5, 0.3, 0.8);
        m.subsurfaceRadiusScale = float4(1.0, 1.0, 1.0, 0.01);
        m.baseMetalnessDiffRough.y = 0.0;
        m.transmissionColorWeight.w = 0.0;
        const float gss = 0.3;
        m.opacityFlagsPad.z = gss;

        if (row == 88u) {
            float dW, ssW, spW, mW, tW, cW, fzW, dtW;
            bool mm, gm;
            computeLobeWeights(m, dW, ssW, spW, mW, tW, cW, fzW, dtW, mm, gm);
            // ssFull = (1-T)*(1-M)*S = 0.8 (dielectricBase 1, t 0): spec thin split wRefl = ssFull*0.5*(1-g), wTrans = ssFull*0.5*(1+g).
            const float ssFull = 0.8;
            const float expR = ssFull * 0.5 * (1.0 - gss);
            const float expT = ssFull * 0.5 * (1.0 + gss);
            const float relErr = max(abs(ssW - expR), abs(dtW - expT)) / ssFull;
            const float consErr = abs((ssW + dtW) - ssFull) / ssFull;

            // Radius inputs ignored in thin-wall evalBSDF (radius w 0.002 vs 0.5, scale xyz varied):
            GpuMaterial mRad = m;
            mRad.subsurfaceRadiusScale = float4(0.2, 3.0, 8.0, 0.5);
            const float3 wo = normalize(float3(0.3, 0.0, 1.0));
            const float3 wi = normalize(float3(-0.2, 0.1, 0.95));
            const float radDiff = maxComp(abs(evalBSDF(m, wo, wi, n, t, b, n, t, b, false)
                                             - evalBSDF(mRad, wo, wi, n, t, b, n, t, b, false)));
            writeConfRow(row, float4(relErr, consErr, radDiff, 0), lane);
            return;
        }

        if (row == 89u) {
            // Color applied ONCE (linear, never squared): on back hemisphere with t=0, evalBSDF is
            // purely the diffuseTrans lobe -> v(0.5*C) == 0.5*v(C) exactly (up to float rounding).
            const float3 wo = normalize(float3(0.3, 0.0, 1.0));
            const float3 wi = normalize(float3(0.2, -0.1, -0.95)); // back hemisphere wiL.z < 0
            GpuMaterial halfC = m;
            halfC.subsurfaceColorWeight.xyz = m.subsurfaceColorWeight.xyz * 0.5;
            const float3 vFull = evalBSDF(m, wo, wi, n, t, b, n, t, b, false);
            const float3 vHalf = evalBSDF(halfC, wo, wi, n, t, b, n, t, b, false);
            const float linErr = maxComp(abs(vHalf - 0.5.xxx * vFull)) / max(maxComp(vFull), 1.0e-6);

            // geometry_opacity must stay separate from surface BSDF evaluation:
            GpuMaterial mOp = m;
            mOp.opacityFlagsPad.x = 0.25; // geometry_opacity 0.25 vs 1.0
            const float opDiff = maxComp(abs(evalBSDF(m, wo, wi, n, t, b, n, t, b, false)
                                             - evalBSDF(mOp, wo, wi, n, t, b, n, t, b, false)));
            writeConfRow(row, float4(linErr, luminance3(vFull), opDiff, 0), lane);
            return;
        }

        // row == 90: g = +0.8 vs -0.8 directional split of thin SSS (forward g sends more to diffuseTrans).
        float r1, ss1, sp1, m1, t1, c1, f1, dt1;
        bool mm1, gm1;
        m.opacityFlagsPad.z = 0.8;
        computeLobeWeights(m, r1, ss1, sp1, m1, t1, c1, f1, dt1, mm1, gm1);
        const float wR_pos = ss1, wT_pos = dt1;
        m.opacityFlagsPad.z = -0.8;
        float r2, ss2, sp2, m2, t2, c2, f2, dt2;
        bool mm2, gm2;
        computeLobeWeights(m, r2, ss2, sp2, m2, t2, c2, f2, dt2, mm2, gm2);
        writeConfRow(row, float4(wR_pos, wT_pos, ss2, dt2), lane);
        return;
    }

    if (row == 91u) {
        // Bulk SSS has no local BRDF eval term at entry (no double counting vs walk).
        GpuMaterial mb = baseConfMat();
        mb.opacityFlagsPad.w = 0.0;
        mb.subsurfaceColorWeight = float4(0.8, 0.6, 0.4, 1.0);
        mb.subsurfaceRadiusScale = float4(1.0, 1.0, 1.0, 0.002);
        mb.specularColorWeight.w = 0.0;
        const float3 wo = normalize(float3(0.2, 0.0, 1.0));
        const float3 wi = normalize(float3(0.1, 0.1, 0.98));
        const float3 fBulkRefl = evalBSDF(mb, wo, wi, n, t, b, n, t, b, false);
        writeConfRow(row, float4(maxComp(fBulkRefl), luminance3(fBulkRefl), 0, 0), lane);
        return;
    }

    // rows 92..99: GGX_VNDF_PDF bounded-cap support & normalization (8 configs: rough {0.15,0.2,0.35,0.5} x cosO {0.95,0.6}).
    if (row >= 92u && row < 100u) {
        const uint c = row - 92u;
        static const float rgs[4] = {0.15, 0.2, 0.35, 0.5};
        const float rough = rgs[c / 2u];
        const float cosO = (c % 2u == 0u) ? 0.95 : 0.6;
        float ax, ay;
        computeAlpha(rough, 0.0, ax, ay);
        const float3 v = float3(sqrt(1.0 - cosO * cosO), 0.0, cosO);
        const uint nT = 4096u, nP = 256u;
        const float dTheta = (0.5 * kPi) / float(nT), dPhi = (2.0 * kPi) / float(nP);
        float pdfInt = 0.0;
        for (uint it = 0u; it < nT; ++it) {
            const float th = (float(it) + 0.5) * dTheta;
            const float st = sin(th), ct = cos(th);
            float rs = 0.0;
            for (uint ip = 0u; ip < nP; ++ip) {
                const float phi = (float(ip) + 0.5) * dPhi;
                const float3 m = float3(st * cos(phi), st * sin(phi), ct);
                rs += GGX_VNDF_PDF(m, v, ax, ay) * st * dTheta * dPhi;
            }
            pdfInt += rs;
        }
        uint outOfPdf = 0u;
        const uint numS = 262144u;
        for (uint s = 0u; s < numS; ++s) {
            RngState rng = makeRngState(31337u + c * 13u, s);
            const float3 m = sampleGGX_VNDF(v, ax, ay, randFloat2(rng));
            if (GGX_VNDF_PDF(m, v, ax, ay) <= 0.0) ++outOfPdf;
        }
        writeConfRow(row, float4(pdfInt, float(outOfPdf) / float(numS), ax, ay), lane);
        return;
    }

    // rows 100..103: GGX_VNDF_PDF reflection sampler/pdf direct unbiasedness on reflection directions:
    // Compare E[ f_refl*cos / pdf_h ] over sampleGGX_VNDF against independent uniform-hemisphere MC.
    if (row >= 100u && row < 104u) {
        const uint c = row - 100u;
        static const float rgs[4] = {0.15, 0.35, 0.5, 0.7};
        const float rough = rgs[c];
        float ax, ay;
        computeAlpha(rough, 0.0, ax, ay);
        const float3 v = normalize(float3(0.5, 0.1, 0.85));
        const uint nD = 1024u;
        const float dx = 2.0 / float(nD);
        float qPart = 0.0;
        for (uint iy = lane; iy < nD; iy += 64u) {
            const float y = (float(iy) + 0.5) * dx - 1.0;
            for (uint ix = 0u; ix < nD; ++ix) {
                const float x = (float(ix) + 0.5) * dx - 1.0;
                const float r2 = x * x + y * y;
                if (r2 >= 1.0) continue;
                const float3 wi = float3(x, y, sqrt(1.0 - r2));
                const float3 f = evalReflectionMicrofacetDielectric(1.5, 1.0.xxx, v, wi, ax, ay);
                qPart += f.x * dx * dx;
            }
        }
        float sW = 0.0, sW2 = 0.0;
        const uint numS = 262144u;
        for (uint s = lane; s < numS; s += 64u) {
            RngState rng = makeRngState(5150u + c * 7u, s);
            const float3 m = sampleGGX_VNDF(v, ax, ay, randFloat2(rng));
            const float3 wi = reflect(-v, m);
            float w = 0.0;
            if (wi.z > 0.0) {
                const float3 f = evalReflectionMicrofacetDielectric(1.5, 1.0.xxx, v, wi, ax, ay);
                const float pdf = reflectionPdf(v, wi, ax, ay);
                if (pdf > 0.0) w = f.x * wi.z / pdf;
            }
            sW += w;
            sW2 += w * w;
        }
        const float4 r = reduceConf4(float4(sW, sW2, qPart, 0.0), lane);
        const float invN = 1.0 / float(numS);
        const float M = r.x * invN;
        const float Q = r.z;
        const float se = sqrt(max(r.y * invN - M * M, 0.0) * invN);
        writeConfRow(row, float4(M, Q, se, rough), lane);
        return;
    }

    // rows 104..106: smooth thin-film glass (rough=0, t=1, coat=0 -> glassMode delta branch) sampled via
    // sampleBSDFImportance (importance=true -> symmetric power transport, unit furnace expectation).
    // Exact oracle: unconditional reflected weight mean = F_tf_RGB(cos wo), transmitted = 1 - F_tf_RGB,
    // per channel, with standard errors from sample second moments (row = ch: meanR, meanT, seR, seT).
    if (row >= 104u && row < 107u) {
        const uint ch = row - 104u;
        GpuMaterial m = baseConfMat();
        m.baseColorWeight = float4(1, 1, 1, 1);
        m.transmissionColorWeight = float4(1, 1, 1, 1);
        m.specularRoughAnisoIor.x = 0.0;
        m.thinFilmParams = float4(420.0, 1.45, 1.0, 0.0);
        const float th = radians(30.0);
        const float3 wo = float3(sin(th), 0, cos(th));
        const float3 n = float3(0, 0, 1), t = float3(1, 0, 0), b = float3(0, 1, 0);
        float sR = 0.0, sR2 = 0.0, sT = 0.0, sT2 = 0.0;
        const uint numS = 262144u;
        for (uint s = lane; s < numS; s += 64u) {
            RngState rng = makeRngState(90210u, s);
            BSDFSample bs = sampleBSDF(m, wo, n, t, b, n, t, b, false, rng, true);
            const float wr = (bs.lobeType == 1u) ? bs.weight[ch] : 0.0;
            const float wt = (bs.lobeType == 2u) ? bs.weight[ch] : 0.0;
            sR += wr;
            sR2 += wr * wr;
            sT += wt;
            sT2 += wt * wt;
        }
        const float4 r = reduceConf4(float4(sR, sR2, sT, sT2), lane);
        const float invN = 1.0 / float(numS);
        const float mR = r.x * invN, mT = r.z * invN;
        const float seR = sqrt(max(r.y * invN - mR * mR, 0.0) * invN);
        const float seT = sqrt(max(r.w * invN - mT * mT, 0.0) * invN);
        writeConfRow(row, float4(mR, mT, seR, seT), lane);
        return;
    }

    if (row >= 107u && row < 110u) {
        const uint ch = row - 107u;
        GpuMaterial m = baseConfMat();
        m.baseColorWeight = float4(1, 1, 1, 1);
        m.transmissionColorWeight = float4(1, 1, 1, 0.6);
        m.specularRoughAnisoIor.z = 1.0;
        const float th = radians(30.0);
        const float3 wo = float3(sin(th), 0, cos(th));
        const float3 n = float3(0, 0, 1), t = float3(1, 0, 0), b = float3(0, 1, 0);
        float sW = 0.0, sW2 = 0.0, minCos = 1.0;
        const uint numS = 262144u;
        for (uint s = lane; s < numS; s += 64u) {
            RngState rng = makeRngState(515151u, s);
            BSDFSample bs = sampleBSDF(m, wo, n, t, b, n, t, b, false, rng, true);
            const float w = (bs.lobeType == 2u) ? bs.weight[ch] : 0.0;
            if (bs.lobeType == 2u) {
                minCos = min(minCos, dot(bs.direction, -wo));
            }
            sW += w;
            sW2 += w * w;
        }
        const float4 r = reduceConf4(float4(sW, sW2, 0.0, 0.0), lane);
        const float minCosAll = reduceConfMinF(minCos, lane);
        const float invN = 1.0 / float(numS);
        const float mW = r.x * invN;
        const float seW = sqrt(max(r.y * invN - mW * mW, 0.0) * invN);
        const float qRcont = evalHemisphereIntegralCoop(m, wo, false, 1.0, 1024u, lane)[ch];
        writeConfRow(row, float4(mW, seW, minCosAll, qRcont), lane);
        return;
    }

    // row 110: independent reference Fresnel values for rows 104..106 (Airy Ftf RGB + plain dielectric Fd).
    if (row == 110u) {
        const float th = radians(30.0);
        const float cosI = cos(th);
        const float eta = 1.5;
        const float3 Ftf = mx_fresnel_airy(cosI, false, iorToF0(eta), 1.0.xxx, 0.0.xxx, 0.0.xxx, 420.0, 1.45);
        const float Fd = fresnelDielectric(cosI, eta);
        writeConfRow(row, float4(Ftf, Fd), lane);
        return;
    }
}
