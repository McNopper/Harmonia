# Light-Path AOV Decomposition — design (shared: Hyperion + Theia)

Status: **core + both outputs implemented** (Harmonia `path_integrator.slang` and `aov_types.slang`:
`AovBuckets`, per-channel Cycles `pass_diffuse_weight` / `pass_glossy_weight` routing helpers,
masked-`evalBSDF` weight evaluation `evalBSDFPassWeights`, and tagging at the emission + 3 NEE sites
and light-source hits; conservation, routing, and AOV on/off bit-identity gated by
`BsdfMeasure_AovConservationAndRouting`, `AovLightPass_*`, and `BsdfSamplerConsistency_*`. Hyperion
writes the eight buckets to `<stem>_aov.exr` via `--aov`. Theia decomposes the shared walk through
the `aovMain` second dispatch - §Theia - and the same capture writes the same EXR; its conservation
contract is gated by `SmsAovFrameFixture.BucketsConserveTheWalkAndCarryItsEnergy`). The estimator
is bit-identical with the AOV on or off. **Scope boundaries (Theia, and medium-walk depth)** are
recorded below.
Owner scope: Harmonia (shared estimator) + Hyperion (offline output) +
Theia (real-time output). Conventions live in each repo's `AGENTS.md`.

## Why

Today the only way to attribute rendered energy to a light path is **ON/OFF differencing** —
re-render the scene with a source disabled and subtract. That is noisy (the difference of two
Monte-Carlo renders), slow (a render per source per depth), and can only answer one question
per run. This session needed ~20 such renders to localize one defect.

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

Eight buckets + two camera-ray buckets, matching Cycles' standard light passes so the split is
directly comparable to a Cycles reference:

| bucket | meaning |
|---|---|
| `diffuse_direct` / `diffuse_indirect` | light landing on a diffuse first-surface, from a source directly / via ≥1 bounce |
| `glossy_direct` / `glossy_indirect` | same for the glossy (metal + coat + fuzz specular) component |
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
land in the same bucket: the v1 rule routed the whole BSDF continuation to `indirect`, and the
direct/indirect bucket ratios between the renderers then measured their MIS balance instead of
their transport (meetmat nook against a content-matched Cycles, 2026-12-20: direct aggregate
0.41x and indirect 1.97x while Combined read 0.957x). A camera ray that misses to the HDRI is
`environment`; one that hits an emitter is `emit`. For a first surface carrying several
closures (e.g. diffuse + coat), split `direct` by each lobe's fraction of `evalBSDF` (exact
Cycles match). **Updated 2026-12-25:** both `direct` and `indirect` are now split per channel by
Cycles' `pass_diffuse_weight` / `pass_glossy_weight` ratios (and `1 - wD - wG` for transmission),
not a dominant-lobe tag. Hyperion's `<stem>_aov.exr` buckets are albedo-inclusive radiance (they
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
  - `evalBSDF` takes an optional trailing `int passComponentMask = -1`; default `-1` sets every
    mask bit and evaluates every term in original order (bit-identical `f`). `evalBSDFPassWeights`
    evaluates `fD`, `fG`, `fT` through the three masks and returns `wD = safe_divide(fD, fD+fG+fT)`,
    `wG = safe_divide(fG, fD+fG+fT)` per channel — pure function, zero RNG, no lobe mirror.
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

- Write the eight buckets as extra layers in the output EXR (OpenImageIO is already linked; a
  multilayer EXR carries them alongside beauty). CLI: `--aov` (default off).
- **Validation:** `sum(buckets) == beauty` per pixel (AOV conservation) — a `BsdfMeasure_*` unit
  test. This is the invariant that proves the split loses/duplicates nothing.

### Theia — real-time output

**Landed 2026-12-18 via the second-dispatch design.** The production megakernel's compile
inputs are untouched (`Theia/shaders/gi.comp.slang` in Theia - the codegen
cliff of `Theia/PLAN.md` known limitation 9 rejects any perturbation of that kernel); the
AOV walk lives in `Theia/shaders/gi_aov.comp.slang`, compiled TOGETHER WITH `Theia/shaders/gi.comp.slang` as one
module into its own `gi.comp.aovMain.spv` (a Theia-local custom command) and dispatched
once per frame only when `--aov` / `GiPass::Config::aov` is set. The buckets live on their
OWN descriptor set (`[[vk::binding(0, 1)]]`) in the host-readable layout Hyperion uses
(8 × float4 per pixel, GPU_TO_CPU) - the production set-0 layout stays at its proven 36
bindings because growing it flips the driver's pipeline JIT into a pathological regime
(PLAN limitation 9) - and the shared capture (`AppOffscreen`) writes the identical
`<stem>_aov.exr` through the identical `saveExrAov`. **Gated**: `SmsAovFrameFixture.BucketsConserveTheWalkAndCarryItsEnergy` runs 8
frames and asserts every pixel's conservation flag is zero (the eight buckets sum to the
walk's radiance on every frame) and the buckets are populated. The diagnostic kernel's
first pipeline JIT is in the driver's slow class (~300 s measured; the cliff's true nature
is quasi-unbounded JIT time, not a deadlock); the production kernel's JIT stays fast.

**v1 scope (Theia): the buckets decompose the shared walk** — every contribution the
shared `integrateSurface` makes inside `estimateGiSample` (emission, the three NEE sites,
and the indirect continuations), folded per sample with the same weights as the radiance.
The walk's environment miss is the light-source hit of the surface that spawned the ray, so
the loop's surface counter selects `environment` (the camera ray itself), direct (the
camera-visible surface's continuation) or indirect — not `state.depth`, which still holds
the spawning vertex's index and labelled the first surface's direct sky light `environment`
until 2026-12-20.
Σ buckets == the GI term `main` adds (`(sumIndirect + sumEnvNee) / samples`) exactly in
estimator-pure capture (the presentation firefly clamp is off there). Outside the v1
decomposition, recorded for v2: the forward raster base (primary emission + raster
direct), the ReSTIR DI/PT reservoir direct term, the path-reservoir/replay candidates
(their compact records would have to carry buckets), and the primary env NEE that
`estimateGiSample` computes outside `integrateSurface`. The default ReSTIR-PT
configuration therefore shows walk-free buckets; the alignment readout runs the classic
shared-estimator configuration (`--no-restir-pt --no-restir-pt-path`).

## Tests

- **Unit** (`BsdfMeasure_*`, `AovLightPass_*`, `BsdfSamplerConsistency_*` real-shader GPU tests):
  AOV conservation (`Σ buckets == beauty`); exact per-bucket weighted routing with RGB weights
  (`BsdfMeasure_AovConservationAndRouting`); AOV on/off bit-identity of radiance/throughput/RNG and
  depth-0 pass-weight invariance past depth 0 (`AovLightPass_IntegrateSurfaceIsBitIdenticalAndConserving`);
  masked `evalBSDF` partition completeness and Cycles lobe classes including diffuseTrans and
  transmission-only directions (`AovLightPass_EvalWeightsAndNeeRoutingMatchCyclesClasses`).
- **Host contracts (Theia, `Theia/tests/module/test_light_path_aov.cpp`)**: the `aovEnabled` word keeps the
  dead `restirPtEnabled` slot (offset 216, block 256 bytes); the shader gates its writes on
  exactly that word and writes all eight buckets.
- **GPU**: Theia AOV == Hyperion AOV for the same scene/seed (shared estimator → by construction;
  assert it to catch renderer-integration drift). The v1 comparison runs the classic
  shared-estimator configuration (§Theia).
- **Parity**: Hyperion AOV == Cycles AOV for the Blender 5.4 (`fd544825489a`) reference built from
  the Aether OpenPBR TOML (`cycles_fd544_aligned_20261225`, v3 builder with documented W1–W4
  Cycles-side workarounds; never the pinned 2026-12-03 f93 export). Precondition: the Cycles
  export must render the same object set as the Hyperion scene (non-hidden USD prims; author-hidden
  `primvars:arnold:visibility = 0` objects excluded in both). Compare albedo-inclusive buckets
  against Cycles `pass × Color` (and `Environment`/`Emission`) per component AND the direct/indirect
  aggregates, with Cycles two-seed ratios reported alongside as the variance floor. Note the
  medium-walk depth boundary above still applies to camera-visible SSS-walk exits.

## Scope / order

1. Harmonia: `AovBuckets` + per-channel pass weights (`aovPassDiffuse`/`aovPassGlossy`) + tagging in
   `integrateSurface` (gated, no estimator change). Land with the conservation unit test. — done
2. Hyperion: multilayer-EXR writer + `--aov`. — done
3. Theia: bucket output + `aovEnabled` (buffer + shared EXR writer; §Theia for the v1 scope).
   Landed 2026-12-18 as the `aovMain` second dispatch - the production kernel untouched.
4. Compare against a Cycles AOV export (the original option-1 ask) to close the loop.
5. v2: carry buckets through the reservoir/replay records and tag the raster base and the
   out-of-band primary terms (§Theia).

## Note on Cycles AOVs (the comparison side)

To validate the split against ground truth, Cycles can emit the same passes from the meetmat
reference: **View Layer Properties → Passes → Light** (Diffuse/Glossy/Transmission Direct+Indirect,
Environment, Emit) → **Output → Multilayer EXR** at the identical camera / 320×180 / 256spp / seed.
That export is the reference the parity comparison targets, and is independent of building this
feature — it can be produced as soon as Blender is at hand.
