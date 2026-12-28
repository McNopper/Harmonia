# Release notes

Notes of recent releases, newest first. Older notes and the complete list of releases are in
[PLAN.md](PLAN.md), section 9.

## Harmonia v1.3.0-pre-alpha (2026-12-28): prerelease

Minor prerelease with the `v1.3.0-pre-alpha` family (owner decision 2026-12-28: memory footprint
reduction and non-crash budget management warrant a minor release). `project` version is
`1.3.0`; Aether `FetchContent` `GIT_TAG` pin is `v1.3.0-pre-alpha`; `slang-math` stays pinned to
`v1.0.0-pre-alpha`. Estimator math and sampled LOD-0 texture values are unchanged; memory
residency, texture mip storage and budget guard behavior are improved.

### Changes
- **Static BLAS compaction** (`src/harmonia/scene_rt/GeometryRt.cpp`, existing
  `compactAccelerationStructure` in `src/harmonia/rt/AccelerationStructure.cpp`): static BLAS
  builds now set `VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR`, compact via device
  `COMPACT` copy to the exact queried compacted size, and retire the larger uncompacted
  allocation immediately before the next mesh builds. Dynamic/update-capable BLASes are never
  compacted (refit unchanged); position-fetch `ALLOW_DATA_ACCESS` is preserved; on compaction
  failure the valid uncompacted BLAS is kept.
- **Level-0-only material mip uploads for captures** (`HostImageUploadDesc::generateMips` in
  `src/harmonia/core/HostImageUpload.hpp`, `Texture::loadFromFile` parameter in
  `src/harmonia/scene/Texture.hpp`, `materialMipChain` parameter on `SceneLoader::load`): in
  `--output` captures material LOD is disabled and GI, forward raster, opacity and SMS shaders
  all sample explicit LOD 0, so material textures upload level 0 only by default (mip 0
  bit-identical; ~25 % texture memory saved; environment/IBL maps keep their chains).
  Parameter override: `HARMONIA_TEXTURE_MIP_CHAIN=1` (`on`) or `0` (`off`); pair `1` with
  `THEIA_MATERIAL_LOD=1` if material LOD is forced on in a capture.
- **VMA budget-aware allocation** (`src/harmonia/vulkan_init/Context.cpp`,
  `src/harmonia/DeviceContext.hpp`): when `VK_EXT_memory_budget` is enabled, the allocator now
  passes `VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT` and refreshes budget via
  `vmaSetCurrentFrameIndex` once per frame (offscreen and interactive) plus throttled during
  texture uploads, so VMA sizes/avoids new pool blocks against OS budget (VMA "Staying within
  budget" guidance).
- **Memory-priority extensions opt-in** (`Context::Config::memoryPriority`,
  `HARMONIA_MEMORY_PRIORITY=1`): `VK_EXT_memory_priority` and `VK_EXT_pageable_device_local_memory`
  are now off by default so VMA allocations carry no OS eviction-priority tags on shared desktop
  GPUs; when opted in, VMA allocation priorities use neutral spec default `0.5` instead of `0.0`.
- **Earlier swap warnings and non-crash budget guards** (`src/harmonia/app/AppOffscreen.cpp`):
  heap-budget advisory now fires at >80 % of budget or <1.5 GiB headroom (same warning text plus
  an info detail line). Opt-in `HARMONIA_FAIL_OVER_BUDGET=1` and `HARMONIA_MAX_DEVICE_MEMORY_MIB`
  refuse over-budget captures cleanly (exit 1, `waitDeviceQuiescent`, no partial image) rather
  than marching into swap/demotion spirals. `HARMONIA_MEMORY_REPORT=1` logs VMA heap statistics.
- **Static host `MeshData` release seam** (`src/harmonia/scene_rt/TriangleMesh.hpp` and
  `src/harmonia/scene_rt/GeometryRt.cpp`): `releaseStaticHostData()` caches the exact `objectAabb`
  into `m_data.bounds` and releases CPU vertex/index vectors on non-dynamic meshes (no-op and
  arrays retained on dynamic deform/refit meshes). Renderers that still sample host triangles
  at runtime (Hyperion photon containment) do not call it; Theia calls it by default (below).
- **Parameter-driven GPU throttling and desktop-courteous profile** (`src/harmonia/vulkan_init/Context.hpp`,
  `src/harmonia/vulkan_init/Capabilities.cpp`, `src/harmonia/core/ProcessPriority.hpp`,
  `src/harmonia/core/FrameThrottle.hpp`, `src/harmonia/app/AppOffscreen.cpp`):
  `HARMONIA_GPU_THROTTLE_PROFILE=server|full` (default) keeps full speed with zero throttle
  sleeps; `courteous`/`desktop` requests `VK_QUEUE_GLOBAL_PRIORITY_LOW` via core Vulkan 1.4
  `VkDeviceQueueGlobalPriorityCreateInfo` (probed per queue family via
  `VkQueueFamilyGlobalPriorityProperties`, with one clean retry without global-priority structs
  if a driver denies creation per `VK_KHR_global_priority` spec), low per-queue `pQueuePriorities`
  (`0.0`), below-normal Windows WDDM process GPU priority via `D3DKMTSetProcessSchedulingPriorityClass`
  (RAII saved/restored on exit, separate from Win32 CPU priority), and an `80%` duty-cycle target.
  Individual overrides: `HARMONIA_GPU_LOW_PRIORITY=0|1`, `HARMONIA_THROTTLE_DUTY_PCT` (`1`–`100`),
  `HARMONIA_THROTTLE_MAX_SLEEP_MS` (default `100`, cap `1`–`2000`). Duty-cycle sleeps run only after
  each accumulation frame's GPU completion is observed on its timeline semaphore, so frame indices,
  RNG and output pixels are unchanged.
- `src/harmonia/presentation/Swapchain.cpp`: present-timing stage scratch uses a flat
  `std::vector<VkPresentStageTimeEXT>` (`presentationTimingCount * kMaxStages`) indexed as
  `stages.data() + i * kMaxStages` instead of `std::vector<std::array<...>>::data()`. Identical
  memory layout and lifetime, zero pixel change, and clears Cppcheck 2.23.0's `objectIndex`
  false positive at source with **no new suppressions or flag changes**.
- Comments and timeout log message reference `Theia/PLAN.md`'s codegen-cliff entry by topic name
  instead of fragile list index `limitation 9`.
- Documentation consolidation and roadmap integration across current sections of `README.md`,
  `AGENTS.md`, `LIGHT_PATH_AOV_DESIGN.md` and `PLAN.md` (see commits `73b108e`, `a63354a`, `e327c1b`
  on `main` below the release commit). Roadmap records the open post-v1.2.3 `hyp4` Cycles re-sweep
  (Blender 5.4-alpha) and DN3-M4 receipt / real-guide follow-ups without making owner-policy
  on-demand tests release gates.

### Verification (local Windows, validation layers on)
- Measured memory reduction (Playground `playground_scissorsmug`, 1280×720, 256 accumulated
  frames, validation on): VMA live device-local allocations **7849.75 → 5962.00 MiB**
  (**−1887.75 MiB, −24.0 %**), VMA device-local blocks **8353.13 → 6475.73 MiB**.
  Peak GPU-wide physical VRAM (`nvidia-smi`/NVML `memory.used`) during the full 256-frame capture
  was **10507 MiB** with **1719 MiB** minimum physical free VRAM remaining
  (earlier 1-frame probe at 9.8 GB heap usage reached 11451 MiB peak with only
  775 MiB free). The new 256-frame capture emitted **0** `expect paging` budget
  warnings (below the 80 % advisory threshold), **0** Vulkan validation hits and **0** app errors.
  Versus pre-change tracked baseline PNG, `playground_scissorsmug` measured mean abs diff
  **0.000476/255**, PSNR **78.16 dB**, luminance ratio **0.999996** (speckle-level only, same
  range as the other Playground views).
- Non-crash budget guard proof: negative control `HARMONIA_MAX_DEVICE_MEMORY_MIB=50` exited cleanly
  with **exit code 1**, explicit `Memory budget guard tripped` error and **zero `.exr`/`.png`
  files written** (0 VUIDs); positive controls uncapped and `HARMONIA_FAIL_OVER_BUDGET=1` (under
  OS budget) both rendered normally with **exit code 0** and 0 VUIDs.
- Measured CPU host-memory reduction (controlled same-binary A/B on Playground `scissorsmug`
  with `HARMONIA_MEMORY_REPORT=1`): static host release vs keeping host arrays cuts steady-state
  process working set before capture from **1487.0 → 758.4 MiB** (**−728.6 MiB**)
  and private commit from **9525.9 → 8796.8 MiB** (**−729.1 MiB**), while
  GPU VMA device-local `allocMiB` stays identical. Release runs at `finishBuild` after load, so
  peak load memory is not claimed to shrink (measured peak working set essentially unchanged).
- Measured GPU throttling: `server` default vs `HARMONIA_THROTTLE_DUTY_PCT=25` on `cornell_classic`
  (1280×720, 64 frames, validation on) took **3.433 s** vs **8.429 s** (logged idle sleep
  **4.906 s**) and **byte-identical PNG** (`True`); `courteous` profile
  activated Vulkan global `LOW` queue priority (`True`) and also produced
  a **byte-identical** PNG (`True`); all 0 VUIDs. Unit tests
  `AppArgs.GpuThrottleParameters` and `Context.CreateContext` (default and `lowGpuPriority`/
  `memoryPriority` opt-in) pass.
- Cppcheck 2.23.0 with CI flags (without `cppcheck.supp`): **0 error, 0 warning, 0 portability**
  findings; CMake `cppcheck` target exit 0. Warning-free builds (`0` warning lines on Harmonia,
  Hyperion and Theia incremental builds for this release tree).
- Full Harmonia `ctest -j 1`: **exit 0, `100% tests passed out of 473`** (154.7 s;
  `472 passed, 0 failed, 1 intentional opt-in skip` #229
  `SceneOutputCopyPass_DN3M4ProductionSceneConvergence`; `test_tidy` and `test_arch` pass).
- Static/lint: `clang-format` 22.1.3 CI-exact on src, include and tests, `cppcheck` target, clean-export
  `ruff` and `bandit`, `actionlint`, `yamllint -d relaxed` (LF copies), `check_vk_extensions.py`,
  `check_vcpkg_advisories.py` (OSV) and `docs-refs --strict` (0 findings, 0 warnings) all pass.
- WSL Linux CI cross-check: All four repos verified on WSL Linux from clean index exports on CI Vulkan SDK `1.4.370.0` (Slang `2026.23.1`): Harmonia (build `rc=0` with 0 non-minizip warnings, `cppcheck` CI errors/warnings `0`/`0`, `ruff` CI exit `0`); Hyperion (build `rc=0` with 0 non-minizip warnings, `cppcheck` CI errors/warnings `0`/`0`, `ruff` CI exit `0`); Theia (build `rc=0` with 0 non-minizip warnings, `cppcheck` CI errors/warnings `0`/`0`, `ruff` CI exit `0`); Aether (clean build (0 warnings), `cppcheck` CI errors/warnings `0`/`0`, `ruff` CI exit `0`, `ctest` 100% tests passed, 0 tests failed out of 216 (0.8s) (`test_tidy` skipped per exit-77 contract)).
- Parity manifest (shared with both renderers): **15/15 pass** with unchanged limits
  (120 / 250 / 0.6 / 0.8); check_vulkan_validation.py default gate **60/60 clean**.
- README screenshots: **all 36 PNGs** regenerated at 1280×720, 64 spp / Theia 256 frames per
  renderer (36 Hyperion and 36 Theia), staged, compared against baseline (**0 metric flags, 0
  structural errors**), visually inspected and promoted. `hyp4` was **not** run; pre-v1.2.3
  Cycles numbers remain historical only.
- GitHub Release for this tag is published as a prerelease only after hosted `Build` CI passes
  on both `windows-latest` and `ubuntu-26.04` on the exact release commit.

## Harmonia v1.2.3-pre-alpha (2026-12-26): prerelease

Prerelease on top of v1.2.2-pre-alpha (code and test changes in commit `476a789`), released
with the family tag `v1.2.3-pre-alpha`. Project version is `1.2.3`; the Aether
`FetchContent` `GIT_TAG` pin moves to `v1.2.3-pre-alpha` in the release commit, and
`slang-math` stays pinned to tag `v1.0.0-pre-alpha`. Local verification used
`FETCHCONTENT_SOURCE_DIR_*` overrides to the local sibling checkouts matching the release
commits.

### Changes
- Light-pass AOV partition aligned to Cycles pass weights: per-channel `float3` diffuse and
  glossy pass ratios carried from depth 0 (`evalBSDFPassWeights` over masked `evalBSDF` with
  `passComponentMask`); the eight `AovBuckets` (`shaders/aov_types.slang`) partition
  `Combined` with transmission share `wT = 1 - wD - wG`.
- OpenPBR interior dielectric two-Fresnel solid-exit split, interior volume ownership
  routing (`openpbrSurfaceTransmissionWeight`, bulk-SSS exit transmission routing), and
  thin-film R/T complementarity (`F` and `1-F` from one Fresnel factor in eval and sample,
  paired glass-mode delta split).
- VNDF domains separated by physics: bounded Eto & Tokuyoshi 2023 VNDF for reflection with
  `GGX_VNDF_PDF` gated to exact stretched-cap support `o_z > -b`; unbounded Heitz 2018 VNDF
  (`sampleGGX_VNDF_Unbounded`, `ggxVndfPdfUnbounded` in `shaders/math.slang`) for solid rough
  refraction (bounded cap truncated valid refracted energy).
- Analytic rect-light MIS fix (`shaders/path_integrator.slang`): BSDF-side hit radiance is
  constant Lambertian `Li = light.color * light.intensity * misW`; `cosL` belongs only in the
  area-to-solid-angle `lightPdf` Jacobian.
- Smooth thin-walled (`rough = 0`) dielectric reflection is singular mirror delta:
  `isDeltaDielectricReflection` covers thin almost-specular reflection with exact mirror
  direction and smooth window-ladder coefficient (`shaders/bsdf.slang`). This removed the
  continuous-VNDF `~4e5` throughput spikes (`title` seed B max luma `84,056` in hyp2 to
  `3,628` in hyp3).
- Bump / shadow-terminator handling replaced by Cycles fd544's per-closure model inside the
  shared BSDF (`shaders/bsdf_shared.slang`, `shaders/bsdf.slang`): symmetric per-lobe
  multiplier `M_c` (`bumpShadowTerm` from `bump_shadowing_term` with the is_eval wedge rule and
  diffuse-class GGX G softening) plus `maybeEnsureValidSpecularReflection` valid microfacet
  normals (`Nb` and coat `cNb`) in `evalBSDF`/`sampleBSDF`, with `pdfBSDF` kept as the exact
  continuous sampler proposal density in matching frames. Because `M_c` multiplies `eval`
  identically for NEE and BSDF-sampled continuations and no scalar multiplies throughput after
  MIS, the estimator is unbiased for `integral f_eff * cos dOmega` and balance-heuristic MIS
  pairs the same `f_eff` on both techniques. Optional trailing `meshNormal` (`sd->N`) and
  `geoNormal` (`sd->Ng`) arguments on `evalBSDF`, `pdfBSDF`, `sampleBSDF`, `evalBSDFPassWeights`;
  zero `meshNormal` is bit-identical to the legacy BSDF (verified). `SurfaceHit.meshNormal` and
  `SurfaceFrame.meshNormal` added; `shadowTerminatorFactor` removed. `shaders/sms_compute.slang`
  and photon continuation share the same BSDF entry points (no outer Chiang scalar).
- `src/harmonia/core/PipelineBinaryCache.cpp`: `BoundedCreate::debugName` default member
  initializer `= nullptr` (clears local cppcheck `uninitMemberVarNoCtor` finding; zero behavior
  change).
- Six new real-shader GPU test suites (18 tests in `harmonia_component_tests`) execute shipped
  Slang on GPU (GoogleTest suites/prefixes `OpenPbrConf` with 9 tests, `BsdfSamplerConsistency`
  1, `AovLightPass` 2, `RectLightMisFixture` 1, `ThinSmoothSampleFixture` 1, and
  `BumpTerminatorFixture` 4), plus fixes to superseded test expectations
  that encoded old singular or outer-Chiang formulas. Hyperion's stale C++ BSDF mirror test
  file (formerly tests/unit/test_bsdf.cpp) is retired.

### Verification (local Windows, Vulkan validation layers on unless stated)
- Full `ctest -j 1`: **471 executed tests passed, 0 failed, 1 conditional skip** (#229
  `SceneOutputCopyPass_DN3M4ProductionSceneConvergence` skipped 0.31 s; CTest prints
  `100% tests passed out of 472`, exit 0, 648.1 s; `test_tidy` and `test_arch` green).
  `BumpTerminator` GPU tests pass: pointwise `evalBSDF` matches Cycles reference to 0-1.1e-7
  across 20 groups (cross-checked against Python float64), MC `sampleBSDF` means match
  independent quadrature at z = 0.07-0.36 (vs 5 SE), `pdfBSDF` proposal mass matches sampler
  `pdf > 0` probability, negative controls reject legacy BSDF decisively, default/zero
  `meshNormal` bit-identity exact, white-furnace bound holds.
- 15-scene manifest parity (`tools/render_and_validate.py`, unchanged limits 120 / 250 / 0.6 /
  0.8 at 320x240, Hyperion 256 spp, Theia 256 frames): **15/15 pass** (max mean_diff 71.671,
  max Rel-MSE 34.6357, min SSIM 0.6987, min histogram 0.9407).
- `tools/check_vulkan_validation.py` default gate: **60/60 runs clean** (`Zero Vulkan
  validation warnings/errors.`).
- Static/lint all exit 0: warning-free build, `format-check` (clang-format 22.1.3), `cppcheck`
  CMake default target, `ruff`, `bandit`, `actionlint`, `yamllint -d relaxed` (exit 0; relaxed
  line-length warnings expected), `docs-refs --strict` (0 findings, 0 warnings), `check_dead.py`,
  `check_vk_extensions.py`, OSV advisories (control probe OK).
- Linux CI cross-check in WSL2 Ubuntu (g++ 15.2.0, exact CI Configure (Linux) flags with
  sibling `FETCHCONTENT_SOURCE_DIR_*` overrides like CI, `-Wall -Wextra -Werror` from
  `cmake/Platform.cmake`): **Harmonia Linux build PASS** (full 401/401 Ninja steps plus the
  release-version incremental pass rc=0; zero first-party compiler or Slang warnings, only
  vcpkg's `libminizip-ng` static archive `ld.bfd` `mktemp` linker note); **Aether Linux build
  PASS** with 226/226 executed `ctest` tests passing. Linux `cppcheck` CI leg
  (`--enable=warning,portability` on `src include`) and `ruff` CI leg **PASS** on Harmonia,
  Hyperion and Theia. WSL deviation: user-writable vcpkg runtime copy of root-owned
  `/opt/vcpkg` (same vcpkg binary 2026-09-26). Hyperion and Theia full Linux builds did not
  complete in local WSL: overlapping heavy `slangc` compiles peaked `init.scope` at 14.9 GB
  RAM plus 3.9 GB swap and triggered a global OOM kill of `slangc` and session teardown
  (Wsl/Service/E_UNEXPECTED during recovery). Per the owner's release instruction the
  family is pushed and tagged on GitHub; GitHub Releases are published only after hosted
  `Build` CI passes on both `windows-latest` and `ubuntu-26.04` on the release commits
  (governance section 8).

- Open boundary (not claimed closed): Hyperion-vs-Cycles OpenPBR official-scene acceptance is
  unchanged as a separate gate. Cycles scene parity numbers cited from hyp3 predate the
  bump/terminator fix; a full post-fix Cycles re-sweep (`hyp4`) was not part of this release
  stabilization pass.

## Harmonia v1.2.2-pre-alpha (2026-12-20): prerelease

Patch release (fixes only). The light-path AOV follows Cycles' light-pass rule for
light-source hits: a continuation ray reaching a light is `direct` while no surface lies
between the camera-visible surface and the light (`bounce == 1` at the light hit selects
`*_direct` in the reference, Cycles kernel/film/light_passes.h; transparent bounces do not
increment the counter, Cycles path_state.h). MIS splits one integral between NEE and BSDF
sampling, so both halves must land in the same bucket or a bucket ratio between two
renderers measures their MIS balance instead of their transport. The shared
`aovAccumLightHit`/`aovAccumEmissionHit` classify by the path's surface count at the hit;
Hyperion's miss shader and Theia's AOV pass use the same rule. Radiance is bit-identical
through the change (invariance control: max|Δ| 0 over 172,800 channel values).

Also: the `parity_batch1_test.slang` mirror drops the stale opacity-gate draw (the hash-based
presence roll consumes none) — with fresh shader builds the full suite passes 448/448 (one
opt-in skip). The release-time v1.2.1 runs had stale test shaders; see that entry's erratum.

The dielectric transmission lobe's singularity now follows the reference's own criterion
(`isDeltaTransmission`: thin-walled — `alpha_t² ≤ 2e-10` on the Kulla-Conty-remapped raw
base alpha; solid — `alpha_x·alpha_y ≤ 2e-10` or index-matched `|eta−1| < 1e-4`; dispersive
solids unchanged), one rule shared by eval/pdf/sample and the full-glass Fresnel split —
previously a private 0.05 roughness threshold stood in for it. Reference constants and
branches verified line by line against the pinned f93 kernel (bsdf_microfacet.h,
svm/closure.h). A unit probe (`test_thin_wall_probe`) proves the continuous narrow-α
transmission lobe carries unit energy exactly (E[w|transmitted]/2T = 1.00000, s.e. ≤ 3e-10) —
the thin-wall jar deficit is not in the lobe; its carrier remains localized and recorded.
The production SPIR-V is bit-identical (131/131) through the change; the affected test
inputs were re-pinned to the reference's exact boundary values (no tolerances changed).
Suite: 450 passed + 1 opt-in skip (451 total, three new probe tests).

## Harmonia v1.2.1-pre-alpha (2026-12-19): prerelease

Patch release: the shared presence-gate roll. The geometry-opacity (presence) decision is now
ONE roll per (surface point, sample) — `rng.slang::presenceRoll(pathSeed, surfacePos)` —
consumed by the shared path integrator's gate and by Theia's raster coverage gate, so one
cutout decision applies to the camera and to every traced ray (a cutout casts a cutout
shadow). The roll varies with the sample index, so accumulation remains the unbiased estimate
of the presence weight.

The shared `gpu_types.slang` now pins its struct layouts with compile-time size checks
(`GpuMaterial` 400 bytes, `GpuVertex` 48) mirroring the CPU `static_assert`s in
`harmonia/GpuTypes.hpp`: a renderer shader with a duplicated, drifted struct copy fails the
shader build instead of silently mis-reading buffers (the class of bug behind Theia's
playground routing glitch).

Verification: 448/448 tests pass; the torn cutout chips of the Shader Playground scissors/mug
view are gone; the Theia repeat-run noise floor on that view measures 1.80/1.27 raw/blurred
mean|Δ|. Erratum (2026-12-20): the release-time suite runs used incrementally-built test
shaders that predated the presence-roll source change (shader dependency tracking does not
rebuild test shaders on shared-module edits); a fully fresh rebuild + suite on 2026-12-20
passes 448/448 after aligning `parity_batch1_test.slang`'s mirror line (it consumed a stale
opacity-gate draw the hash-based presence roll no longer takes). The Aether pin moves to v1.2.1-pre-alpha (the dragon-class asset migration). It is a
prerelease and is released together with Aether, Hyperion and Theia v1.2.1-pre-alpha.

## Harmonia v1.2.0-pre-alpha (2026-12-19): prerelease

Minor release: the shared OpenPBR BSDF fix set and the Vulkan capability wave. Coated
thin-wall directional energy is conservative and the smooth absorbing sheet uses exact
two-interface transport: the thin-glass transmission follows the reference Kulla-Conty
transmission-alpha remap with its 1/E energy scale, the thin-sheet ladder tints only the
initial reflection, the reflection-side Kulla-Conty darkening keys on the closure color,
the GGX directional albedo takes its exact smooth-mirror limit, and the coat's base
attenuation (1-Ecoat) is modelled by the evaluated coat lobe itself.

Verification: 171/171 tests pass (one opt-in DN3M4 skip); the coated thin-wall energy gate
is green against the Cycles flat-quad furnace (full-jar G at 60 degrees 0.9954 vs 0.9919);
the mode-65 pdf is derived and float32-bit-exact; the Adobe Eclair case-13 coated row
matches the Cycles f93 parity target to 0.1%; two independent no-hacks audits find no
hacks; the architecture gate (all four repositories) and the dead-code gates are clean.

## Harmonia v1.1.0-pre-alpha (2026-12-07): prerelease

Minor release that follows Aether v1.1.0-pre-alpha: a material is OpenPBR Surface 1.1.2 exactly,
and the shared loader and shaders read it as such. It is released together with Aether, Hyperion
and Theia v1.1.0-pre-alpha and is a prerelease because the Shader Playground alignment is not
complete.

### Changes

- **Units.** `MaterialLibrary` converts OpenPBR's lengths once, when it builds the `GpuMaterial`:
  `transmission_depth` and `subsurface_radius` from centimetres to metres, `thin_film_thickness`
  from micrometres to nanometres. No shader knows the OpenPBR units. Scenes whose libraries were
  authored in OpenPBR's units all along (the probe and thin-film scenes, `dragon_teapot`) now show
  their absorption and their thin film; they were rendered without them before.
- **Texture maps.** `GpuMaterial` has 18 slots: the two maps of `specular_roughness` and
  `base_metalness` themselves (`map_specular_roughness`, `map_base_metalness`) were added and are
  read after the ORM map. The struct grows from 320 to 400 bytes; no existing offset moves.
- **Vector inputs.** An authored `geometry_normal` replaces the shading normal and an authored
  `geometry_tangent` starts the anisotropy frame; the coat frame takes `geometry_coat_normal` and
  `geometry_coat_tangent` the same way.
- **Every emitter is a light source.** Aether's `emission_as_light_source` is gone, and with it the
  hit-only ownership of a textured emitter and the rescale of a mapped luminance whose scale was
  zero to one: the luminance is the scale times the map. `Material::emissiveAsLightSource` is now
  `hasConstantRadiance`, the property it always was: whether a constant radiance may stand for the
  emitter in next-event estimation and a synthesized light.

### Verification

| Check | Result |
|-------|--------|
| Test suite | 440/440 |
| Parity manifest (320×240, 256 samples, 256 frames) | 14 of 15 pass. `shaderball_transmission` fails Rel-MSE with 286.19 (limit 250) at a mean difference of 71.2, SSIM 0.8457 and histogram correlation 0.9060 - the same value as before this release. Known: the variance of the sun seen through rough glass, not bias. The limit is not changed |
| Vulkan validation gate | 60/60 runs without a message |
| Galleries | Hyperion 30/30 and Theia 30/30 scenes rendered |

### Upgrade notes

- Read material libraries in the Aether v1.1.0 format; a renderer built against Aether v1.0.0
  and a v1.1.0 library do not match.
- A textured emitter is no longer carried by camera and mirror paths alone: it is sampled like
  any other emitter.

## Harmonia v1.0.0-pre-alpha (2026-11-28): prerelease

Pre-alpha development snapshot and GitHub backup. Adds ACEScg working spaces, full ACES 1.0 SDR
Video, chromaticity-aware EXR comparison, selected-view CPU PNG capture, and scene-wide exposure
compensation. OpenPBR corrections cover exact dielectric/coat Fresnel, consistent smooth/rough/
medium/SMS radiance transport, rough-TIR sampling, and bulk-SSS albedo/reflection ownership.

Verification: **327 tests passed, one optional data-dependent DN3-M4 receipt skipped, zero failures**;
Aether, Hyperion, and Theia family gates also pass. The release remains a prerelease: detailed
reference-camera, emission-unit, and remaining material-validation work continues after the snapshot.

## Harmonia v1.0.0 (2026-11-26): major stable release

Stable public baseline of the shared Vulkan library. It is released together with Aether
v1.0.0, slang-math v1.0.0, Theia v1.0.0 and Hyperion v1.0.0.

### Review

- Code and documentation were reviewed across the family.
- Deterministic analyzer findings were removed (signed and unsigned mixing, loops,
  lambdas, containers and `min`).
- Aether is declared as an external include boundary where it is consumed.
- Strict documentation-reference checks were adopted. Historical records are excluded
  from the path assertions of a clean checkout.
- The architecture contracts and the dead-code checks are clean.

### Verification

| Check | Result |
|-------|--------|
| Test suites | slang-math 95/95, Aether 168/168, Harmonia 193/193, Theia 67/67, Hyperion 79/79 |
| `verify-full` | passes in all five repositories |
| `check_arch` | clean in all five repositories |
| `check_dead` | clean in all five repositories (family mode) |
| Documentation reference check, strict mode | clean in all five repositories |

### Compatibility

- The behavior of the public headers and sources is unchanged.
- The dependency pins resolve to the coordinated v1.0.0 family tags.

### Release state

- Release-preparation commits are local. Push and the v1.0.0 tag wait for explicit
  authorization.

## Harmonia v0.12.0 (2026-11-24): minor release

Release of the shared scene-camera assembly. It is released together with Aether v0.12.0,
slang-math v0.12.0, Theia v0.12.0 and Hyperion v0.12.0.

### Changes

- `harmonia::renderer::CameraAssembly` owns the interpretation of the scene camera read
  by the loader and the placement of a camera bound to an animated node. Position,
  target, up, vertical field of view, EV100 and the scene-scale near and far planes now
  have one definition that both renderers use.
- Theia and Hyperion keep their own camera controllers, jitter, the rules that reset
  accumulation, and presentation.
- Documentation and roadmap are aligned with the camera as released and the release
  state.

### Verification

- Shared camera assembly: 7/7 tests.
- Harmonia 191/191, Theia 67/67, Hyperion 79/79.
- Architecture and format checks are clean in all three consuming repositories.
- Direct capture identity on `cornell_classic`: `mean_diff` 0, `rel_mse` 0, SSIM 1.0,
  PSNR infinite.
- Parity: 14/14 pass. Vulkan validation over the complete galleries: 60/60 clean.

### Gallery

- Hyperion: 30/30 images byte-identical to the tracked README gallery.
- Theia: 23/30 byte-identical; seven images differ at speckle level and were approved
  after a visual review.

## Harmonia v0.9.0 (2026-11-16): minor release

Release of the animation and deformation work and of the recalibrated parity limits. It
is released together with Aether v0.9.0, Theia v0.9.0 and Hyperion v0.9.0.

### Deformation

- **Skinning.** The `[[skin]]` schema and its evaluation are in Aether. Harmonia adds
  the pose and refit API of `SceneBase`, the BLAS refit machinery and the shared
  `DeformPass` (`deform.comp.slang`), which applies rest pose, morph targets and
  skinning in one dispatch per sub-mesh and per animation tick, in both renderers. The
  CPU references `deformSkinLbs` and `deformSkinDqs` are the specification; the GPU
  output matches them within 1e-4.
- **Dual quaternion skinning.** `blend = "lbs"` or `"dqs"` on `[[skin]]` (default LBS).
  DQS blends dual quaternions (Kavan 2008) through the shared `skinDualQuaternions`
  extraction, which the CPU staging and the CPU reference share. The contract is rigid:
  scale and shear are dropped. Sign alignment rescues blends of more than 180 degrees; a
  test covers the candy-wrapper collapse (a blend of ±80 degrees keeps the length where
  LBS collapses to cos 80°).
- **Morph targets.** The `[[morph]]` schema, `morphs/<mesh>/<name>` weight tracks,
  `evaluateMorphWeights` and the `deformMorphs` CPU reference (position only; normals
  are not re-derived).

### Parity limits recalibrated

- The old limits were measured with firefly clamps and could not be reached by pure
  captures (the comparison failed 0/14 on fresh renders). The new limits lie between the clean
  envelope of the 14 scenes at 256 samples against 256 frames (mean ≤ 98.8,
  Rel-MSE ≤ 174.9, SSIM ≥ 0.706, histogram ≥ 0.869) and the completely different anchors
  (different scenes: mean ≥ 240, SSIM ≤ 0.195; inverted; twice the exposure: 133.9):
  `mean_diff` ≤ 120, `rel_mse` ≤ 250, SSIM ≥ 0.6, histogram ≥ 0.8. All limits must still
  hold together.
- The limits belong to this budget; the method is in `tools/validation_manifest.toml` and
  in `PLAN.md`, section 7.
- Known limitation: the metrics are based on luminance.
- The manifest no longer routes scenes through the relaxed scale-aware mode (the HDR
  scenes pass the plain comparison); `--gate scale-aware` remains for ad-hoc use.
- The sequence comparison uses the same limits as the still comparison (worst frame
  SSIM 0.886).

### Roadmap

- Dropped as not required, with the reasons in `PLAN.md`: a reservoir-based subsurface
  layer, a glint estimator, NRD, MIS sample-allocation optimization, an alternative
  low-discrepancy sequence, shader module identifier caching.
- The anisotropic micrograin model was already released (v0.7.9).
- Removed earlier in the same work, with the reasons in `PLAN.md`: path guiding, software
  ray reordering, the wavefront split, multi-node ray forwarding, control variates,
  world-space light grids, the importance-driven acceleration-structure extension,
  learned metrics and neural denoising.
- Kept: the OpenPBR 1.2 switch-over and the watchlists with revisit triggers.

### Verification

- `ctest` 180/180; the tool suites pass; ruff and the dead-code check are clean.
- Fresh comparison over the manifest: 14 passed, 0 failed, no validation message. Negative controls:
  an identical image passes; an inverted image and an image with twice the exposure
  fail.
- Deformation: GPU equals CPU at two times (skin, morph, DQS, composition); repeated
  runs are idempotent; sequence renders in both renderers produce no validation
  message.

### Upgrade notes

- Pins: Aether v0.9.0, slang-math v0.8.0.
- Downstream comparisons use the new limits. The manifest is authoritative;
  `compare_renders.py` mirrors it in its defaults and `compare_sequences.py` mirrors
  `compare_renders.py`.
- `DeformPass` (then named `SkinDeformPass`) also stages morph weights and dual
  quaternions. Scenes with `[[skin]]` or `[[morph]]` attach their source and deform per
  tick.

### Added in the same release

- **Camera bound to a node and frame seek** (commit c07a78b). `SceneConfig::cameraNodeId`;
  the shared `--frame N` (`AppConfig::animationStartFrame`, added as an offset by
  `App::animationFrameIndex()`); `Camera::setUp` and `Camera::setNearFar`.
- **Time-based capture and video tooling.** `--capture-every-ms` and `--start-seconds`;
  one animation clock (`App::animationClock`) derives the seconds and the change key
  for every consumer (scene, deformation, TLAS, camera); `tools/frames_to_video.py`.
  Checks: argument parsing 15/15, suite 184/184, tick-grid renders identical before and
  after the clock was unified, interval capture equal to the tick grid (0.000 / 1.000),
  10 frames every 100 ms give a 1.000 s video.
