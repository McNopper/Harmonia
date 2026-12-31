# Light-Path AOV Decomposition — design (shared: Hyperion + Theia)

Status: **core + both outputs implemented** (Harmonia `path_integrator.slang` and `aov_types.slang`:
`AovBuckets`, per-channel Cycles `pass_diffuse_weight` / `pass_glossy_weight` routing helpers,
masked-`evalBSDF` weight evaluation `evalBSDFPassWeights`, and tagging at the emission + 3 NEE sites
and light-source hits; conservation, routing, and AOV on/off bit-identity gated by
`BsdfMeasure_AovConservationAndRouting`, `AovLightPass_*`, and `BsdfSamplerConsistency_*`. Hyperion
writes the eight buckets to `<stem>_aov.exr` via `--aov`. Theia decomposes the shared walk through
the `aovMain` second dispatch (§Theia) and the same capture writes the same EXR; its implementation
and tests are described in Theia's documentation (links in §Theia). The estimator
is bit-identical with the AOV on or off. **Scope boundaries** - the Theia walk (§Theia) and the
medium-walk depth (below) - are recorded with their implementation.
Owner scope: Harmonia (shared estimator) + Hyperion (offline output) +
Theia (real-time output). Conventions live in each repository's `AGENTS.md`.

## Why

Before this AOV, attributing rendered energy to a light path meant **ON/OFF differencing** —
re-rendering the scene with a source disabled and subtracting. That is noisy (the difference
of two Monte-Carlo renders), slow (a render per source per depth), and answers only one
question per run (the original nook investigation needed ~20 such renders). With the AOV
implemented below, the split comes from one render.

A light-path AOV is **deterministic**: one render tags every contribution by its path component
and writes it to separate channels. No differencing, no noise amplification, one readout that
answers *which lobe × direct/indirect* carries any pixel's energy. It is the right tool for:

1. **Parity analysis** — compare a component split against Cycles' standard passes to localize a
   model difference in one render instead of many.
2. **Theia ↔ Hyperion alignment** — both run the *same* shared estimator, so their AOVs are
   comparable by construction; any divergence is a renderer-integration bug, not a shader one.
3. **NRD support** — the diffuse/glossy component tag *is* the "lobe identity" that ReLAX needs
   for demodulation (`RTXPT_NRD_INTEGRATION_READINESS` prerequisite B4). One mechanism, two
   consumers — this feature supplies NRD's lobe identity instead of adding a second tagging path.
4. **RTXPT alignment** — RTXPT's path tracer exposes debug/AOV views; matching its pass set keeps
   Theia close to the reference (the objective's "best practices from RTXPT").

## The decomposition (Cycles-compatible)

**Eight buckets in all** — six surface light-pass buckets plus the two camera-ray buckets
`environment` and `emit` — matching Cycles' standard light passes so the split is directly
comparable to a Cycles reference:

| bucket | meaning |
|---|---|
| `diffuse_direct` / `diffuse_indirect` | diffuse-class component (diffuse, diffuse transmission, fuzz/sheen) from a source directly / via ≥1 bounce |
| `glossy_direct` / `glossy_indirect` | glossy-reflection component (dielectric specular reflection, metal, coat reflection) from a source directly / via ≥1 bounce |
| `transmission_direct` / `transmission_indirect` | same for the dielectric transmission component |
| `environment` | the camera ray reached the HDRI background |
| `emit` | the camera ray reached an emissive surface directly |

**Semantics (match Cycles).** The camera path's **first surface hit** (an opacity pass-through
does not count) decides the component `C`. A light event is `C_direct` when **no surface lies
between that first surface and the light**, and `C_indirect` when at least one intermediate
surface does — for *both* estimation techniques: the first surface's NEE is direct, and so is
the first surface's own BSDF continuation hitting the light. This is Cycles' rule
(Cycles kernel/film/light_passes.h: `film_write_direct_light` selects `*_direct` while the path's
bounce counter is 0 at the shaded vertex, `film_write_emission_or_background_pass` while it is 1
at the light hit). MIS splits one integral between NEE and BSDF sampling, so both shares must
land in the same bucket: routing a BSDF continuation wholesale to `indirect` makes bucket
ratios measure MIS balance rather than transport (the pre-fix meetmat nook on 2026-12-20 read
direct 0.41x and indirect 1.97x while Combined read 0.957x). A camera ray that misses to the HDRI is
`environment`; one that hits an emitter or analytic panel directly is `emit`. Both `direct` and
`indirect` are split per channel by Cycles' `pass_diffuse_weight` / `pass_glossy_weight` ratios
(`wD`, `wG` from `evalBSDFPassWeights`, `wT = 1 - wD - wG` for transmission), never by a
dominant-lobe tag. Hyperion's `<stem>_aov.exr` buckets are albedo-inclusive radiance (they
sum to `Combined`), so against a Cycles multilayer EXR each bucket corresponds to Cycles
`(Pass) × (Pass Color)` (and `Environment` / `Emission` directly), which reconstructs `Combined`
per pixel to ~1.3e-5 median relative error.

**Scope boundary — medium-walk depth.** The surface count that selects direct/indirect does not advance
at a bulk-subsurface or transmission-volume walk's exit vertex (the exit inherits its entry
vertex's index). On a camera-visible walking surface the exit vertex's NEE and its light hits
therefore read `direct` (and use the white-diffuse exit material's diffuse weights), whereas Cycles
counts the walk differently in its bounce/path flags.

This decomposition is what the parity investigation used on the nook. The first reading (2026-12-18,
"diffuse_indirect ~4× low on the nook") compared against a Cycles export that still rendered the
author-hidden orange-juice assembly (`primvars:arnold:visibility = 0`: glass, juice, foam, straw,
ice — 76 % of the nook box's pixels), and read the BSDF-sampled direct light as indirect. Against
a Cycles export with the same object set the nook reads 0.957 × ± 0.018; with the object set and
the per-object UDIM texture tiles it reads 0.989 × ± 0.011 (256 spp, repeat-run floors; session
external program record AOV_NOOK_LOCALIZATION_20261218.md, 2026-12-20).

## Implementation

### Harmonia — `path_integrator.slang` (shared 1:1)

- `struct AovBuckets` holds `diffuseDirect`, `diffuseIndirect`, `glossyDirect`, `glossyIndirect`,
  `transmissionDirect`, `transmissionIndirect`, `environment`, `emit` (all `float3`, albedo-inclusive).
  `PathState` and Hyperion `RayPayload` carry `aovPassDiffuse` and `aovPassGlossy` (`float3`,
  matching Cycles' `path.pass_diffuse_weight` and `path.pass_glossy_weight`), set at depth 0 from
  the BSDF continuation and never overwritten at deeper bounces.
- **Hard constraint (AGENTS.md): the estimator stays unbiased and untouched.** The AOV is a pure
  *parallel* accumulation: it never alters `radiance`, `throughput`, `seed`, the sampling, or the
  RNG draws. Gated behind `aovEnabled`; when off, no `evalBSDFPassWeights` call runs and beauty is
  bit-identical (`AovLightPass_IntegrateSurfaceIsBitIdenticalAndConserving`).
- Lobe classification matches Cycles `CLOSURE_IS_BSDF_DIFFUSE` / `CLOSURE_IS_BSDF_GLOSSY`
  (`svm/types.h:575-579`, `kernel/film/light_passes.h:49-67`):
  - **Diffuse class (mask 1)**: diffuse BRDF, thin-walled subsurface diffuse reflection,
    `diffuseTrans` (`TRANSLUCENT_ID` lies inside `DIFFUSE_ID..TRANSLUCENT_ID`), and fuzz/sheen
    (`SHEEN_ID` also lies in that enum range — verified in fd544 `svm/types.h:514`).
  - **Glossy class (mask 2)**: dielectric specular reflection, metal reflection, coat reflection.
  - **Transmission (remainder `1 - wD - wG`)**: microfacet transmission refraction (`surfaceTransWeight`
    on solid exit includes the interior share routed through the BTDF). Glass reflection on a
    reflected direction is in the glossy lobe and glass refraction in transmission, matching
    Cycles' `CLOSURE_IS_GLASS` rule (`dot(sc->N, wo) > 0` → glossy).
  - `evalBSDF` takes an optional trailing `int passComponentMask = -1` (after optional `meshNormal`
    and `geoNormal`, both default 0); default `-1` sets every mask bit and evaluates every term in
    original order (bit-identical `f`). `evalBSDFPassWeights` evaluates `fD`, `fG`, `fT` through the
    three masks **passing the same `meshNormal` and `geoNormal` through** and computes per channel
    `wD = fD / (fD+fG+fT)` and `wG = fG / (fD+fG+fT)` when `fD+fG+fT > 0`, else 0 for both (so `wT`
    is then 1) — pure function in `shaders/bsdf.slang`, zero RNG, no lobe mirror.
- Tagging points:
  - NEE (tri/sphere, analytic per light inside `evalAnalyticLightNEE`, env) uses shared
    `aovAccumNeeContribution`: at `depth == 0` weights come from `evalBSDFPassWeights` at that
    NEE sample's `wi` into `direct`; at `depth >= 1` weights are the carried `aovPassDiffuse` /
    `aovPassGlossy` into `indirect` (`shade_surface.h:462-479` inherits path pass weights for
    `PATH_RAY_ANY_PASS`; Cycles light_passes.h selects `bounce == 0` direct else indirect).
  - After the BSDF continuation sample at `depth == 0` only: continuous samples store
    `evalBSDFPassWeights` at `sample.direction`; delta samples store class weights by `lobeType`
    (reflection `lobeType == 1` → `(0,1)`; refraction `lobeType == 2` → `(0,0)` i.e. `wT = 1`;
    bulk SSS `entersMedium` walk entry → `(1,0)` matching Cycles `subsurface.h:135`).
  - Light-source hits (`aovAccumLightHitW` via `aovAccumEmissionW` / `Hyperion/shaders/miss.slang` /
    `shadeAnalyticRectLightBeforeGeometry` / Theia `gi_aov`): `depth <= 1` → direct else indirect,
    split per channel by carried `aovPassDiffuse` / `aovPassGlossy` with `wT = 1 - wD - wG`
    (which guarantees the three bucket increments sum to `v` per channel, conserving `Combined`).
  - Emission at `depth == 0` and a camera ray directly hitting an analytic rect panel
    (`Hyperion/shaders/miss.slang` at `depth == 0`) go to `emit` - matching Cycles `film_write_emission_or_background_pass`
    `!(PATH_RAY_ANY_PASS)` → `Emission` pass (`light_passes.h:403-405`).
  - Camera miss to environment (`depth == 0`) → `environment` (`Environment` pass).

### Hyperion — offline output

- `--aov` (default off, parsed by Harmonia `CliParser`) with an OpenEXR `--output` path `<stem>.exr`
  leaves `<stem>.exr` as the raw beauty and writes a separate **`<stem>_aov.exr`** via
  `harmonia::presentation::ImageCapture::saveExrAov`: one OpenEXR with 27 float channels —
  `Combined` (beauty) plus the eight buckets (`DiffDir`, `DiffInd`, `GlossDir`, `GlossInd`,
  `TransDir`, `TransInd`, `Env`, `Emit`), RGB each, exposure-folded and divided by the capture
  frame count so they average to `Combined`. A non-EXR output path fails
  `sceneExrContainerViolation` instead of silently dropping channels.
- **Validation:** `sum(buckets) == Combined` per pixel up to float rounding (conservation) and
  bit-identical beauty with AOV on/off, gated by the real-shader GPU tests `BsdfMeasure_*` and
  `AovLightPass_*` in `harmonia_component_tests` (not CPU-only unit tests).

### Theia — real-time output

Theia implements the output as an opt-in second dispatch of its GI pass (`aovMain` in
`Theia/shaders/gi_aov.comp.slang`): it runs its own walk of the shared estimator, decomposes that
walk's radiance into the same eight buckets, and the shared capture writes the identical
`<stem>_aov.exr`. The implementation - the second dispatch and its compile command, the descriptor
set, the push constants and the dispatch site - is in
[Theia's ARCHITECTURE.md, The frame in Theia](https://github.com/McNopper/Theia/blob/main/ARCHITECTURE.md#the-frame-in-theia);
the behavior of the walk, its v1 scope (what the buckets decompose and what stays outside) and its
tests are in [Theia's README, Light-path AOV](https://github.com/McNopper/Theia/blob/main/README.md#light-path-aov).

## Tests

- **Harmonia real-shader GPU tests** (in `harmonia_component_tests`, not CPU unit tests;
  `tests/component/test_bsdf_measure.cpp`, `tests/component/test_aov_light_pass.cpp`,
  `tests/component/test_bsdf_sampler_consistency.cpp`): AOV conservation (`Σ buckets == beauty`
  within rounding); exact per-bucket weighted routing with RGB weights
  (`BsdfMeasure_AovConservationAndRouting`); AOV on/off bit-identity of radiance/throughput/RNG and
  depth-0 pass-weight invariance past depth 0 (`AovLightPass_IntegrateSurfaceIsBitIdenticalAndConserving`);
  masked `evalBSDF` partition completeness and Cycles lobe classes including diffuseTrans and
  transmission-only directions (`AovLightPass_EvalWeightsAndNeeRoutingMatchCyclesClasses`).
- **Cross-renderer check:** Theia AOV == Hyperion AOV for the same scene/seed on a matching object
  set is a check for integration drift; Theia's `aovMain` walks the classic per-vertex shared
  estimator. Theia's tests - the source contracts of `Theia/tests/module/test_light_path_aov.cpp`
  and the on-demand GPU frame-conservation fixture - are listed with its implementation
  ([Theia's README, Light-path AOV](https://github.com/McNopper/Theia/blob/main/README.md#light-path-aov)).
- **Parity against Cycles (open post-v1.2.3 — do not claim green)**: pre-v1.2.3 AOV comparisons
  were measured (the nook ratio above), but they predate v1.2.3's per-closure bump/terminator and
  per-channel AOV changes. The open post-bump Cycles re-sweep (`hyp4` in `PLAN.md`, section 3) has
  **not** been run after v1.2.3. Reference: Blender 5.4 Alpha or newer (target reference build
  `fd544825489a`, from `cycles_fd544_aligned_20261225` v3 builder with documented W1–W4 Cycles-side
  workarounds — never Blender 5.3, and never the pinned 2026-12-03 f93 export as current parity).
  Precondition: Cycles renders the same object set as Hyperion (author-hidden
  `primvars:arnold:visibility = 0` objects excluded in both, matching UDIM tiles). Compare
  albedo-inclusive buckets against Cycles `pass × Color` (and `Environment`/`Emission`) per
  component AND direct/indirect aggregates, with Cycles two-seed ratios as variance floor. The
  medium-walk depth boundary above still applies to camera-visible SSS-walk exits.

## Scope / order

1. Harmonia: `AovBuckets` + per-channel pass weights (`aovPassDiffuse`/`aovPassGlossy`) + tagging in
   `integrateSurface` (gated, no estimator change). Land with the conservation unit test. — done
2. Hyperion: multilayer-EXR writer + `--aov`. — done
3. Theia: bucket output + `aovEnabled` (buffer + shared EXR writer; the v1 scope is in
   [Theia's README, Light-path AOV](https://github.com/McNopper/Theia/blob/main/README.md#light-path-aov)).
   Landed 2026-12-18 as the `aovMain` second dispatch - the production kernel untouched.
4. Compare against a Cycles AOV export (the original option-1 ask) to close the loop — **open
   for post-v1.2.3 transport (`hyp4`, Blender 5.4 Alpha or newer, scene-referred EXRs)**; pre-v1.2.3
   AOV comparisons are historical only.
5. v2: carry buckets through the reservoir/replay records and tag the raster base and the
   out-of-band primary terms (the terms outside the v1 scope listed in
   [Theia's README, Light-path AOV](https://github.com/McNopper/Theia/blob/main/README.md#light-path-aov)).

## Note on Cycles AOVs (the comparison side)

To validate the split against ground truth, Cycles emits the light passes from the meetmat
reference: **View Layer Properties → Passes → Light** (Diffuse/Glossy/Transmission Direct+Indirect,
Environment, Emit) → **Output → Multilayer EXR** at the identical camera / 320×180 / 256spp / seed.
Always use **Blender 5.4 Alpha or newer** (never 5.3 or earlier). The reference export named above
(`cycles_fd544_aligned_20261225`) already exists for pre-v1.2.3 comparisons; post-v1.2.3 Cycles AOV
re-rendering is part of the open `hyp4` sweep.
