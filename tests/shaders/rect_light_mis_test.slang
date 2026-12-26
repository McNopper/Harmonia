// rect_light_mis_test.slang — real-shader MIS unbiasedness oracle for analytic rect lights.
//
// Executes production `evalAnalyticLightNEEOne`, `evalAnalyticRectLightHitOne`, `sampleBSDF`,
// `evalBSDF`, `pdfBSDF`, `rectLightFrame` on GPU (one workgroup of
// 64 threads per row, groupshared tree reductions). No descriptors; push constant is one pointer.
//
// Geometry: lossless reflection-only dielectric/diffuse surface at O=(0,0,0), N=(0,0,1),
// view wo = normalize(0, 0.6, 0.8), one oblique rect light panel centered at (0, -1.8, 2.4),
// normal normalize(0.35, 0.88, -0.35), half extents 0.7 x 0.7, color (1,1,1), luminance 3.
// Unoccluded visibility (UnshadowedTracer), N == Ng and meshNormal unset so bump/terminator M == 1.
// NEE contribution formula already carries the area-to-solid-angle Jacobian `cosL * area / r^2`;
// BSDF-side light hit radiance is the panel radiance `Li = color * intensity` (constant radiance).

import common;
import math;
import bsdf;
import gpu_types;
import rng;
import path_integrator;

struct RectMisPush {
    float4* outputs;
    uint pad0;
    uint pad1;
};
[[vk::push_constant]] RectMisPush pc;

groupshared float4 gRed4[64];

float4 reduce4(float4 v, uint lane) {
    gRed4[lane] = v;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 32u; stride > 0u; stride >>= 1u) {
        if (lane < stride) gRed4[lane] += gRed4[lane + stride];
        GroupMemoryBarrierWithGroupSync();
    }
    const float4 r = gRed4[0];
    GroupMemoryBarrierWithGroupSync();
    return r;
}

struct Tracer : ITracer {
    float traceTransmittance(float3 origin, float3 direction, float tMax) { return 1.0; }
};

void writeOutputs(uint lane, uint row, float4 v) {
    if (lane == 0u) pc.outputs[row] = v;
}

float luma3(float3 c) {
    return 0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z;
}

GpuMaterial makeMat(uint c) {
    static const float roughs[4] = {0.25, 0.35, 0.30, 0.50};
    static const float bws[4] = {0.0, 0.0, 0.8, 0.3};
    const uint ci = min(c, 3u);
    GpuMaterial m = {};
    m.baseColorWeight = float4(1.0, 1.0, 1.0, bws[ci]);
    m.baseMetalnessDiffRough = float4(0.0, 0.0, 0.0, 0.0);
    m.specularColorWeight = float4(1.0, 1.0, 1.0, 1.0);
    m.specularRoughAnisoIor = float4(roughs[ci], 0.0, 1.5, 0.0);
    m.transmissionColorWeight = float4(1.0, 1.0, 1.0, 0.0);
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
    m.opacityFlagsPad = float4(1.0, 0.0, 0.0, 0.0); // opacity 1, solid (not thin-walled)
    m.textureIndices = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices2 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices3 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices4 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    m.textureIndices5 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    return m;
}

GpuLight makeLight() {
    GpuLight l = {};
    l.position = float3(0.0, -1.8, 2.4);
    l.typeF = asfloat(kLightRect);
    l.direction = float3(0.35, 0.88, -0.35);
    l.range = 0.0;
    l.color = float3(1.0, 1.0, 1.0);
    l.intensity = 3.0;
    l.halfWidth = 0.7;
    l.halfHeight = 0.7;
    l.cosInner = 0.0; // roll 0
    l.cosOuter = 0.0;
    return l;
}

SurfaceHit makeSurf(GpuMaterial mat) {
    SurfaceHit s = {};
    s.position = float3(0.0, 0.0, 0.0);
    s.shadowPos = s.position;
    s.normal = s.geoNormal = s.coatN = float3(0.0, 0.0, 1.0);
    s.T = s.coatT = float3(1.0, 0.0, 0.0);
    s.B = s.coatB = float3(0.0, 1.0, 0.0);
    s.wo = normalize(float3(0.0, 0.6, 0.8));
    s.backface = false;
    s.mat = mat;
    s.matte = false;
    return s;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    const uint row = group.x;
    if (row >= 20u) return;

    const float3 n = float3(0, 0, 1), t = float3(1, 0, 0), b = float3(0, 1, 0);

    if (row >= 16u) {
        // Oracle 1 (rows 16..19): emitted radiance of a Lambertian rect panel is independent of angle.
        // deltaChain = true -> misW = 1, so hit return value must be exactly Li = color*intensity.
        static const float uvs[8] = {0.0, 0.0, 0.6, 0.6, -0.6, 0.6, 0.6, -0.6};
        const uint k = (row - 16u) * 2u;
        GpuLight light = makeLight();
        float3 Ln, Lt, Lb;
        rectLightFrame(light, Ln, Lt, Lb);
        const float3 P = light.position + uvs[k] * light.halfWidth * Lt + uvs[k + 1u] * light.halfHeight * Lb;
        const float3 dir = normalize(P); // rayOrigin = (0,0,0)
        const float cosL = dot(-dir, normalize(light.direction));
        float hitDist = kInf;
        bool hit = false;
        const float3 val = evalAnalyticRectLightHitOne(light, float3(0, 0, 0), dir, 0.0, true, kInf, hitDist, hit);
        const float3 Li = light.color * light.intensity;
        const float3 rel = abs(val - Li) / max(Li, 1.0e-6.xxx);
        const float maxRel = max(rel.x, max(rel.y, rel.z));
        writeOutputs(lane, row, float4(maxRel, cosL, hit ? 1.0 : 0.0, luma3(val)));
        return;
    }

    const uint c = row / 4u;
    const uint kind = row % 4u;
    GpuMaterial mat = makeMat(c);
    GpuLight light = makeLight();
    SurfaceHit surf = makeSurf(mat);

    if (kind == 0u) {
        // M_nee: production NEE contribution per sample (already includes misWeight_nee and area pdf Jacobian).
        float s1 = 0.0, s2 = 0.0;
        const uint N = 262144u;
        for (uint s = lane; s < N; s += 64u) {
            RngState rng = makeRngState(31001u + c * 131u, s);
            float3 wiOut = 0.0.xxx;
            bool valid = false;
            Tracer tr;
            const float3 lc = evalAnalyticLightNEEOne(tr, surf, light, rng, wiOut, valid);
            const float v = luma3(lc);
            s1 += v;
            s2 += v * v;
        }
        const float4 r = reduce4(float4(s1, s2, 0.0, 0.0), lane);
        const float invN = 1.0 / float(N);
        const float m = r.x * invN;
        const float se = sqrt(max(r.y * invN - m * m, 0.0) * invN);
        writeOutputs(lane, row, float4(m, se, 0.0, 0.0));
        return;
    }

    if (kind == 1u || kind == 2u) {
        // M_bsdf: BSDF continuation weight from sampleBSDF times production rect-hit return value.
        // kind 1 = production deltaChain (bs.isDelta) — must satisfy MIS pairing with NEE.
        // kind 2 = negative control: force deltaChain = true on continuous bounces (wrong MIS weights).
        float s1 = 0.0, s2 = 0.0;
        const uint N = 262144u;
        for (uint s = lane; s < N; s += 64u) {
            RngState rng = makeRngState(77003u + c * 149u, s);
            BSDFSample bs = sampleBSDF(mat, surf.wo, n, t, b, n, t, b, false, rng, false);
            float3 thpt = 0.0.xxx;
            if (bs.pdf > 0.0 && maxComp(bs.weight) > 0.0 && all(isfinite(bs.weight))) {
                // Mirrors integrateSurface continuation: no outer Chiang scalar (M already in weight).
                thpt = bs.weight;
            }
            float3 rc = 0.0.xxx;
            if (maxComp(thpt) > 0.0) {
                float hitDist = kInf;
                bool hit = false;
                const bool dc = (kind == 2u) ? true : bs.isDelta;
                const float lastPdf = bs.isDelta ? 1.0e30 : bs.pdf;
                const float3 rval = evalAnalyticRectLightHitOne(
                    light, surf.position, normalize(bs.direction), lastPdf, dc, kInf, hitDist, hit);
                rc = thpt * rval;
            }
            const float v = luma3(rc);
            s1 += v;
            s2 += v * v;
        }
        const float4 r = reduce4(float4(s1, s2, 0.0, 0.0), lane);
        const float invN = 1.0 / float(N);
        const float m = r.x * invN;
        const float se = sqrt(max(r.y * invN - m * m, 0.0) * invN);
        writeOutputs(lane, row, float4(m, se, 0.0, 0.0));
        return;
    }

    // kind == 3: exact area quadrature of direct integral Q = ∫_A f(wo,wi) * Li * cos_i * (cosL/r²) dA
    // (d_omega = cosL * dA / r^2). Independent of MC estimators and MIS weights.
    float3 Ln, Lt, Lb;
    rectLightFrame(light, Ln, Lt, Lb);
    const float area = 4.0 * light.halfWidth * light.halfHeight;
    const uint nQ = 512u;
    const float dA = area / float(nQ * nQ);
    const float3 Li = light.color * light.intensity;
    float3 qSum = 0.0.xxx;
    for (uint idx = lane; idx < nQ * nQ; idx += 64u) {
        const uint iu = idx % nQ;
        const uint iv = idx / nQ;
        const float u = (float(iu) + 0.5) / float(nQ) * 2.0 * light.halfWidth - light.halfWidth;
        const float v = (float(iv) + 0.5) / float(nQ) * 2.0 * light.halfHeight - light.halfHeight;
        const float3 P = light.position + u * Lt + v * Lb;
        const float r2 = dot(P, P); // rayOrigin = O = (0,0,0)
        const float r = sqrt(r2);
        const float3 wi = P / r;
        const float cosL = max(0.0, dot(-wi, Ln));
        if (cosL <= 0.0 || wi.z <= 0.0) continue;
        const float3 f = evalBSDF(mat, surf.wo, wi, n, t, b, n, t, b, false, false);
        qSum += f * (wi.z * cosL * dA / r2) * Li;
    }
    const float3 Q = reduce4(float4(qSum, 0.0), lane).xyz;
    writeOutputs(lane, row, float4(luma3(Q), Q.x, Q.y, Q.z));
}
