# Light-Path AOV Decomposition — design (shared: Hyperion + Theia)

Status: **core + both outputs implemented** (Harmonia `path_integrator.slang`: `AovBuckets`, routing
helpers, depth-0 lobe classification, and tagging at the emission + 3 NEE sites; conservation
unit test `BsdfMeasure_AovConservationAndRouting` green. Hyperion writes the eight buckets to
`<stem>_aov.exr` via `--aov`. Theia decomposes the shared walk through the `aovMain` second
dispatch - §Theia - and the same capture writes the same EXR; its conservation contract is
gated by `SmsAovFrameFixture.BucketsConserveTheWalkAndCarryItsEnergy`). The estimator is
bit-identical with the AOV off. **v1 scope boundaries (Theia)** are recorded in §Theia below.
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
(`kernel/film/light_passes.h`: `film_write_direct_light` selects `*_direct` while the path's
bounce counter is 0 at the shaded vertex, `film_write_emission_or_background_pass` while it is 1
at the light hit). MIS splits one integral between NEE and BSDF sampling, so both shares must
land in the same bucket: the v1 rule routed the whole BSDF continuation to `indirect`, and the
direct/indirect bucket ratios between the renderers then measured their MIS balance instead of
their transport (meetmat nook against a content-matched Cycles, 2026-12-20: direct aggregate
0.41x and indirect 1.97x while Combined read 0.957x). A camera ray that misses to the HDRI is
`environment`; one that hits an emitter is `emit`. For a first surface carrying several
closures (e.g. diffuse + coat), split `direct` by each lobe's fraction of `evalBSDF` (exact
Cycles match) and attribute `indirect` to the lobe the continuation sampled. v1 may classify a
multi-lobe first hit by its dominant lobe and refine to per-lobe later — sufficient for
single-lobe surfaces such as the diffuse nook that motivated this.

**v1 boundary — medium walks.** The surface count that selects direct/indirect does not advance
at a bulk-subsurface or transmission-volume walk's exit vertex (the exit inherits its entry
vertex's index). On a camera-visible walking surface the exit vertex's NEE and its light hits
therefore read `direct` where Cycles reports `Transmission Indirect`.

This decomposition is what the parity investigation used on the nook. The first reading (2026-12-18,
"diffuse_indirect ~4× low on the nook") compared against a Cycles export that still rendered the
author-hidden orange-juice assembly (`primvars:arnold:visibility = 0`: glass, juice, foam, straw,
ice — 76 % of the nook box's pixels), and read the BSDF-sampled direct light as indirect. Against
a Cycles export with the same object set the nook reads 0.957 × ± 0.018; with the object set and
the per-object UDIM texture tiles it reads 0.989 × ± 0.011 (256 spp, repeat-run floors; session
record `AOV_NOOK_LOCALIZATION_20261218.md`, 2026-12-20).

## Implementation

### Harmonia — `path_integrator.slang` (shared 1:1)

- Add `struct AovBuckets { float3 diffuseDirect, diffuseIndirect, glossyDirect, glossyIndirect,
  transmissionDirect, transmissionIndirect, environment, emit; }` and an `aovComponent`
  discriminator (0=diffuse, 1=glossy, 2=transmission) carried on `PathState` from the first hit.
- **Hard constraint (AGENTS.md): the estimator stays unbiased and untouched.** The AOV is a pure
  *parallel* accumulation: it never alters `radiance`, `throughput`, the sampling, or the RNG
  draws. Gated behind `aovEnabled` (push constant); when off, zero cost and bit-identical output.
- Tagging points inside `integrateSurface`:
  - depth 0: classify `aovComponent` from `computeLobeWeights` (the dominant lobe: 0 =
    diffuse+sss, 1 = glossy incl. metal/coat/fuzz, 2 = transmission + diffuse-trans);
    NEE (emissive-triangle + analytic + env) at depth 0 → `aovComponent_direct`.
  - continuation attribution: after the BSDF sample at depth 0, `aovComponent` is set to
    `BSDFSample.lobeType` — an explicit tag set per branch in `sampleBSDF` (0 = diffuse/
    subsurface, 1 = glossy reflection incl. the dielectric lobe's Fresnel-split/TIR reflection
    events, 2 = transmission refraction incl. diffuse-trans). It is NOT derived from
    `lobeAlpha` (ReSTIR's hybrid roughness proxy), which lumped transmission into glossy and
    left `Trans*` structurally zero. Only positive-weight samples propagate `aovComponent`
    (zero-weight samples terminate the integrator), so candidates of zero Fresnel weight
    never pollute the buckets.
  - light-source hits (`aov_types.slang` `aovAccumLightHit`): an emitter hit inside
    `integrateSurface` (`aovAccumEmissionHit`), and the environment / analytic rect-light hits in
    the renderer's miss shader or AOV walk → `aovComponent_direct` at depth 1 (only the
    camera-visible surface behind the ray), `aovComponent_indirect` at depth ≥ 2.
  - camera miss (raygen/miss) → `environment`.
- The per-lobe fraction for `direct` reuses the existing `evalBSDF` lobe split — the same field
  NRD consumes (lobe identity). No second tag.

### Hyperion — offline output

- Write the eight buckets as extra layers in the output EXR (OpenImageIO is already linked; a
  multilayer EXR carries them alongside beauty). CLI: `--aov` (default off).
- **Validation:** `sum(buckets) == beauty` per pixel (AOV conservation) — a `BsdfMeasure_*` unit
  test. This is the invariant that proves the split loses/duplicates nothing.

### Theia — real-time output

**Landed 2026-12-18 via the second-dispatch design.** The production megakernel's compile
inputs are untouched (`shaders/gi.comp.slang` is git-clean against its commit - the codegen
cliff of `Theia/PLAN.md` known limitation 9 rejects any perturbation of that kernel); the
AOV walk lives in `shaders/gi_aov.comp.slang`, compiled TOGETHER WITH `gi.comp.slang` as one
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

- **Unit** (`BsdfMeasure_*` harness): AOV conservation (`Σ buckets == beauty`); routing — NEE at
  the camera-visible surface is direct, a light-source hit reached by a continuation is direct at
  surface count 1 and indirect from 2, the camera-visible emitter is `emit`
  (`BsdfMeasure_AovConservationAndRouting`); per-lobe `direct` split matches `evalBSDF`'s lobe
  decomposition.
- **Host contracts (Theia, `test_light_path_aov.cpp`)**: the `aovEnabled` word keeps the
  dead `restirPtEnabled` slot (offset 216, block 256 bytes); the shader gates its writes on
  exactly that word and writes all eight buckets.
- **GPU**: Theia AOV == Hyperion AOV for the same scene/seed (shared estimator → by construction;
  assert it to catch renderer-integration drift). The v1 comparison runs the classic
  shared-estimator configuration (§Theia).
- **Parity**: Hyperion AOV == Cycles AOV for the f93 meetmat reference. Precondition: the Cycles
  export must render the same object set as the Hyperion scene — hide every mesh the source
  authors with `primvars:arnold:visibility = 0` (the set `usd_to_aether --arnold-visibility`
  drops; `tools/blender_usd_audit.py` lists it). The pinned 2026-12-03 reference blend predates
  that rule and still shows the orange-juice assembly. Compare the direct and the indirect
  *aggregate* (summed over the three components): the component split is v1 dominant-lobe in
  Hyperion, so per-component direct ratios are not comparable.

## Scope / order

1. Harmonia: `AovBuckets` + `aovComponent` + tagging in `integrateSurface` (gated, no estimator
   change). Land with the conservation unit test. — done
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
