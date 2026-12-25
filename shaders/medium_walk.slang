// medium_walk.slang — shared volumetric (bulk subsurface / transmission) random-walk math.
//
// Single source of truth for the chromatic hero-wavelength free-flight estimator used by BOTH
// renderers' medium walks. The two walk CONTROL FLOWS are irreducibly different, so they cannot
// share one loop:
//   • Hyperion — RT-pipeline event-driven: raygen sets the free-flight TMax, a MISS is a
//     scattering event (miss.slang), a HIT is a medium-boundary crossing (closesthit.slang's
//     shadeMediumBoundary). It must stay on TraceRay because procedural spheres (intersection
//     shader) can bound a medium, and RayQuery cannot intersect them.
//   • Theia    — self-contained compute loop (runMediumWalk in gi.comp.slang) using RayQuery.
//
// So this module exposes the per-EVENT math (free-flight sampling, scatter update, boundary
// transmittance, Fresnel exit/TIR); each renderer drives its own loop and calls these. The
// estimator math can therefore never drift again — this is the one place it lives.
//
// Pure absorbers (single-scatter albedo Λ = 0) take the exact deterministic Beer-Lambert branch
// (ratio-tracking degenerate case, zero walk variance); scattering media use the chromatic
// hero-wavelength free-flight estimator (σ_t-importance channel selection — unbiased for any
// chProb, this one minimizes variance). Offsets use kMediumEpsilon (the correct medium scale,
// much smaller than kRayEpsilon: dense media have free-flight distances below kRayEpsilon).
//
// Dielectric-sidedness contract (C7): the boundary helper takes the RAW outward-winding
// geometric normal; the caller must NOT pre-flip it. geometry_thin_walled never reaches the
// walk (no bulk interior), so it is not handled here.
//
// Refs: Novák et al. 2018, "Monte Carlo Methods for Physically-Based Volume Rendering"
//        (free-flight / null-collision / ratio-tracking estimators).
//       Kutz et al. 2017, "Spectral and Decomposition Tracking" (spectral / channel importance).
//       Burley 2015, "Extending the Disney BRDF to a BSDF with Integrated Subsurface Scattering"
//        (decoupling the walk budget from the surface bounce budget).

import common;       // kMediumEpsilon, kInf
import math;         // fresnelDielectric, randFloat, randFloat2, maxComp
import bsdf_shared;  // sampleHenyeyGreenstein
__exported import medium_state;

/// Hero-wavelength channel-selection probabilities. Unbiased for ANY positive chProb; this
/// choice follows Cycles (kernel/closure/volume.h, volume_sample_channel_pdf): weight each
/// channel by |throughput * albedo| - the channel that dominates the answer is sampled most,
/// which collapses the chromatic free-flight weight variance. Measured on the chromatic dense
/// white furnace (sigma_t = (100,200,400), ~21 events, 200k walks): per-channel std of the
/// walk weight 60/2/3 with the previous sigma_t-proportional choice vs 1.3/1.2/1.3 with this
/// one (means 0.995-1.005, i.e. unbiased). Falls back to uniform when no channel carries
/// weight (Cycles' degenerate case), so the density stays positive wherever the integrand is.
///
/// A uniform floor (kChannelProbFloor) keeps every channel's sampling mass. Without it a
/// channel whose throughput decayed (chromatic albedo) loses its density and the
/// censored-boundary factor T_c/sum(p*T) explodes for it at deep boundary hits - measured on
/// the hotglue probe: correct bulk (median 0.93 vs Cycles) but red max 5.6e10 from 0.08% of
/// pixels. The floor bounds one boundary event's factor by ~1/floor (23x after
/// renormalization) and cuts the worst spikes to 9.4e4; its cost is a mild bulk shift
/// (hotglue 0.932 -> 0.916, white furnace 0.997 -> 0.905 - the MC scatter-chain p50 drops
/// 0.326 -> 0.289). The remaining deep-boundary tail is what the Dwivedi guidance removes
/// (its walks exit early and never penetrate deep); see tail_policies.py for the measurements.
static const float kChannelProbFloor = 0.05;

float3 mediumChannelProbs(float3 sigmaT, float3 mediumAlbedo, float3 throughput)
{
    float3 w = abs(throughput * mediumAlbedo);
    float s = w.x + w.y + w.z;
    float3 p = s > 0.0 ? w / s : float3(1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0);
    p = max(p, float3(kChannelProbFloor, kChannelProbFloor, kChannelProbFloor));
    return p / (p.x + p.y + p.z);
}

/// True for a pure absorber (single-scatter albedo Λ == 0): no collision events exist, so
/// extinction is entirely absorption and the exact Beer-Lambert transmittance applies at the
/// boundary (no free-flight sampling, no binary kill/survive variance).
bool mediumIsPureAbsorber(float3 mediumAlbedo)
{
    return maxComp(mediumAlbedo) == 0.0;
}

/// True when a walk ray that reached its medium's boundary is at the object's EXTERIOR: the RAW
/// outward-winding geometric normal points along the ray. A normal AGAINST the ray is an interior
/// cavity wall of the same object (the walk in a shell reaching its inner shell): beyond it lies a
/// cavity, which the dielectric sidedness contract cannot describe as "outside the medium" (a back
/// face means "inside a solid"), so the walk reflects there instead of exiting. Energy stays
/// conserved for hollow objects; only objects with interior cavities differ from the reference
/// renderer, which exits into the cavity and re-enters through its wall.
bool mediumAtExterior(float3 rayDir, float3 rawOutwardNormal)
{
    return dot(normalize(rayDir), rawOutwardNormal) >= 0.0;
}

/// Resolve a texture-mapped material's bulk medium for the runtime source-containment probe.
/// This is not a nested-transport license: the caller rejects more than one active source medium.
bool mediumParametersForMaterial(GpuMaterial mat, out bool hasMedium, out bool supported,
    out MediumState state)
{
    state = emptyMediumState();
    hasMedium = false;
    supported = true;
    float diffuseWeight, subsurfaceWeight, specularWeight, metalWeight, transmissionWeight;
    float coatWeight, fuzzWeight, diffuseTransWeight;
    bool mirrorMode, glassMode;
    computeLobeWeights(mat, diffuseWeight, subsurfaceWeight, specularWeight, metalWeight,
        transmissionWeight, coatWeight, fuzzWeight, diffuseTransWeight, mirrorMode, glassMode);
    bool thinWalled = mat.opacityFlagsPad.w > 0.5;
    bool bulkSss = !thinWalled && subsurfaceWeight > 0.0;
    bool transmissionVolume = !thinWalled && transmissionWeight > 0.0 && mat.transmissionParams.x > 1.0e-4;
    hasMedium = bulkSss || transmissionVolume;
    if (!hasMedium) return true;
    if (bulkSss && transmissionVolume) {
        supported = false;
        return false;
    }
    if (bulkSss) {
        float radius = max(mat.subsurfaceRadiusScale.w, 1.0e-4);
        state.sigmaT = sssExtinction(radius, saturate3(mat.subsurfaceRadiusScale.xyz));
        state.g = clamp(mat.opacityFlagsPad.z, -0.95, 0.95);
        state.albedo = sssSingleScatterAlbedo(mat.subsurfaceColorWeight.xyz, state.g);
    } else {
        if (mat.transmissionParams.z > 0.0) {
            supported = false;
            return false;
        }
        transmissionVolumeCoeffs(mat.transmissionColorWeight.xyz, mat.transmissionScatter.xyz,
            mat.transmissionParams.x, state.sigmaT, state.albedo);
        state.g = clamp(mat.transmissionScatter.w, -0.95, 0.95);
    }
    // The medium's interface IOR is the closure's refraction IOR (openpbrClosureEta - the same value
    // the BSDF refraction bends by at entry, so entry/exit interfaces are consistent): the reference
    // hands `specular.ior` to its transmission closure (fd544 svm/closure.h:630/637).
    state.eta = openpbrClosureEta(mat);
    supported = all(isfinite(state.sigmaT)) && all(isfinite(state.albedo)) && isfinite(state.g) &&
        isfinite(state.eta) && state.eta > 0.0;
    return supported;
}

/// Sample a free-flight distance along the hero channel (channel-importance selection). Returns
/// kInf for a pure absorber (the ray runs straight to the boundary). Consumes RNG draws only for a
/// scattering medium. `mediumFreeDist`/ray TMax is set to the returned value by the caller.
/// `throughput` is the PRE-segment path throughput: the selection density must match the one the
/// event weights divide by, so all four users pass the same snapshot.
float mediumSampleFreeFlight(float3 sigmaT, float3 mediumAlbedo, float3 throughput, inout RngState seed)
{
    if (mediumIsPureAbsorber(mediumAlbedo)) {
        return kInf;
    }
    float3 chProb   = mediumChannelProbs(sigmaT, mediumAlbedo, throughput);
    float3 st       = max(sigmaT, 1.0e-6.xxx);
    float  chSel    = randFloat(seed);
    float  sigmaHero = chSel < chProb.x ? st.x : (chSel < chProb.x + chProb.y ? st.y : st.z);
    float  u        = randFloat(seed);
    return -log(max(1.0 - u, 1.0e-6)) / max(sigmaHero, 1.0e-6);
}

/// In-medium scattering event (ray reached the sampled free-flight distance without a boundary):
/// throughput *= σ_s·T / pdf_coll  (σ_s = albedo·σ_t, T = exp(-σ_t·t), pdf_coll = Σ_c chProb_c·σ_t_c·T_c),
/// then Russian roulette on the walk throughput (the walk does not consume the surface bounce
/// budget), then a new direction via Henyey-Greenstein. The new origin is offset along the new
/// direction by kMediumEpsilon. On RR kill, `terminated` is set and the out values are unused.
/// Chromatic free-flight weight with the collision location's density divided out, but WITHOUT
/// extinction or scattering albedo. This is the directional photon-record weight: the collision
/// density already selects the event location, and the camera's collision supplies sigma_s once.
float3 mediumFreeFlightWeight(float3 sigmaT, float3 mediumAlbedo, float3 throughput, float freeDist)
{
    float3 st      = max(sigmaT, 1.0e-6.xxx);
    float3 chProb  = mediumChannelProbs(sigmaT, mediumAlbedo, throughput);
    float3 T       = exp(-st * freeDist);
    float  pdfColl = dot(chProb, st * T);
    return T / max(pdfColl, 1.0e-8);
}

/// Apply only the chromatic free-flight/collision weight. Kept separate from RR and outgoing
/// direction sampling so a camera gather can use the collision factor without spawning an
/// unnecessary continuation. Existing walks call this before the same RR/direction steps.
void mediumCollisionWeight(inout float3 throughput, float3 sigmaT, float3 mediumAlbedo, float freeDist)
{
    // Preserve the original camera-path operation order exactly; the factored helper above is
    // for photon records and is not a license to perturb ordinary-PT floating-point results.
    // chProb uses the PRE-event throughput snapshot so it matches the free-flight sampling
    // density of this segment (the mutation below must not feed back into the selection).
    float3 st      = max(sigmaT, 1.0e-6.xxx);
    float3 chProb  = mediumChannelProbs(sigmaT, mediumAlbedo, throughput);
    float3 T       = exp(-st * freeDist);
    float3 sigmaS  = mediumAlbedo * st;
    float  pdfColl = dot(chProb, st * T);
    throughput *= (sigmaS * T) / max(pdfColl, 1.0e-8);
}

void mediumScatterEvent(inout float3 throughput, inout RngState seed, inout bool terminated,
                        float3 sigmaT, float3 mediumAlbedo, float g,
                        float3 rayOrigin, float3 rayDir, float freeDist,
                        out float3 outOrigin, out float3 outDir)
{
    mediumCollisionWeight(throughput, sigmaT, mediumAlbedo, freeDist);

    float q = saturate(maxComp(throughput));
    if (q <= 0.0 || randFloat(seed) > q) {
        terminated = true;
        outOrigin  = rayOrigin;
        outDir     = rayDir;
        return;
    }
    throughput /= q;

    float3 scatterPos = rayOrigin + rayDir * freeDist;
    outDir   = sampleHenyeyGreenstein(rayDir, g, randFloat2(seed));
    outOrigin = numericalRayOrigin(scatterPos, outDir, outDir, kMediumEpsilon);
}

/// Boundary transmittance for a segment that reached geometry at distance `dist`.
/// Pure absorber: exact Beer-Lambert T = exp(-σ_t·dist). Scattering medium: T / pdf_surf where
/// pdf_surf = Σ_c chProb_c·T_c (the balance-heuristic "flight past the boundary" pdf).
void mediumBoundaryTransmittance(inout float3 throughput, float3 sigmaT, float3 mediumAlbedo, bool pureAbsorption, float dist)
{
    float3 st = max(sigmaT, 1.0e-6.xxx);
    float3 Tb = exp(-st * dist);
    if (pureAbsorption) {
        throughput *= Tb;
    } else {
        float3 chProb  = mediumChannelProbs(sigmaT, mediumAlbedo, throughput);
        float  pdfSurf = dot(chProb, Tb);
        throughput *= Tb / max(pdfSurf, 1.0e-8);
    }
}

/// Resolve a medium→exterior dielectric boundary crossing: Fresnel-weighted stochastic exit
/// (refract into air, eta=1) or (total) internal reflection (stay in the medium). `outwardNormal`
/// is the RAW outward-winding geometric normal (never pre-flipped — C7). Returns true on exit
/// (caller clears `insideMedium`); false on internal reflection (caller continues the walk). The
/// (1-F) transmittance is carried by stochastic branch selection. A successful camera-radiance
/// exit multiplies throughput by eta², the inverse of camera entry transport. Adjoint/importance
/// transport has no eta factor (PBRT-v4 DielectricBxDF); reflection/TIR is unchanged in both modes.
/// `eta` = interior IOR. `outerEta` defaults to air; a nested exit uses eta/outerEta for Snell and
/// Fresnel and applies the corresponding radiance transport scale. Exit/reflect offsets use kMediumEpsilon.
bool mediumResolveExit(inout float3 throughput, inout RngState seed, float eta, float3 rayDir, float3 outwardNormal,
                       float3 hitPos, out float3 outOrigin, out float3 outDir, bool importance = false,
                       float outerEta = 1.0)
{
    // The ray travels inside toward the boundary, so this is a medium→air crossing.
    // fresnelDielectric selects the medium→air branch (reports TIR past the critical angle) only
    // for a negative incidence cosine, so pass the negated cosine; refract() returns 0 on TIR.
    float3 d    = normalize(rayDir);
    float  cosI = abs(dot(d, outwardNormal));
    float relativeEta = eta / max(outerEta, 1.0e-4);
    // The outer=air branch preserves the established arithmetic exactly. A nested exit instead
    // uses inner/outer relative IOR for Fresnel, Snell refraction and radiance transport.
    float  F    = outerEta == 1.0 ? fresnelDielectric(-cosI, eta) : fresnelDielectricBetween(cosI, eta, outerEta);
    float3 refracted = outerEta == 1.0 ? refract(d, -outwardNormal, eta) : refract(d, -outwardNormal, relativeEta);
    bool   tir  = dot(refracted, refracted) < 1.0e-9;

    if (tir || randFloat(seed) < F) {
        outDir    = reflect(d, outwardNormal);
        outOrigin = numericalRayOrigin(hitPos, outwardNormal, outDir, kMediumEpsilon);
        return false;
    }
    outDir    = normalize(refracted);
    outOrigin = numericalRayOrigin(hitPos, outwardNormal, outDir, kMediumEpsilon);
    throughput *= transmissionTransportScale(1.0 / max(relativeEta, 1.0e-4), importance);
    return true;
}
