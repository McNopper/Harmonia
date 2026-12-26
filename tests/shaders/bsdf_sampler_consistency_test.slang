// bsdf_sampler_consistency_test.slang — real-shader BSDF estimator consistency oracle.
//
// For a pure continuous OpenPBR BSDF (no delta lobes, no medium entry), Monte Carlo importance
// sampling of sampleBSDF with resolveContinuousSample's f*cos/pdf estimator MUST satisfy:
//   1. integral over the unit sphere of pdfBSDF dω == 1
//   2. E[sampleBSDF.weight] == integral over the unit sphere of evalBSDF * |cos(Ns, wi)| dω
// on EACH hemisphere separately (local reflection wiL.z > 0 and transmission wiL.z < 0), and
// therefore also on their sum (null/rejected samples contribute exactly 0 in integrateSurface,
// path_integrator.slang:956-960, and are accumulated here as 0 to match the integrator verbatim).
//
// Materials (all isotropic, no maps, IOR 1.5, coat/fuzz 0, solid thin_walled=false):
//   mat 0: trans_only jellyToy slice (base 1, t=0.3, sss=0, rough=0.2)
//   mat 1: orig jellyToy (base 1, sss=1, t=0.3, subsurface_color=(0.12339,0.03428,0.413),
//          subsurface_radius=0.2 cm = 0.002 m, rscale=(1,1,1), rough=0.2)
//   mat 2: pure rough glass (base 1, t=1, sss=0, rough=0.2)
//   mat 3: opaque glossy-diffuse (base 0.8, t=0, sss=0, rough=0.2)
//   mat 4: bulk SSS only (sss=1, t=0, same purple color/radius, rough=0.2)
//
// For each mat (0..4), angle deg in {0, 30, 50, 70}, exiting in {false, true}:
//   caseId = ((mat * 4) + angleIdx) * 2 + (exiting ? 1 : 0)   (0..39)
// 6 output float4 rows per case (240 rows total):
//   0: (qRefl.rgb, pdfReflIntegral)
//   1: (qTrans.rgb, pdfTransIntegral)
//   2: (mcRefl.rgb, maxChannelSeRefl)
//   3: (mcTrans.rgb, maxChannelSeTrans)
//   4: (mcAll.rgb, nullFraction)   [mcAll includes medium-entry sample weights verbatim]
//   5: (meanMediumEntryWeight.rgb, mediumEntryFraction)  [samples with entersMedium == true]
//   6: (transRefractNonMediumFraction, transRefractTotalFraction, entersMediumFractionAll, 0)
//      transRefract = non-null samples with lobeType == 2 and direction in transmitted hemisphere.

import common;
import math;
import bsdf;
import gpu_types;
import rng;

struct ProbePush { float4* outputs; };
[[vk::push_constant]] ProbePush pc;

static const uint kNt = 1024u; // uniform polar angle theta in [0, pi]: resolves polar refraction lobes
static const uint kNp = 256u;
static const uint kNumSamples = 131072u; // 256 blocks of 512

struct VecBlockSum {
    float3 v[256];
};

VecBlockSum vecBlockSum() {
    VecBlockSum b;
    for (uint i = 0u; i < 256u; ++i) {
        b.v[i] = 0.0.xxx;
    }
    return b;
}

void addVec(inout VecBlockSum b, uint index, float3 x) {
    b.v[(index >> 9u) & 255u] += x;
}

float3 sumVec(VecBlockSum b) {
    float3 t = 0.0.xxx;
    for (uint i = 0u; i < 256u; ++i) {
        t += b.v[i];
    }
    return t;
}

struct ScalarBlockSum {
    float v[256];
};

ScalarBlockSum scalarBlockSum() {
    ScalarBlockSum b;
    for (uint i = 0u; i < 256u; ++i) {
        b.v[i] = 0.0;
    }
    return b;
}

void addScalar(inout ScalarBlockSum b, uint index, float x) {
    b.v[(index >> 9u) & 255u] += x;
}

float sumScalar(ScalarBlockSum b) {
    float t = 0.0;
    for (uint i = 0u; i < 256u; ++i) {
        t += b.v[i];
    }
    return t;
}

GpuMaterial makeProbeMaterial(uint matIdx) {
    GpuMaterial m = {};
    m.baseColorWeight = float4(1.0, 1.0, 1.0, 1.0);
    m.baseMetalnessDiffRough = float4(0.0, 0.0, 0.0, 0.0);
    m.specularColorWeight = float4(1.0, 1.0, 1.0, 1.0);
    m.specularRoughAnisoIor = float4(0.2, 0.0, 1.5, 0.0);
    m.transmissionColorWeight = float4(1.0, 1.0, 1.0, 0.0);
    m.transmissionParams = float4(0.0, 0.2, 0.0, 20.0);
    m.transmissionScatter = float4(0.0, 0.0, 0.0, 0.0);
    m.subsurfaceColorWeight = float4(0.12339, 0.03428, 0.413, 0.0);
    m.subsurfaceRadiusScale = float4(1.0, 1.0, 1.0, 0.002);
    m.thinFilmParams = float4(0.0, 1.4, 0.0, 0.0);
    m.coatColorWeight = float4(1.0, 1.0, 1.0, 0.0);
    m.coatRoughAnisoIorDark = float4(0.0, 0.0, 1.5, 0.0);
    m.fuzzColorWeight = float4(1.0, 1.0, 1.0, 0.0);
    m.fuzzRoughPad = float4(0.5, 0.0, 0.0, 0.0);
    m.emissionColorLum = float4(0.0, 0.0, 0.0, 0.0);
    m.opacityFlagsPad = float4(1.0, 0.0, 0.0, 0.0);

    if (matIdx == 0u) {
        m.transmissionColorWeight.w = 0.3;
    } else if (matIdx == 1u) {
        m.subsurfaceColorWeight.w = 1.0;
        m.transmissionColorWeight.w = 0.3;
    } else if (matIdx == 2u) {
        m.transmissionColorWeight.w = 1.0;
    } else if (matIdx == 3u) {
        m.baseColorWeight = float4(0.8, 0.8, 0.8, 1.0);
    } else if (matIdx == 4u) {
        m.subsurfaceColorWeight.w = 1.0;
    }

    m.textureIndices = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices2 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices3 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices4 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices5 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    return m;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    const uint caseId = id.x;
    if (caseId >= 40u) {
        return;
    }
    const uint matIdx = caseId / 8u;
    const uint rem = caseId % 8u;
    const uint angleIdx = rem / 2u;
    const bool exiting = (rem % 2u) == 1u;
    const float angleDeg = angleIdx == 0u ? 0.0 : (angleIdx == 1u ? 30.0 : (angleIdx == 2u ? 50.0 : 70.0));

    const GpuMaterial mat = makeProbeMaterial(matIdx);
    const float3 n = float3(0.0, 0.0, 1.0);
    const float3 t = float3(1.0, 0.0, 0.0);
    const float3 b = float3(0.0, 1.0, 0.0);
    const float th = radians(angleDeg);
    const float3 wo = exiting ? float3(sin(th), 0.0, -cos(th)) : float3(sin(th), 0.0, cos(th));

    float3 Ns, Ts, Bs;
    orientFrame(wo, n, t, b, Ns, Ts, Bs);

    // Deterministic quadrature over full sphere: theta uniform in [0, pi] (d_omega = sin(theta) d_theta d_phi),
    // local z = cos(theta) wrt Ns. Uniform theta keeps dz-like pole compression from under-resolving narrow
    // refraction lobes near theta = 0 (width in z is O(alpha^2) vs O(alpha) in theta).
    const float dtheta = kPi / float(kNt);
    const float dphi = (2.0 * kPi) / float(kNp);

    float3 qRefl = 0.0.xxx;
    float3 qTrans = 0.0.xxx;
    float pdfRefl = 0.0;
    float pdfTrans = 0.0;

    for (uint it = 0u; it < kNt; ++it) {
        const float theta = (float(it) + 0.5) * dtheta;
        const float z = cos(theta);
        const float r = sin(theta);
        const float dOmega = r * dtheta * dphi;
        float3 rowQRefl = 0.0.xxx;
        float3 rowQTrans = 0.0.xxx;
        float rowPRefl = 0.0;
        float rowPTrans = 0.0;
        for (uint ip = 0u; ip < kNp; ++ip) {
            const float phi = (float(ip) + 0.5) * dphi;
            const float3 localWi = float3(r * cos(phi), r * sin(phi), z);
            const float3 wi = toWorld(localWi, Ts, Bs, Ns);
            const float p = pdfBSDF(mat, wo, wi, n, t, b, n, t, b, exiting);
            const float3 f = evalBSDF(mat, wo, wi, n, t, b, n, t, b, exiting, false);
            if (z > 0.0) {
                rowQRefl += f * z * dOmega;
                rowPRefl += p * dOmega;
            } else {
                rowQTrans += f * (-z) * dOmega;
                rowPTrans += p * dOmega;
            }
        }
        qRefl += rowQRefl;
        qTrans += rowQTrans;
        pdfRefl += rowPRefl;
        pdfTrans += rowPTrans;
    }

    VecBlockSum mcReflW = vecBlockSum();
    VecBlockSum mcReflW2 = vecBlockSum();
    VecBlockSum mcTransW = vecBlockSum();
    VecBlockSum mcTransW2 = vecBlockSum();
    VecBlockSum mcMedW = vecBlockSum();
    ScalarBlockSum nNull = scalarBlockSum();
    ScalarBlockSum nMed = scalarBlockSum();
    ScalarBlockSum nTransRefract = scalarBlockSum();
    ScalarBlockSum nTransRefractNonMed = scalarBlockSum();

    const uint seedA = 12345u + matIdx * 977u + caseId * 131u;
    for (uint s = 0u; s < kNumSamples; ++s) {
        RngState rng = makeRngState(seedA, s);
        const BSDFSample smp = sampleBSDF(mat, wo, n, t, b, n, t, b, exiting, rng, false);
        const bool isNull = (smp.pdf <= 0.0) ||
                            (max(smp.weight.x, max(smp.weight.y, smp.weight.z)) <= 0.0) ||
                            (!all(isfinite(smp.weight)));
        const float3 w = isNull ? 0.0.xxx : smp.weight;
        const float dirZ = dot(smp.direction, Ns);
        if (dirZ > 0.0) {
            addVec(mcReflW, s, w);
            addVec(mcReflW2, s, w * w);
        } else {
            addVec(mcTransW, s, w);
            addVec(mcTransW2, s, w * w);
        }
        if (smp.entersMedium) {
            addVec(mcMedW, s, w);
            addScalar(nMed, s, 1.0);
        }
        if (isNull) {
            addScalar(nNull, s, 1.0);
        }
        if (!isNull && smp.lobeType == 2u && dirZ < 0.0) {
            addScalar(nTransRefract, s, 1.0);
            if (!smp.entersMedium) {
                addScalar(nTransRefractNonMed, s, 1.0);
            }
        }
    }

    const float invN = 1.0 / float(kNumSamples);
    const float3 meanRefl = sumVec(mcReflW) * invN;
    const float3 m2Refl = sumVec(mcReflW2) * invN;
    const float3 seRefl3 = sqrt(max(m2Refl - meanRefl * meanRefl, 0.0.xxx) * invN);
    const float3 meanTrans = sumVec(mcTransW) * invN;
    const float3 m2Trans = sumVec(mcTransW2) * invN;
    const float3 seTrans3 = sqrt(max(m2Trans - meanTrans * meanTrans, 0.0.xxx) * invN);
    const float3 meanMed = sumVec(mcMedW) * invN;
    const float medFrac = sumScalar(nMed) * invN;
    const float nullFrac = sumScalar(nNull) * invN;
    const float3 meanAll = meanRefl + meanTrans;

    const uint outBase = caseId * 7u;
    pc.outputs[outBase + 0u] = float4(qRefl, pdfRefl);
    pc.outputs[outBase + 1u] = float4(qTrans, pdfTrans);
    pc.outputs[outBase + 2u] = float4(meanRefl, max(seRefl3.x, max(seRefl3.y, seRefl3.z)));
    pc.outputs[outBase + 3u] = float4(meanTrans, max(seTrans3.x, max(seTrans3.y, seTrans3.z)));
    pc.outputs[outBase + 4u] = float4(meanAll, nullFrac);
    pc.outputs[outBase + 5u] = float4(meanMed, medFrac);
    pc.outputs[outBase + 6u] = float4(sumScalar(nTransRefractNonMed) * invN,
                                      sumScalar(nTransRefract) * invN, medFrac, 0.0);
}
