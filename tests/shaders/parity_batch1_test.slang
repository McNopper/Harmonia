import common;
import math;
import bsdf;
import medium_walk;
import path_integrator;

struct MeasurePush { float4* outputs; };
[[vk::push_constant]] MeasurePush pc;

// These resources are never accessed: all corresponding counts/features are literal zero/false.
// Explicit Vulkan bindings keep the compile warning-free (a D3D `register` alone has none).
[[vk::binding(0, 0)]] StructuredBuffer<GpuEmissiveTriangle> dummyEmissive;
[[vk::binding(1, 0)]] StructuredBuffer<float> dummyEmissiveCdf;
[[vk::binding(2, 0)]] StructuredBuffer<float> dummyMarginalCdf;
[[vk::binding(3, 0)]] StructuredBuffer<float> dummyConditionalCdf;
[[vk::binding(4, 0)]] Texture2D<float4> dummyEnv;
[[vk::binding(0, 0)]] SamplerState dummySampler;
[[vk::binding(5, 0)]] StructuredBuffer<GpuLight> dummyLights;

struct NoShadowTracer : ITracer {
    float traceTransmittance(float3 origin, float3 direction, float tMax) { return 1.0; }
};

float caseQ(uint index) {
    if (index == 0u) return 0.0005;
    if (index == 1u) return 0.000999;
    if (index == 2u) return 0.001;
    if (index == 3u) return 0.001001;
    if (index == 4u) return 0.01;
    if (index == 5u) return 0.5;
    return 1.0;
}

RngState findMediumRng(float q, bool survive, out float selectedU, out bool found) {
    RngState selected = makeRngState(0u, 0u);
    selectedU = 0.0;
    found = false;
    for (uint key = 0u; key < 200000u; ++key) {
        RngState probe = makeRngState(key, 0u);
        float u = randFloat(probe);
        if ((survive && u <= q) || (!survive && u > q)) {
            selected = makeRngState(key, 0u);
            selectedU = u;
            found = true;
            break;
        }
    }
    return selected;
}

float4 mediumCase(uint index, bool survive) {
    const float q = caseQ(index);
    float selectedU;
    bool found;
    RngState rng = findMediumRng(q, survive, selectedU, found);
    float3 throughput = q.xxx;
    bool terminated = false;
    float3 outOrigin, outDir;
    mediumScatterEvent(throughput, rng, terminated, 1.0.xxx, 1.0.xxx, 0.0,
        0.0.xxx, float3(0, 0, 1), 0.0, outOrigin, outDir);
    return float4(throughput.x, terminated ? 1.0 : 0.0, selectedU, found ? q : -1.0);
}

GpuMaterial diffuseProbe() {
    GpuMaterial mat = {};
    mat.baseColorWeight = float4(0.8, 0.6, 0.4, 1);
    mat.specularColorWeight = float4(1, 1, 1, 0);
    mat.specularRoughAnisoIor = float4(0, 0, 1.5, 0);
    mat.transmissionColorWeight = float4(1, 1, 1, 0);
    mat.subsurfaceColorWeight = float4(1, 1, 1, 0);
    mat.coatColorWeight = float4(1, 1, 1, 0);
    mat.fuzzColorWeight = float4(1, 1, 1, 0);
    mat.textureIndices = mat.textureIndices2 = mat.textureIndices3 = mat.textureIndices4 = kNoTexture.xxxx;
    mat.opacityFlagsPad = float4(1, 0, 0, 0);
    return mat;
}

SurfaceHit diffuseSurface(GpuMaterial mat) {
    SurfaceHit surf = {};
    surf.position = surf.shadowPos = 0.0.xxx;
    surf.normal = surf.geoNormal = surf.coatN = float3(0, 0, 1);
    surf.T = surf.coatT = float3(1, 0, 0);
    surf.B = surf.coatB = float3(0, 1, 0);
    surf.wo = float3(0, 0, 1);
    surf.mat = mat;
    return surf;
}

float4 surfaceCase(uint index, bool survive) {
    const float targetQ = caseQ(index);
    const GpuMaterial mat = diffuseProbe();
    const SurfaceHit surf = diffuseSurface(mat);
    const float3 n = float3(0, 0, 1), t = float3(1, 0, 0), b = float3(0, 1, 0);
    bool found = false;
    float selectedU = 0.0;
    float initial = 0.0;
    uint selectedKey = 0u;
    for (uint key = 0u; key < 200000u; ++key) {
        RngState probe = makeRngState(key, 7u);
        // The opacity gate consumes no stream draw: the shared presence roll is one
        // hash-based decision per (surface point, sample) (rng.slang::presenceRoll), so the
        // mirror's draw sequence starts at the BSDF sample, exactly like integrateSurface.
        BSDFSample sampled = sampleBSDF(mat, surf.wo, n, t, b, n, t, b, false, probe);
        if (sampled.pdf <= 0.0 || maxComp(sampled.weight) <= 0.0 || !all(isfinite(sampled.weight))) continue;
        float g;
        float continuation = shadowTerminatorFactor(surf.normal, surf.geoNormal, normalize(sampled.direction), g);
        if (continuation <= 0.0) continue;
        float u = randFloat(probe); // prospective actual RR draw
        if ((survive && u <= targetQ) || (!survive && u > targetQ)) {
            found = true;
            selectedKey = key;
            selectedU = u;
            initial = targetQ / (sampled.weight.x * continuation);
            break;
        }
    }
    PathState state = {};
    state.depth = kRRMinDepth;
    state.seed = makeRngState(selectedKey, 7u);
    state.throughput = initial.xxx;
    state.captureTarget = 0xFFFFFFFFu;
    NoShadowTracer tracer;
    if (found) {
        integrateSurface(tracer, surf, 0u, dummyEmissive, dummyEmissiveCdf,
            dummyMarginalCdf, dummyConditionalCdf, 0u, 0u, false, 0.0, float4(0, 0, 0, 1),
            dummyEnv, dummySampler, dummyLights, 0u, false, state);
    }
    return float4(state.throughput.x, state.terminated ? 1.0 : 0.0, selectedU, found ? targetQ : -1.0);
}

float4 zeroMediumCase() {
    RngState rng = makeRngState(123u, 0u);
    float3 throughput = 0.0.xxx;
    bool terminated = false;
    float3 outOrigin, outDir;
    mediumScatterEvent(throughput, rng, terminated, 1.0.xxx, 1.0.xxx, 0.0,
        0.0.xxx, float3(0, 0, 1), 0.0, outOrigin, outDir);
    return float4(throughput.x, terminated ? 1.0 : 0.0, float(rng.dim), 0.0);
}

float4 zeroSurfaceCase() {
    const GpuMaterial mat = diffuseProbe();
    const SurfaceHit surf = diffuseSurface(mat);
    PathState state = {};
    state.depth = kRRMinDepth;
    state.seed = makeRngState(0u, 7u);
    state.throughput = 0.0.xxx;
    state.captureTarget = 0xFFFFFFFFu;
    NoShadowTracer tracer;
    integrateSurface(tracer, surf, 0u, dummyEmissive, dummyEmissiveCdf,
        dummyMarginalCdf, dummyConditionalCdf, 0u, 0u, false, 0.0, float4(0, 0, 0, 1),
        dummyEnv, dummySampler, dummyLights, 0u, false, state);
    return float4(state.throughput.x, state.terminated ? 1.0 : 0.0, float(state.seed.dim), 0.0);
}

static const float3 PN = float3(0, 0, 1);
static const float3 PT = float3(1, 0, 0);
static const float3 PB = float3(0, 1, 0);
static const float3 PWO60 = float3(0.8660254037844386, 0, 0.5);

GpuMaterial fixedSssProbe() {
    GpuMaterial mat = diffuseProbe();
    mat.baseColorWeight = float4(0.8, 0.8, 0.8, 1);
    mat.specularColorWeight = float4(1, 1, 1, 1);
    mat.specularRoughAnisoIor = float4(0, 0, 1.52, 0);
    mat.subsurfaceColorWeight = float4(0.3607843137254902, 0.20784313725490197, 0.3803921568627451, 1);
    mat.subsurfaceRadiusScale = float4(0.045, 0.02020999975502491, 0.023660000413656235, 0.005);
    return mat;
}

GpuMaterial authoredSmoothProbe(bool rough) {
    GpuMaterial mat = diffuseProbe();
    mat.baseColorWeight = float4(0.8, 0.8, 0.8, 1);
    mat.specularColorWeight = float4(1, 1, 1, 0.5);
    mat.specularRoughAnisoIor = float4(rough ? 0.1 : 0.0, rough ? 0.5 : 0.0, 1.52, 0);
    mat.transmissionColorWeight = float4(1, 1, 1, 0.17307999730110168);
    mat.transmissionParams = float4(0, rough ? 0.1 : 0.0, 0, 20);
    return mat;
}

GpuMaterial transmissionVolumeProbe() {
    GpuMaterial mat = diffuseProbe();
    mat.baseColorWeight = float4(0.8, 0.8, 0.8, 1);
    mat.specularColorWeight = float4(1, 1, 1, 1);
    mat.specularRoughAnisoIor = float4(0, 0, 1.52, 0);
    mat.transmissionColorWeight = float4(1, 1, 1, 1);
    mat.transmissionParams = float4(0.01, 0, 0, 20); // transmission_depth > 0: a dielectric_volume interior
    mat.transmissionScatter = float4(0.5, 0.5, 0.5, 0);
    return mat;
}

float4 pointEvalPdf(GpuMaterial mat, float3 wo, float3 wi) {
    return float4(evalBSDF(mat, wo, wi, PN, PT, PB, PN, PT, PB, false),
                  pdfBSDF(mat, wo, wi, PN, PT, PB, PN, PT, PB, false));
}

float4 pointConsistency(GpuMaterial mat, float3 wo) {
    float maxPdf = 0.0, maxWeight = 0.0;
    uint valid = 0u, delta = 0u;
    for (uint i = 0u; i < 256u; ++i) {
        RngState rng = makeRngState(7127u, i);
        BSDFSample sampled = sampleBSDF(mat, wo, PN, PT, PB, PN, PT, PB, false, rng);
        if (sampled.pdf <= 0.0 || !all(isfinite(sampled.weight))) continue;
        ++valid;
        if (sampled.isDelta) { ++delta; continue; }
        float pdf = pdfBSDF(mat, wo, sampled.direction, PN, PT, PB, PN, PT, PB, false);
        float3 value = evalBSDF(mat, wo, sampled.direction, PN, PT, PB, PN, PT, PB, false);
        maxPdf = max(maxPdf, abs(sampled.pdf - pdf) / max(pdf, 1e-6));
        maxWeight = max(maxWeight, maxComp(abs(sampled.weight - value * (abs(dot(sampled.direction, PN)) / pdf))) /
                                    max(maxComp(sampled.weight), 1e-6));
    }
    return float4(maxPdf, maxWeight, float(valid), float(delta));
}

float4 zeroRadiusDiffuseFingerprint() {
    GpuMaterial zero = fixedSssProbe();
    zero.subsurfaceRadiusScale.w = 0.0;
    GpuMaterial diffuse = zero;
    diffuse.subsurfaceColorWeight.w = 0.0;
    diffuse.baseColorWeight.xyz = zero.subsurfaceColorWeight.xyz;
    float maxEval = 0.0, maxPdf = 0.0, maxWeight = 0.0, maxDirection = 0.0;
    float3 wis[3] = { PN, normalize(float3(0.4, 0, 1)), float3(-0.8660254037844386, 0, 0.5) };
    float3 wos[3] = { PN, PN, PWO60 };
    for (uint j = 0u; j < 3u; ++j) {
        float4 a = pointEvalPdf(zero, wos[j], wis[j]);
        float4 b = pointEvalPdf(diffuse, wos[j], wis[j]);
        maxEval = max(maxEval, maxComp(abs(a.xyz - b.xyz)));
        maxPdf = max(maxPdf, abs(a.w - b.w));
    }
    for (uint i = 0u; i < 256u; ++i) {
        RngState ra = makeRngState(7127u, i), rb = makeRngState(7127u, i);
        BSDFSample a = sampleBSDF(zero, PN, PN, PT, PB, PN, PT, PB, false, ra);
        BSDFSample b = sampleBSDF(diffuse, PN, PN, PT, PB, PN, PT, PB, false, rb);
        maxWeight = max(maxWeight, maxComp(abs(a.weight - b.weight)));
        maxDirection = max(maxDirection, maxComp(abs(a.direction - b.direction)));
    }
    return float4(maxEval, maxPdf, maxWeight, maxDirection);
}

/// White-furnace walk in an analytic ball: a non-absorbing medium (single-scatter albedo 1) of
/// extinction `sigmaT` inside a SOLID sphere of radius 1.5 m, driven ONLY by the shared walk
/// functions exactly as the renderers call them (free-flight sample, scatter event, boundary
/// transmittance) and ended at the first boundary contact. Energy conservation requires the
/// per-channel mean throughput at the end to equal the entry throughput (1), however unequal the
/// per-channel extinction: each event weight is a one-sample MIS estimator whose mean is exactly
/// the channel's own collision density or survival probability. A solid sphere matters: the
/// recorded furnace rigs use the hollow shader ball, whose inner shell the walk meets as a
/// cavity wall. Returns the mean throughput at the walk's end (RGB) and the fraction of walks
/// that ended at the boundary. The step budget must exceed the diffuse exit time ~(R/mfp)^2 of
/// the densest channel with a wide margin for its tail (sigma 5 -> mfp 0.2 m -> ~60 steps on
/// average; sigma 8 still left 3.7% of the walks unfinished after 2048 steps).
float4 mediumWalkFurnace(float3 sigmaT) {
    const float radius = 1.5;
    const uint walkCount = 16384u, maxSteps = 4096u;
    float3 sum = 0.0.xxx;
    uint ended = 0u;
    for (uint w = 0u; w < walkCount; ++w) {
        float3 throughput = 1.0.xxx;
        RngState rng = makeRngState(90210u, w);
        float3 position = 0.0.xxx;
        float3 direction = sampleHenyeyGreenstein(float3(0, 0, 1), 0.0, randFloat2(rng));
        float toBoundary = radius;
        bool terminated = false;
        for (uint s = 0u; s < maxSteps && !terminated; ++s) {
            float freeDist = mediumSampleFreeFlight(sigmaT, 1.0.xxx, throughput, rng);
            if (freeDist >= toBoundary) {
                mediumBoundaryTransmittance(throughput, sigmaT, 1.0.xxx, false, toBoundary);
                ++ended;
                break;
            }
            float3 scatterOrigin, scatterDir;
            mediumScatterEvent(throughput, rng, terminated, sigmaT, 1.0.xxx, 0.0,
                               position, direction, freeDist, scatterOrigin, scatterDir);
            position = scatterOrigin;
            direction = scatterDir;
            const float b = dot(position, direction);
            toBoundary = -b + sqrt(max(b * b - (dot(position, position) - radius * radius), 0.0));
        }
        if (!terminated) { sum += throughput; }
    }
    return float4(sum / float(walkCount), float(ended) / float(walkCount));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint mode = id.x;
    if (mode >= 64u) return;
    pc.outputs[mode] = float4(0, 0, 0, 0);
    if (mode >= 50u && mode <= 53u) {
        // D-C: transmitted continuations do NOT receive the Chiang shadow-terminator
        // factor (reference LABEL_TRANSMIT branch skips it, fd544 bsdf.h:305-323);
        // non-transmit continuations keep both fTerm==0 termination and weight*fTerm.
        // wo at grazing 80 deg so tilted shading frames give refracted fTerm well below 1.
        GpuMaterial mat = diffuseProbe();
        float3 wo = normalize(float3(0.984807753, 0.0, 0.173648178));
        if (mode == 50u || mode == 53u) {
            mat.baseColorWeight = float4(0.8, 0.8, 0.8, 0.0); // base_weight 0
            mat.specularColorWeight = float4(1, 1, 1, 1);
            mat.transmissionColorWeight = float4(1, 1, 1, 1);
            mat.specularRoughAnisoIor = float4(mode == 53u ? 0.15 : 0.0, 0.0, 1.5, 0);
        } else {
            mat.baseMetalnessDiffRough = float4(1.0, 0.0, 0.0, 0.0); // metal
            mat.specularColorWeight = float4(1, 1, 1, 1);
            mat.specularRoughAnisoIor = float4(0.25, 0.0, 1.5, 0);
            mat.transmissionColorWeight = float4(1, 1, 1, 0.0);
        }
        SurfaceHit surf = {};
        surf.position = surf.shadowPos = 0.0.xxx;
        surf.geoNormal = float3(0, 0, 1);
        surf.wo = wo;
        surf.mat = mat;
        surf.backface = false;

        bool found = false;
        uint foundKey = 0u;
        float fTermChosen = 0.0;
        float3 expected = 0.0.xxx;
        SurfaceHit chosen = surf;
        for (uint deg = 5u; deg <= 80u && !found; deg += 5u) {
            for (uint yi = 0u; yi < 12u && !found; ++yi) {
                float phi = float(deg) * 0.0174532925;
                float yaw = float(yi * 30u) * 0.0174532925;
                float3 ns = float3(sin(phi) * cos(yaw), sin(phi) * sin(yaw), cos(phi));
                if (dot(ns, wo) <= 0.2) continue;
                float3 t = normalize(float3(-ns.y, ns.x, 0.0));
                float3 b = cross(ns, t);
                for (uint key = 0u; key < 128u; ++key) {
                    RngState probe = makeRngState(key, 7u);
                    BSDFSample s = sampleBSDF(mat, wo, ns, t, b, ns, t, b, false, probe);
                    if (s.weight.x <= 1.0e-3 || !all(isfinite(s.weight))) continue;
                    float g = 1.0;
                    float fTerm = shadowTerminatorFactor(ns, float3(0, 0, 1), normalize(s.direction), g);
                    bool okSample = false;
                    bool okBand = false;
                    if (mode == 50u) { okSample = s.lobeType == 2u && s.isDelta; okBand = fTerm > 0.2 && fTerm < 0.85; }
                    else if (mode == 53u) { okSample = s.lobeType == 2u && !s.isDelta; okBand = fTerm > 0.2 && fTerm < 0.85; }
                    else if (mode == 51u) { okSample = s.lobeType != 2u && !s.isDelta; okBand = fTerm == 0.0; }
                    else { okSample = s.lobeType != 2u && !s.isDelta; okBand = fTerm > 0.1 && fTerm < 0.8; }
                    if (!okSample || !okBand) continue;
                    found = true;
                    foundKey = key;
                    fTermChosen = fTerm;
                    expected = mode == 51u ? 1.0.xxx
                        : (mode == 52u ? s.weight * fTerm : s.weight);
                    chosen.normal = chosen.coatN = ns;
                    chosen.T = chosen.coatT = t;
                    chosen.B = chosen.coatB = b;
                    break;
                }
            }
        }

        PathState state = {};
        state.depth = 0u;
        state.disableRR = 1u;
        state.seed = makeRngState(foundKey, 7u);
        state.throughput = 1.0.xxx;
        state.captureTarget = 0xFFFFFFFFu;
        NoShadowTracer tracer;
        integrateSurface(tracer, chosen, 0u, dummyEmissive, dummyEmissiveCdf,
            dummyMarginalCdf, dummyConditionalCdf, 0u, 0u, false, 0.0, float4(0, 0, 0, 1),
            dummyEnv, dummySampler, dummyLights, 0u, false, state);
        bool expectedTerm = (mode == 51u);
        bool ok = found && (state.terminated == expectedTerm) &&
                  (mode == 51u || (!state.passedThrough && state.throughput.x > 1.0e-3));
        pc.outputs[mode] = float4(state.throughput.x, expected.x, fTermChosen, ok ? 1.0 : 0.0);
        return;
    }
    if (mode == 45u || mode == 46u) {
        // Medium classification carried WITH the walk (BSDFSample.mediumBulkSss). The
        // renderers' exit gate reads it instead of re-deriving bulk SSS from the untextured
        // material at the exit, so it must be an exact function of the lobe that entered.
        GpuMaterial mat = mode == 45u ? fixedSssProbe() : transmissionVolumeProbe();
        uint entries = 0u, flagged = 0u, orphan = 0u;
        for (uint i = 0u; i < 256u; ++i) {
            RngState rng = makeRngState(7127u, i);
            BSDFSample sampled = sampleBSDF(mat, PN, PN, PT, PB, PN, PT, PB, false, rng);
            if (sampled.entersMedium) ++entries;
            if (sampled.mediumBulkSss) { ++flagged; if (!sampled.entersMedium) ++orphan; }
        }
        pc.outputs[mode] = float4(float(entries), float(flagged), float(orphan), 0);
        return;
    }
    if (mode == 47u) { pc.outputs[mode] = mediumWalkFurnace(float3(1, 2, 4)); return; }
    if (mode == 48u) { pc.outputs[mode] = mediumWalkFurnace(float3(4, 4, 4)); return; }
    if (mode == 49u) { pc.outputs[mode] = mediumWalkFurnace(float3(2, 3, 5)); return; }
    if (mode == 30u) { pc.outputs[mode] = zeroMediumCase(); return; }
    if (mode == 31u) { pc.outputs[mode] = zeroSurfaceCase(); return; }
    if (mode >= 32u) {
        if (mode >= 32u && mode <= 37u) {
            GpuMaterial zero = fixedSssProbe();
            if (mode == 32u || mode == 33u || mode == 34u || mode == 37u) {
                zero.subsurfaceRadiusScale.w = 0.0;
                // Isolate the zero-radius SSS fallback from the smooth specular lobe.
                // That lobe is correctly a discrete Fresnel event (SmoothSingular owns it);
                // disabling it here keeps the continuity/delta assertions about the SSS path.
                zero.specularColorWeight.w = 0.0;
            }
            if (mode == 32u) {
                uint valid = 0u, entries = 0u, delta = 0u, nonfinite = 0u;
                for (uint i = 0u; i < 256u; ++i) {
                    RngState rng = makeRngState(7127u, i);
                    BSDFSample sampled = sampleBSDF(zero, PN, PN, PT, PB, PN, PT, PB, false, rng);
                    if (sampled.pdf > 0.0) ++valid;
                    if (sampled.entersMedium) ++entries;
                    if (sampled.isDelta) ++delta;
                    if (!all(isfinite(sampled.weight))) ++nonfinite;
                }
                pc.outputs[mode] = float4(float(valid), float(entries), float(delta), float(nonfinite));
            } else if (mode == 33u) pc.outputs[mode] = zeroRadiusDiffuseFingerprint();
            else if (mode == 34u) pc.outputs[mode] = pointEvalPdf(zero, PN, PN);
            else if (mode == 35u) {
                pc.outputs[mode] = float4(-1, -1, -1, -1);
                for (uint i = 0u; i < 256u; ++i) {
                    RngState rng = makeRngState(991u, i);
                    BSDFSample sampled = sampleBSDF(zero, PN, PN, PT, PB, PN, PT, PB, false, rng);
                    if (sampled.entersMedium) {
                        pc.outputs[mode] = float4(sampled.weight, sampled.direction.z);
                        break;
                    }
                }
            } else if (mode == 36u) {
                zero.subsurfaceColorWeight.w = 0.0;
                uint entries = 0u;
                for (uint i = 0u; i < 256u; ++i) {
                    RngState rng = makeRngState(1771u, i);
                    BSDFSample sampled = sampleBSDF(zero, PN, PN, PT, PB, PN, PT, PB, false, rng);
                    if (sampled.entersMedium) ++entries;
                }
                float d,s,r,m,t,c,f,dt; bool mirror,glass;
                computeLobeWeights(zero,d,s,r,m,t,c,f,dt,mirror,glass);
                pc.outputs[mode] = float4(s, float(entries), d, r);
            } else if (mode == 37u) pc.outputs[mode] = pointConsistency(zero, PN);
        } else if (mode >= 40u && mode <= 44u) {
            GpuMaterial smooth = authoredSmoothProbe(false);
            if (mode == 40u || mode == 41u) {
                uint front = 0u, frontDelta = 0u, backDelta = 0u, valid = 0u;
                float minWeight = 1.0e30, maxWeight = 0.0, sumWeight = 0.0;
                for (uint i = 0u; i < 256u; ++i) {
                    RngState rng = makeRngState(7127u, i);
                    BSDFSample sampled = sampleBSDF(smooth, PN, PN, PT, PB, PN, PT, PB, false, rng);
                    if (sampled.pdf > 0.0) ++valid;
                    if (sampled.direction.z > 0.0 && sampled.lobeAlpha < 0.5) {
                        ++front;
                        if (sampled.isDelta) ++frontDelta;
                        minWeight = min(minWeight, sampled.weight.x);
                        maxWeight = max(maxWeight, sampled.weight.x);
                        sumWeight += sampled.weight.x;
                    }
                    if (sampled.direction.z < 0.0 && sampled.isDelta) ++backDelta;
                }
                if (mode == 40u) pc.outputs[mode] = float4(float(front), float(frontDelta), float(backDelta), float(valid));
                else pc.outputs[mode] = float4(minWeight, maxWeight, sumWeight / max(front, 1u), float(front));
            } else {
                GpuMaterial control = authoredSmoothProbe(mode == 42u);
                if (mode == 43u) control.transmissionColorWeight.w = 0.0;
                if (mode == 44u) control.specularColorWeight.w = 0.0;
                pc.outputs[mode] = pointConsistency(control, PN);
            }
        }
        return;
    }
    if (mode == 13u || mode == 29u) {
        pc.outputs[mode] = float4(0, 0, 0, -2); // q=1 cannot terminate: u is always <1
        return;
    }
    if (mode < 16u) {
        uint index = mode >> 1u;
        bool survive = (mode & 1u) == 0u;
        pc.outputs[mode] = mediumCase(index, survive);
        return;
    }
    uint local = mode - 16u;
    uint index = local >> 1u;
    bool survive = (local & 1u) == 0u;
    pc.outputs[mode] = surfaceCase(index, survive);
}
