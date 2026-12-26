// aov_types.slang — light-path AOV decomposition types (shared: Hyperion + Theia).
//
// The per-path radiance split that answers "which lobe x direct/indirect carries this
// pixel's energy" (see `LIGHT_PATH_AOV_DESIGN.md`). The type lives at the bottom of the
// shader layer graph so BOTH the renderer payload (`common.slang`'s `RayPayload`) and the
// shared estimator (`path_integrator.slang`'s `PathState`) can reference the SAME struct
// without a circular import: `path_integrator` imports `common`, so `AovBuckets` cannot be
// defined there and then used in `RayPayload`.
//
// PARALLEL accumulation only: the AOV never alters `radiance`, `throughput`, the sampling
// or the RNG draws, so the estimator stays unbiased and bit-identical with the AOV off
// (`PathState.aovEnabled` / `RayPayload.aovEnabled`).
//
// Conservation invariant (unit-tested, `BsdfMeasure_AovConservationAndRouting`): the sum of
// all buckets equals the radiance for every path. Every weight-vector helper computes the
// transmission weight as `1 - wD - wG`, so `wD + wG + wT` sums to one per channel and the
// three lobe shares of any contribution always sum to that contribution (up to float32
// summation rounding ~1e-7 relative), even when `wD` or `wG` came from a zero-sum channel.
//
// Weights follow Cycles' `pass_diffuse_weight` and `pass_glossy_weight`
// (kernel/film/light_passes.h `bsdf_eval_pass_diffuse_weight` / `bsdf_eval_pass_glossy_weight`):
// per-channel RGB fractions of BSDF eval classified into diffuse closures
// (`CLOSURE_IS_BSDF_DIFFUSE`: diffuse + translucent + sheen, so `diffuseTrans` and `fuzz` sit
// in the diffuse AOV class) and glossy closures (dielectric/metal/coat microfacet reflection,
// glass reflection direction). The remainder is transmission. These are RGB weight vectors,
// NOT a one-hot lobe tag: a diffuse dielectric wall's NEE and BSDF samples carry nonzero
// diffuse fractions instead of being lumped wholesale into GlossDir.
//
// Cycles-compatible bucket names: diffuse/glossy/transmission x direct/indirect, plus
// `environment` (camera ray reached the HDRI) and `emit` (camera ray reached an emitter
// directly, or a continuation reached an emitter — routed by depth in aovAccumEmissionW).

struct AovBuckets {
    float3 diffuseDirect;       float3 diffuseIndirect;
    float3 glossyDirect;        float3 glossyIndirect;
    float3 transmissionDirect;  float3 transmissionIndirect;
    float3 environment;         float3 emit;   ///< camera-ray hits to the HDRI / an emitter
};

AovBuckets aovEmpty() {
    AovBuckets a;
    a.diffuseDirect = 0.0.xxx;       a.diffuseIndirect = 0.0.xxx;
    a.glossyDirect = 0.0.xxx;        a.glossyIndirect = 0.0.xxx;
    a.transmissionDirect = 0.0.xxx;  a.transmissionIndirect = 0.0.xxx;
    a.environment = 0.0.xxx;         a.emit = 0.0.xxx;
    return a;
}

void aovAccumDirectW(inout AovBuckets a, float3 wD, float3 wG, float3 v) {
    const float3 wT = 1.0.xxx - wD - wG;
    a.diffuseDirect      += wD * v;
    a.glossyDirect       += wG * v;
    a.transmissionDirect += wT * v;
}

void aovAccumIndirectW(inout AovBuckets a, float3 wD, float3 wG, float3 v) {
    const float3 wT = 1.0.xxx - wD - wG;
    a.diffuseIndirect      += wD * v;
    a.glossyIndirect       += wG * v;
    a.transmissionIndirect += wT * v;
}

/// Route a light contribution collected at a surface vertex (NEE): `depth == 0` (camera-visible
/// surface) is `direct`, `depth >= 1` is `indirect` — Cycles `film_write_direct_light` selects
/// `bounce == 0` direct and `bounce != 0` indirect (`light_passes.h:527-552`).
/// `wD`/`wG` are that NEE sample's BSDF eval ratios at depth 0, and the path's carried depth-0
/// BSDF pass weights at deeper NEE (`shade_surface.h:462-479`).
void aovAccumSurfaceNEEW(inout AovBuckets a, float3 wD, float3 wG, uint depth, float3 v) {
    if (depth == 0u) { aovAccumDirectW(a, wD, wG, v); }
    else             { aovAccumIndirectW(a, wD, wG, v); }
}

/// Route a LIGHT-SOURCE hit reached by a continuation ray (environment miss, analytic rect-light
/// hit, emitter surface) split by the path's carried `pass_diffuse_weight` / `pass_glossy_weight`
/// (`light_passes.h:430-465` and `:526-565`):
/// `depth` is the path's surface count AT THE HIT: 1 = only the camera-visible surface lies
/// between camera and light (`path.bounce == 1` in Cycles) → `direct`; >= 2 → `indirect`.
void aovAccumLightHitW(inout AovBuckets a, float3 wD, float3 wG, uint depth, float3 v) {
    if (depth <= 1u) { aovAccumDirectW(a, wD, wG, v); }
    else             { aovAccumIndirectW(a, wD, wG, v); }
}

/// An emitter-surface emission contribution: depth 0 is the camera seeing the emitter (`emit`),
/// a deeper hit is a light-source hit (`aovAccumLightHitW`).
void aovAccumEmissionW(inout AovBuckets a, float3 wD, float3 wG, uint depth, float3 v) {
    if (depth == 0u) { a.emit += v; }
    else             { aovAccumLightHitW(a, wD, wG, depth, v); }
}

/// dst += src * s, folding one sample's buckets into an accumulator across all eight. The
/// renderer scales each sample by the camera exposure so the output buckets sum to the exposed
/// beauty. No struct arithmetic in Slang, hence the explicit field loop.
void aovAddScaled(inout AovBuckets dst, AovBuckets src, float s) {
    dst.diffuseDirect        += src.diffuseDirect * s;
    dst.diffuseIndirect      += src.diffuseIndirect * s;
    dst.glossyDirect         += src.glossyDirect * s;
    dst.glossyIndirect       += src.glossyIndirect * s;
    dst.transmissionDirect   += src.transmissionDirect * s;
    dst.transmissionIndirect += src.transmissionIndirect * s;
    dst.environment          += src.environment * s;
    dst.emit                 += src.emit * s;
}
