# Light-Path AOV Decomposition — design (shared: Hyperion + Theia)

Status: **core implemented + tested** (Harmonia `path_integrator.slang`: `AovBuckets`, routing
helpers, depth-0 lobe classification, and tagging at the emission + 3 NEE sites; conservation
unit test `BsdfMeasure_AovConservationAndRouting` green, full suite 167/167). The estimator is
bit-identical with the AOV off. **Output wiring (Hyperion EXR / Theia storage) is not yet
built** — see §Scope. Owner scope: Harmonia (shared estimator) + Hyperion (offline output) +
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

**Semantics (match Cycles).** The camera path's **first surface hit** decides the component `C`.
Its next-event-estimation (0 intermediate bounces) is `C_direct`; everything the BSDF
continuation returns (≥1 bounce, all the way down) is `C_indirect`. A camera ray that misses to
the HDRI is `environment`; one that hits an emitter is `emit`. For a first surface carrying
several closures (e.g. diffuse + coat), split `direct` by each lobe's fraction of `evalBSDF`
(exact Cycles match) and attribute `indirect` to the lobe the continuation sampled. v1 may
classify a multi-lobe first hit by its dominant lobe and refine to per-lobe later — sufficient
for single-lobe surfaces such as the diffuse nook that motivated this.

This decomposition is exactly what the parity investigation needed: the localized defect is the
`diffuse_indirect` bucket (~4× low on the nook).

## Implementation

### Harmonia — `path_integrator.slang` (shared 1:1)

- Add `struct AovBuckets { float3 diffuseDirect, diffuseIndirect, glossyDirect, glossyIndirect,
  transmissionDirect, transmissionIndirect, environment, emit; }` and an `aovComponent`
  discriminator (0=diffuse, 1=glossy, 2=transmission) carried on `PathState` from the first hit.
- **Hard constraint (AGENTS.md): the estimator stays unbiased and untouched.** The AOV is a pure
  *parallel* accumulation: it never alters `radiance`, `throughput`, the sampling, or the RNG
  draws. Gated behind `aovEnabled` (push constant); when off, zero cost and bit-identical output.
- Tagging points inside `integrateSurface`:
  - depth 0: classify `aovComponent` from `computeLobeWeights` / the sampled lobe identity;
    NEE (emissive-triangle + analytic + env) → `aovComponent_direct`; emission → `emit`.
  - depth ≥ 1: every contribution → `aovComponent_indirect`.
  - camera miss (raygen/miss) → `environment`.
- The per-lobe fraction for `direct` reuses the existing `evalBSDF` lobe split — the same field
  NRD consumes (lobe identity). No second tag.

### Hyperion — offline output

- Write the eight buckets as extra layers in the output EXR (OpenImageIO is already linked; a
  multilayer EXR carries them alongside beauty). CLI: `--aov` (default off).
- **Validation:** `sum(buckets) == beauty` per pixel (AOV conservation) — a `BsdfMeasure_*` unit
  test. This is the invariant that proves the split loses/duplicates nothing.

### Theia — real-time output

- Write the buckets as storage images (`R16G16B16A16F`, RGBA pairs for the 6 direct/indirect
  buckets + environment + emit), gated behind the same `aovEnabled` push constant. **Production
  path cost = 0** when off; in debug mode the cost is extra RT bandwidth only.
- **Vulkan (core/KHR/EXT only):** storage-image writes and multiple render targets are core;
  no vendor extension, no fallback path — satisfies the "cross-vendor, no vendor extension" rule.

## Tests

- **Unit** (`BsdfMeasure_*` harness): AOV conservation (`Σ buckets == beauty`); per-lobe `direct`
  split matches `evalBSDF`'s lobe decomposition.
- **GPU**: Theia AOV == Hyperion AOV for the same scene/seed (shared estimator → by construction;
  assert it to catch renderer-integration drift).
- **Parity**: Hyperion AOV == Cycles AOV for the f93 meetmat reference. Expected first result:
  `diffuse_indirect` on the nook is ~4× low — the defect this session localized manually.

## Scope / order

1. Harmonia: `AovBuckets` + `aovComponent` + tagging in `integrateSurface` (gated, no estimator
   change). Land with the conservation unit test.
2. Hyperion: multilayer-EXR writer + `--aov`.
3. Theia: storage-image output + `aovEnabled`.
4. Compare against a Cycles AOV export (the original option-1 ask) to close the loop.

## Note on Cycles AOVs (the comparison side)

To validate the split against ground truth, Cycles can emit the same passes from the meetmat
reference: **View Layer Properties → Passes → Light** (Diffuse/Glossy/Transmission Direct+Indirect,
Environment, Emit) → **Output → Multilayer EXR** at the identical camera / 320×180 / 256spp / seed.
That export is the reference the parity comparison targets, and is independent of building this
feature — it can be produced as soon as Blender is at hand.
