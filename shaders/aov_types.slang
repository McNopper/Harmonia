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
// all buckets equals the radiance for every path.
//
// Component index (the lobe identity ReLAX also needs): 0 = diffuse (+subsurface),
// 1 = glossy (metal + coat + fuzz), 2 = transmission (+ diffuse transmission).
//
// Cycles-compatible bucket names: diffuse/glossy/transmission x direct/indirect, plus
// `environment` (camera ray reached the HDRI) and `emit` (camera ray reached an emitter).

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

void aovAccumDirect(inout AovBuckets a, uint comp, float3 v) {
    if (comp == 0u)      { a.diffuseDirect += v; }
    else if (comp == 1u) { a.glossyDirect += v; }
    else                 { a.transmissionDirect += v; }
}

void aovAccumIndirect(inout AovBuckets a, uint comp, float3 v) {
    if (comp == 0u)      { a.diffuseIndirect += v; }
    else if (comp == 1u) { a.glossyIndirect += v; }
    else                 { a.transmissionIndirect += v; }
}

/// Route a contribution collected AT a surface vertex (NEE, or the emission of a camera-visible
/// emitter): NEE at the camera-visible surface (depth 0) is `direct`, NEE at any deeper vertex
/// is `indirect` (at least one surface lies between the camera and the vertex).
/// `emit` is reserved for a camera ray reaching an emitter directly.
void aovAccumSurface(inout AovBuckets a, uint comp, uint depth, bool isCameraEmit, float3 v) {
    if (isCameraEmit)  { a.emit += v; return; }
    if (depth == 0u)   { aovAccumDirect(a, comp, v); }
    else               { aovAccumIndirect(a, comp, v); }
}

/// Route a LIGHT-SOURCE hit reached by a continuation ray (environment miss, analytic rect-light
/// hit, emitter surface). This is Cycles' light-pass rule
/// (kernel/film/light_passes.h: `film_write_emission_or_background_pass` and
/// `film_write_direct_light` select `*_direct` while the path's bounce counter is 1): a light
/// event is `direct` when NO surface lies between the camera-visible surface and the light. The
/// first surface's own BSDF continuation that hits the light is therefore direct light, exactly
/// like its NEE - MIS splits one integral between the two techniques, so both must land in the
/// same bucket or a bucket ratio between two renderers measures their MIS balance instead of
/// their transport. `indirect` needs at least one intermediate surface.
/// `depth` is the path's surface count AT THE HIT: 1 = only the camera-visible surface (an
/// opacity pass-through adds none), >= 2 = intermediate surfaces. Depth 0 (the camera ray
/// itself) is the caller's `environment` / direct case and never enters here.
void aovAccumLightHit(inout AovBuckets a, uint comp, uint depth, float3 v) {
    if (depth <= 1u)  { aovAccumDirect(a, comp, v); }
    else              { aovAccumIndirect(a, comp, v); }
}

/// An emitter-surface hit at any depth: depth 0 is the camera seeing the emitter (`emit`), a
/// deeper hit is a light-source hit (`aovAccumLightHit`).
void aovAccumEmissionHit(inout AovBuckets a, uint comp, uint depth, float3 v) {
    if (depth == 0u)  { a.emit += v; }
    else              { aovAccumLightHit(a, comp, depth, v); }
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
