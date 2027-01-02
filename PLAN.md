# PLAN — Harmonia

This file lists what is not done, what is a known limitation, what follows next, the
measured values a later change must not regress, and the release history. Finished work
is not tracked beyond the release list; the record of how it was verified is in `git log`
and in `RELEASE_NOTES.md`.

How the family is organized and what every repository contains is in [README.md](README.md);
the architecture of the whole engine, top-down, is in [ARCHITECTURE.md](ARCHITECTURE.md).

## Contents

- 1 [Context](#1-context)
- 2 [At a glance](#2-at-a-glance)
- 3 [How to continue](#3-how-to-continue)
- 4 [Quality pillar](#4-quality-pillar) — OpenPBR conformance
- 5 [Performance pillar](#5-performance-pillar) — performance, denoising, interactivity,
  sampling, global illumination, research assessment, parity metrics, Vulkan capabilities
- 6 [Feature pillar](#6-feature-pillar) — node hierarchy, animation, bounding volumes,
  slang-math migration
- 7 [Parity methodology](#7-parity-methodology)
- 8 [Governance](#8-governance)
- 9 [Release history](#9-release-history)

## 1. Context

OpenPBR Surface 1.1.2 is the material standard of the family. Three libraries carry the
shared code: slang-math (mathematics), Aether (file formats and asset loaders) and
Harmonia (this repository: the shared Vulkan library, the OpenPBR BSDF and the path
estimator). Two renderers use them.

```mermaid
flowchart LR
    SM["slang-math<br/>math"] --> A["Aether<br/>file format"]
    SM --> H
    A --> H["<b>Harmonia</b><br/>shared Vulkan lib + BSDF / estimator (this repo)"]
    H --> Hy["Hyperion<br/>path tracer · ground truth"]
    H --> T["Theia<br/>real-time · games-grade"]
```

| Renderer | API and pipeline | Light transport | Role |
|----------|------------------|-----------------|------|
| Hyperion | Vulkan 1.4 ray-tracing pipeline | Unidirectional path tracing with next-event estimation, MIS, environment importance sampling and full random walks; specular manifold sampling | Offline reference. It defines the ground truth |
| Theia | Vulkan 1.4 mesh shaders and ray queries | Frame accumulation with the shared path integrator, ReSTIR path reuse, specular manifold sampling; denoiser and TAA in the interactive window only | Interactive renderer. It is checked against Hyperion |

**Goal.** Improve both renderers with current algorithms (SIGGRAPH 2025–26 and the
surrounding literature). A technique goes into the shared estimator and BSDF when both
renderers benefit, and into one renderer only where they genuinely differ.

The plans of the sibling repositories are `slang-math/PLAN.md`, `Aether/PLAN.md`,
`Hyperion/PLAN.md` and `Theia/PLAN.md` in the sibling checkouts.

## 2. At a glance

- **Current release:** v1.3.0-pre-alpha (2026-12-28). Aether is pinned to tag
  v1.3.0-pre-alpha and slang-math to tag v1.0.0-pre-alpha.
- **OpenPBR post-v1.2.3 status:** current release is v1.2.3-pre-alpha (per-closure bump/terminator
  `M_c` inside shared `evalBSDF`/`sampleBSDF` and per-channel light-pass AOV weights shipped in
  `README.md` Material model). Fresh Theia↔Hyperion manifest parity passes 15/15 with unchanged
  limits, and all 36 README screenshots per renderer (30 gallery + 4 Playground + 2 Bistro) are
  regenerated at the release budgets. Official Shader Playground alignment (title, MeetMAT,
  top-down, scissors/mug; mason jar and Scotch-tape checks) is **still open**, and the post-bump
  Cycles `hyp4` re-sweep has not been run (table in section 3). Continue with OpenPBR 1.1.2,
  MaterialX and Adobe Eclair references and no per-object appearance workarounds. Adobe case 13
  remains a named diagnostic (Adobe's `Ks`, roughness and `Eb` heuristics vs the specification's
  equations), not an Adobe-parity claim.
- **Thin-wall energy model (shipped, no longer a candidate).** Constant-coefficient rough thin
  transmission uses single-scattering GGX with `Twindow = 1 - Rwindow` from the same reflection
  eta (absolute refraction eta stays in angular tint and solid transport), the exact RGB
  inter-reflection ladder with coat-relative eta, and coat-roughened effective roughness for
  eval/PDF/delta classification. Described as shipped behavior in [README: Material
  model](README.md#material-model--openpbr-surface-v112); earlier 'uncommitted candidate /
  retention pending' notes are closed.
- **Bounded-VNDF replacement-fit research (not adopted, closed).** Dense binary64 quadrature
  fits (direct rational, endpoint-preserving Chebyshev, residual-only Chebyshev) failed held-out
  or off-grid error limits (best SVD degree-10 held-out MAE .44583, max .99652), and robust fixed
  quadrature needed impractical 24×24 nodes. Bounded Eto & Tokuyoshi VNDF sampling is retained;
  no fit, LUT or per-hit Monte Carlo was adopted. This is a closed research finding, **not** a
  release blocker or gallery-pending state.
- **OpenPBR 1.2 cross-check:** official `main` and the latest release remain 1.1.2 (`51b14a8`);
  `dev_1.2` (`b4023c4`) is explicitly unreleased. Its draft `#253` absorption-darkening change does
  not alter case 13's green channel (`coat_color.green=1`), and case 13's unit coat weight and zero
  transmission exclude the partial-coat and `#247` refraction changes. The draft lists no new
  directional-`Ecoat` solution for the furnace residual. A future 1.2 migration must coherently
  cover its absorption, decoupled-refraction, transmission-scatter, emission, input-clamp and metal
  semantics; nothing from the development branch is cherry-picked into the 1.1.2 implementation.
- **Implementation work:** two animation-scaling investigations from the dense-scene stress
  test are approved (section 5.1). Other work arrives as defects, as parity failures or from the
  external waits below.
- **Waiting on external releases:** the OpenPBR 1.2 specification (section 4) and a Slang
  compiler that can emit the next-generation shader-model extensions (section 5.8).

## 3. How to continue

The Shader Playground actions in section 4 are the active implementation queue. Other new work
comes from three directions.

1. **A defect or a parity failure.** It is fixed at once, in the code that owns it. When
   an immediate fix is impossible (blocked by a refactoring, an upstream change or an
   unknown cause), the defect is recorded here with its reason and the next action.
   Deferring, classifying an input as unrealistic, or documenting first are not
   resolutions.
2. **An external wait that ends** (sections 4 and 5.8): the capability tables name the
   trigger that reopens each item.
3. **A technique from the research tracks** (sections 5.5 and 5.6). It is adopted only
   when it meets the adoption criterion and improves a measured value.

**Open verification follow-ups after v1.2.3-pre-alpha (2026-12-27):**

| Item | Trigger / policy | Action and acceptance |
|------|------------------|-----------------------|
| Cycles OpenPBR post-bump re-sweep (`hyp4`) | Open — not yet run after the v1.2.3 transport changes | Render Hyperion against **Blender 5.4-alpha** (hard requirement, never 5.3 or earlier) on the four OpenPBR Shader Playground views and official OpenPBR scenes into scene-referred EXRs after v1.2.3's per-closure bump/terminator `M_c` and per-channel AOV changes. Pre-v1.2.3 Cycles comparison numbers predate this change and must not be cited as current parity. Acceptance: recorded per-scene and per-AOV metrics, any remaining bias recorded under rule 1 above as a named defect, and the SSIM noise-floor calibration measured separately (never lower thresholds by eye). Cross-referenced from section 4 and Hyperion `PLAN.md` |
| DN3-M4 ladder receipt (test #229 opt-in skip) | Opt-in receipt inputs required; intentional `GTEST_SKIP` in default `ctest` (contract in section 5.2) | Generate or supply a fresh `HARMONIA_DN3M4_DIR` ladder directory, run `SceneOutputCopyPass_DN3M4ProductionSceneConvergence` with `HARMONIA_DN3M4_DIR` set and then `tools/dn3m4_receipt.py --dir <dir>`; record the numeric receipt result. Also close the recorded real-guide follow-up in section 5.2 |
| Heavy consumer SMS/photon classes | On demand only (owner policy 2026-12-19) — never a release gate | Hyperion's slow `Sms`/`Photon` families and Theia's 15 `FrameFixture` tests stay excluded from release and default verification; tracked in Hyperion and Theia `PLAN.md` roadmaps and run only on bug investigation or explicit owner request |

Dependency vulnerability scanning of the vcpkg manifests is wired into every lint job
(2026-12-17): `tools/check_vcpkg_advisories.py` resolves the pinned dependency closure at the
manifest's `builtin-baseline` (500 ports for the openimageio closure) and queries the OSV
`vcpkg` ecosystem, fail-closed behind a query-path control probe (a synthetic finding fails
the gate, a broken registry fails the gate, a broken API path fails the gate). Measured at
wiring: osv-scanner 2.8.0 cannot parse `vcpkg.json`; the `vcpkg` OSV ecosystem — the source
Dependabot's vcpkg security updates use — is real (a bogus ecosystem is rejected) but sparse
(0 records even for zlib/openssl), so green means "no known record", not "proven clean", and
the gate tightens by itself as the source populates. Dependabot (vcpkg support since 2025-08)
was evaluated and not adopted: its version-update PRs would churn the deliberately pinned
baselines, and the check belongs in the local-and-CI lint gate.

### Rules for planning and for estimator work

- **Adoption criterion.** A technique may affect the converging path only when its
  contribution vanishes as the sample or frame count grows, or when it lives in a
  real-time-only layer that is bypassed in capture mode. Anything else is rejected from
  the converging path.
- **One slot, one technique.** Where several papers target the same slot, one is
  tracked and the others are dropped. No opt-in alternatives, no low-end tiers.
- **Measured before adopted.** A technique needs a measured benefit on the family's own
  scenes before it is kept. A technique that was measured and not adopted (section 5)
  is not tried again unless its revisit trigger fires.
- **The estimator is converted or reverted in one verified change.** A half-converted
  shared estimator leaves both renderers broken.
- **Before the first code change of an estimator feature**, record the baseline commit,
  the exact build, test and render commands, the numeric tolerances, the fixed seeds
  and the scope. Verify with kernel tests for solver arithmetic, independent analytic
  references for radiometry and ordinary scene captures for regression. The agreement
  of the two renderers is a consumer check, not an independent oracle.
- **Equal-time comparison.** A sampling improvement is claimed only when the error is
  lower at equal wall time. Wall times within the 5 percent timing tolerance count as a
  tie, and a tie is reported as a tie.
- **Galleries after an estimator change.** When the estimator or the BSDF changes, the
  README galleries of both renderers are rendered again. Each new image is compared
  with the committed one: it is byte-identical, pixel-identical, or it differs at
  speckle level with a mean difference of at most 0.07/255 per image (the last accepted
  refresh measured at most 0.0222/255).
- **Stop conditions** for estimator work: an analytic root or energy fails; ownership or
  support cannot be resolved; reciprocal tails are uncontrolled or the budget policy is
  biased; no independent reference exists; or the cost is impractical after the verified
  simple case. Then keep the last verified commit, record the evidence and present the
  blocker. The answer is never a clamp, a changed BSDF, a looser tolerance or a hidden
  failure.
- **Layering of new features.** A scene feature (hierarchy, animation, deformations)
  starts with the format and the evaluation in Aether; Harmonia conveys the evaluated
  data to the renderers (section 6).
- **Refactoring.** One technique per change, compiled and tested after each. The
  report-only indicators of `tools/check_arch.py` are the progress meter, and a source
  file of 1000 lines or more fails the check. The modules `harmonia` (the shared
  vocabulary) and `app` (the host) are hubs by design.
- **Excluded:** neural network techniques, which need training (section 5.6). Also a
  second rendering API or an interoperability layer (ANARI, code generation for other
  APIs): a second API would be the largest fallback of all. It is reopened only with a
  concrete consumer.
- **Optional tooling**, adopted when a need appears: fuzzing of Aether's parsers,
  Doxygen, a license scanner over vendored code, a Markdown style checker, a PowerShell
  script analyzer.

### Conventions of the quality tracks

- OpenPBR formulas and parameters are mandatory for every BSDF change. MaterialX is the
  reference implementation.
- Conformance to OpenPBR 1.1.2 is reached by implementing established algorithms and
  proven approximations. Verifying a single formula against MaterialX is not a work
  item; such drift shows up in the parity check.
- A newer technique replaces the older one; the old code is deleted, not kept alongside.
  Papers are reference links only; no PDF is redistributed
  ([papers/README.md](papers/README.md)).

### Documentation and architecture findings (2026-12-30)


Collected while the documentation was consolidated (commits slang-math `0bcad3d`, Aether
`75ed897`, Harmonia `474d215`, Hyperion `f1aa0b3`, Theia `faf7513`, pushed): Harmonia's
`ARCHITECTURE.md` now describes the whole engine top-down (system architecture, software
architecture, detailed design; static and dynamic views, Mermaid v13 grid layouts) and the other
repositories keep only their dedicated part. Every issue found on the way is listed here and
**none was fixed**; a row leaves the table when its change is verified. Paths are relative to the
repository named in the first column.

**What keeps the architecture as written.** Three checks hold it: the module contract
(`tools/check_arch.py`, which compares the `arch` block and the generated diagrams with the
include graph), the documentation gate (`tools/check_docs_refs.py --strict`, which fails on a
link or a path that stops resolving) and the Mermaid v13 harness that parses, renders and
screenshots every diagram (A19). The architecture can therefore not drift from the code at the
module level: an include that the contract does not declare fails the check, and a change to
the architecture goes through the contract first. Since the engines were shared (2026-12-31:
vendored in every repository, `test_arch` and `test_docs_refs` registered in every checkout and
run by the CI lint job, `test_dead` where the sibling checkouts exist), the first two checks run
everywhere; the harness is the one that still lives outside the repositories. Run it before
every commit that touches a diagram.

**Dependencies.** The `Depends on` column names the rows that must be verified first;
`independent` means the row can start now. The resulting order of work, so that the next session
can fix this in a structured way:

1. **Enforce the contract in the build, fix the two likely bugs:** A1, then A9 and A12, then A7.
2. **One style for links, one home per statement:** the one-number-one-file rule (A18, adopted; audit is a release step)
   (the audit can be registered as a release gate now that the engines are shared), which
   closes the B rows.
3. **Hygiene sweep, one family-wide change:** A17, A21 (parser warning), A23, C2, C3 (A3, A5, A6, A8, A10, A11, A14, A15, A22 done).
4. **Memory and size:** C1 after A12 (the same release point); A13 before the next feature lands
   in the two files.

Rows that change several repositories are committed per repository in the release order
slang-math, Aether, Harmonia, Hyperion and Theia; a `GIT_TAG` pin moves only in a release commit.

**A. Architecture and tooling improvements**

| # | Where | Finding | Proposed change | Depends on |
|---|-------|---------|-----------------|------------|
| A1 | Harmonia `CMakeLists.txt` | `harmonia_passes` bundles the three contract modules `renderer`, `pipeline`, `presentation` into one static library, although the contract declares them as siblings without an edge; `check_arch` sees the include graph, the link does not (every other module and every Theia/Hyperion module is its own target) | One target per module, linked along the declared edges; keep `harmonia::passes` as an interface alias that groups them, so the renderers' links do not change | independent; the CI lint job verifies it on every push |
| A7 | Harmonia | Renderer-specific strings inside the shared library: the debug name `hyperion.rtPipeline` in `src/harmonia/renderer/Pipeline.cpp:205`; the `--time-samples` error names `--offscreen-frames`, a Theia flag, in a message Hyperion users see (was `AppOffscreen.cpp:421-422`, now in `RenderSessionCapture.cpp`) | Neutral names | independent; after A1 and A9 in the order above |
| A9 | A9 | Harmonia | `HARMONIA_GPU_LOW_PRIORITY=0` was honored for the queue priorities but not for the WDDM GPU process class under `courteous` (**closed 2027-01-01** by R7, Harmonia `920ae5c`: one resolved value drives both; `courteous` + `HARMONIA_GPU_LOW_PRIORITY=0` turns both off, covered by the resolver test) | — | — | — |
| A12 | A12 | Hyperion | `PhotonSources.cpp` parity-cast against `mesh->data()` at run time, so Hyperion kept every static build input for the lifetime of the scene (**closed 2027-01-01** by R5, Hyperion `98f508a`; measurements in the R5 row) | — | — | — |
| A13 | Theia | Two files sit at the 1000-line gate: `src/demo/Application.cpp` (986) and `src/theia/pipelines/ForwardRendererPipelines.cpp` (992) | Split along a responsibility before the next feature lands there | independent; before the next feature in these files |
| A17 | all five | Stale code comments that the documentation echoed: Aether `SceneParser.hpp:23-26,42,156`, `MaterialLibrary.hpp:32,52-57`, `OpacityMicromap.hpp:70`, `omm_bake.py:2,1168`; Theia `ForwardRenderer.hpp:148`, `Application.hpp:216`, `GiPass.hpp:161-162`, `forward_render.frag.slang:3`, `gi.comp.slang:20`; Harmonia `SceneLoader.hpp:44,50`; Hyperion `CMakeLists.txt:229`; slang-math `CMakeLists.txt:17-19,217`, `build.yml:141-145,170-171`; Harmonia `build.yml:75` (mojibake) | Fix the comments with the next change to each file | independent |
| A21 | Aether | The 109 tracked `probe_*` scenes carried the misspelled key `tonomapper`, which `SceneParser.cpp` ignores silently; fixed 2026-12-31 (Aether commit "Select ACES …": key corrected in the generator and in exactly the 109 scenes, one line each). **Open remainder:** the parser accepts unknown keys in `[tonemap]` without a warning; add one (a typo in a settings key must not be silent) | Parser warning for unknown keys in `[tonemap]` with a test | — | none |
| A23 | Harmonia | Since package G no shader of any renderer reads `GpuVertex::tangentX/Y/Z` or `bitangentSign` (`SceneLoader` still writes zeros/1 into every vertex, 16 bytes per vertex); the tangent is derived per hit from position and UV | Remove the four fields from `GpuVertex` (`GpuTypes.hpp`, `gpu_types.slang`, the 48-byte assert) and their writers, or document why they stay; measure the vertex-buffer saving on a large scene | G | none (dead data) |
| A24 | A24 | Harmonia | A `[render] reference` preset was resolved against the scene directory only (the loader) and silently skipped (the reader), so a scene outside the assets root rendered without the preset's settings and logged `malformed render preset reference` (**closed 2027-01-01** with A31, Aether `e08fb44`, Harmonia `3005187`): one search order in the reader (scene directory, then the assets directory), README states it. Proof with the real binaries: an exported scene in a fresh temp directory runs at the preset's 64 spp / depth 8 (bit-identical to an explicit `--spp 64 --depth 8` run, max pixel diff 0.0; against `--depth 2` 54984 pixels differ as the negative control; 0 warnings) | — | — | — | — |
| A25 | Harmonia | The box projection switches on the object-space geometric normal; Cycles reads the shading normal before bump (`sd->N`). Identical on flat meshes; differs only in the switch zones of smooth-shaded meshes | Pass the pre-bump shading normal into `TextureCoordinates` for the switch, or document the limit in the README (done) and leave it | T5b | smooth meshes with a box projection only |
| A26 | Theia, Harmonia | Driver JIT cliff (pre-existing, measured by T5b): a fresh `theia.gi` pipeline creation takes 512 s with the T5b module (T1 module 1.1 s; HEAD ~400 s cold) against the 600 s fail-closed bound; select-based forms of the projection code exceed it, a `step`/`lerp` form stays 88 s under it. Module size is +0.19 %, so the construct mix triggers it. A fresh cache on a slower machine fails closed | Find the construct that trips the driver's optimizer (bisect the GI kernel's inlined module set with timed creations), keep it out of `theia.gi` or evaluate projections in a pre-pass; until then the creation bound must have margin (R9) and the pipeline cache makes it a first-launch cost only | R9 | none (timing only) |
| A27 | A27 | Harmonia | A transient `vkCreatePipelineBinariesKHR` failure made `core/PipelineBinaryCache` delete a warm cache entry, so one driver hiccup cost the cached `theia.gi` blob and the next launch paid the ~8.5 min cold JIT (**closed 2027-01-01** with R8, Harmonia `920ae5c`: the same entry is retried once and deleted only when the second attempt fails too; decision table in `test_pipeline_binary_cache_policy.cpp`) | — | — | — |
| A28 | this machine | Under a 1.3 GiB process-commit job limit the display driver aborted Theia during `theia.gi` creation with `LLVM ERROR: out of memory` (exit `0xC0000409`): a crash inside the driver that no `bad_alloc` handler can catch. The host-commit guard (R1) warns before a load when the machine is short of commit; it cannot protect the driver's own JIT | Record as a known limit; the driver JIT's memory need is part of the A26 investigation | A26 | — |
| A29 | all five | CI's cppcheck command named no include root, so cppcheck resolved none of the project's own includes; a macro defined in a header (`HARMONIA_CORE_ENV_ONCE` of R9, used in `app/IFrameCompletion.hpp`) was reported as `unknownMacro`, an `error` that fails the lint job. Found by the S1/S4 package's local cppcheck run (**closed 2027-01-01**: `-I src` (`-I include` for slang-math) in the five workflows, verified locally with CI's exact command - 0 error lines in all five; `IFrameCompletion.hpp` includes `EnvBounds.hpp` itself; the CI run can only be validated by a push) | — | — | — |
| A30 | Aether | `aether` linked toml++ `PRIVATE` although three public headers of its reader layer include it (`format/SceneParser.hpp`, `SceneAnimator.hpp`, `MaterialKwTables.hpp`, `toml_readers.hpp`), so a consumer of that layer had to add the link itself (found by S2). **Closed 2027-01-01**, Aether `e278c57`: the dependency is `PUBLIC`; Harmonia's workaround and two stale toml++ links of `scene_rt` and `app` are gone | — | — | — |
| A31 | A31 | Harmonia | `scene/SceneLoader.cpp` re-parsed the scene TOML itself for `[render]` toggles and presets (**closed 2027-01-01**, Aether `e08fb44`, Harmonia `3005187`): the loader's TOML code is deleted (891 lines, was 944), `harmonia_scene` no longer links toml++; `SceneDesc::renderStages` carries the toggles as data and `SceneDesc::postTonemapRenderer` carries `[post_tonemap]`, both read by Aether's reader; the reader searches `reference` in the scene directory then the assets directory (`SceneParser::parse(path, assetsDir, errorMessage)` and `ISceneReader::readScene(path, assetsDir, errorMessage)`) and **refuses** a missing, malformed or non-string reference with an exact message (no silent fallback); `aether-validate --assets DIR` takes the assets directory; `SceneSettings.cpp` split out of `SceneParser.cpp` to stay under the 1000-line gate. Receipts: 7 Aether tests, 1 port differential, 4 loader/capture tests (refusal writes no files). Evidence: Harmonia 580 (579 + 1 skip), Aether 240, Hyperion 36, Theia 112, parity 15/15 identical; `feature_matrix` green-screen request now honored in the window (offscreen `--output` draws no overlay by design - README states it) | — | — | — | — |
| A32 | tools (`check_dead`, all five) | `check_dead` 1.1.2 stored lowercased paths (`scan_files`) and opened `repo / f` with them, so on a case-sensitive filesystem every path with an uppercase letter failed to open (`except OSError` swallowed it) and its include edges were never recorded: Aether's CI on `ubuntu-26.04` failed `test_dead` with false orphans (`materialdesc.hpp`, `scenesettings.hpp`, `animationpose.hpp`, `toml_readers.hpp`, …). `cmake_mentions` also searched a lowercased filename case-sensitively in `CMakeLists.txt` (masked on Windows by `compile_commands.json`). **Closed 2027-01-01** (engine 1.1.3 vendored identically in all five, `Harmonia 3c08569`, `Aether 4597ee9`): real-case paths for `open` and CMake text, lowercase only at comparison keys, exceptions and family matching; new `tools/test_check_dead.py` registered as `test_check_dead` (label `analysis`) with a case-sensitive `open` simulation on Windows (fail-before 6 failed, after 6 pass), README/AGENTS test counts updated | — | — | — | — |
| A33 | tools (`check_seams`, all five) | Theia's and Hyperion's CI lint jobs check Harmonia out into a `Harmonia/` folder inside the repository root (the vcpkg-advisories step needs it); `check_seams --repo .` walked into that sibling checkout and judged Harmonia's sources by the renderer's contract: 51 false findings on `main`, while the same gate was clean locally (no such folder). Builds were green on both OSes. **Closed 2027-01-02** (engine 1.0.1 vendored identically: a directory with its own `.git` - file or directory - is another repository and never this repository's seam; three receipts in `tools/test_check_seams.py` that fail on the old engine; the CI layout reproduced locally: old 1 finding, new clean; `Harmonia b4e9488`, `Aether df8528e`, `slang-math 8cb147d`, `Theia 3d36acd`, `Hyperion be0ba09`); all five `main` CI runs green afterwards and the temporary verification branches are deleted | — | — | — | — |
Another agent works on this machine: its builds, tests and renders compete with the engine for
CPU, GPU and memory. A read-only audit (report in the work directory,
`robustness_audit_20261231/robustness_audit_report.md`) inventoried every load-related mechanism
and traced the failure paths. **None of the improvements below changes an image**; each carries
the test that proves it. Items are committed after the OpenPBR engine package, which owns the
build directories and the GPU until its parity run is done.

**What exists today.** GPU queue priority and WDDM process class, the duty-cycle sleep, the CPU
below-normal class, the device-memory budget guard and advisory, and the VMA report all apply to
**captures only**; the window has the present-mode pacing and a budget refresh that nothing reads.
Scene load has no guard at all. The engine itself is single-threaded at run time; the heavy CPU
loads are the build (one `slangc` per entry, no job pool) and `tools/check_tidy.py` (18 jobs here).

**Failure classes found (code evidence in the report):**

| Class | Today | Item |
|-------|-------|------|
| Host allocation failure (`std::bad_alloc`) | uncaught, `std::terminate`; commit limit 36.9 GiB with about 22 GiB taken by other software, one Playground capture commits about 9.7 GiB | R1 |
| Endless waits | Hyperion's frame drain has no deadline (Theia's has 60 s); `waitDeviceQuiescent` retries forever on a persistent error; a minimized window spins at 100 % CPU | R2 |
| Logged, but the frame continues | TLAS refit and deform-pass failures (stale TLAS, wrong pixels in a capture), HDR image failure on resize, renderer resize failure, acquire/present errors other than OUT_OF_DATE | R3 |
| Foreign GPU memory | the capture advisory counts total heap usage, so the engine's own WARNING fails `check_vulkan_validation.py` when another process holds VRAM; nothing in the window or at load looks at the budget; no own/foreign split | R4, R8 |
| Host copies | Hyperion never releases the static host arrays and keeps a second GPU copy of static geometry (Theia releases both) | R5 |
| Fixed bounds under load | one-shot 60 s, pipeline creation 600 s (equal to the validation tool's timeout), gtest discovery 5 s (the documented flake), `render_and_validate.py` without a timeout | R6, R8 |

**Items (size S/M; dependencies in the last column):**

| # | Item | Knobs (defaults) | Proof | Depends on |
|---|------|------------------|-------|------------|
| R1 | **done 2027-01-01** (Harmonia `fc92f14`, Hyperion `f0a2317`, Theia `0003ba7`): `main()` catches `std::bad_alloc` → one ERROR line with the commit numbers, exit code **3** (distinct from the CLI error 2); host-commit guard (`HARMONIA_HOST_BUDGET_MIB` 12288, `HARMONIA_HOST_COMMIT_FLOOR_MIB` 2048, `HARMONIA_FAIL_OVER_HOST_BUDGET`) before the load and before the large allocations; proven with a real `bad_alloc` under a 1 GiB job limit (exit 3, no files) and a refusal before any allocation
| R2 | **done 2027-01-01** (Harmonia `fc92f14`, Hyperion `f0a2317`, Theia `0003ba7`): suspended window sleeps 16 ms; `waitDeviceQuiescent` backs off (1 ms doubling to 100 ms) up to `HARMONIA_QUIESCE_TIMEOUT_S`; a shared drain deadline `HARMONIA_DRAIN_DEADLINE_S` fails a never-ready producer with `VK_TIMEOUT` (GPU test: 3200 continuations at a 300 ms deadline)
| R3 | **done 2027-01-01** (Harmonia `fc92f14`, Hyperion `f0a2317`, Theia `0003ba7`): deform, TLAS-refit and render failures latch through `captureDiagnosticError()`; acquire/present errors other than OUT_OF_DATE/SUBOPTIMAL stop the loop; `IRenderer::onResize` returns a result and `handleResize` stops on any failure; fault-injected tests for resize, acquire and present (one present, no flood)
| R4 | **done 2027-01-01** (Harmonia `fc92f14`, Hyperion `f0a2317`, Theia `0003ba7`): `core/MemoryBudget`: `HARMONIA_BUDGET_GUARD_SCOPE` = off | capture (default) | always; own/foreign split of the heap usage and `HARMONIA_FOREIGN_PRESSURE_WARN_MIB` (1536), both advisories prefixed `memory pressure:`; the default scope changes nothing for anyone (parity identical)
| R5 | Hyperion releases static build inputs (**done 2027-01-01**, Hyperion `98f508a`): the source-medium containment runs during the build while the host arrays exist; `Scene::finishBuild` releases the host arrays and the static mesh-local buffers after the TLAS build (`HYPERION_STATIC_HOST_MESH_DATA`, `HYPERION_STATIC_MESH_LOCAL_BUFFERS`, both release by default; dynamic meshes keep theirs for the refit). Gallery 36/36 byte-identical (HEAD binaries before, new after; three scenes re-rendered with the final binaries, identical); Playground scissorsmug at the VMA report: working set 1785 → 1050 MiB, private 7859 → 6710 MiB, device bytes 5612 → 4899 MiB; `keep` reproduces HEAD | `HYPERION_STATIC_HOST_MESH_DATA`, `HYPERION_STATIC_MESH_LOCAL_BUFFERS` | 36 gallery PNGs (GPU), `RtFixture.Scene_StaticBuildReleasesMeshLocalInputsAndHostArrays` | — | —
| R6 | CPU headroom (**done 2027-01-01**, Harmonia `920ae5c`, Theia `82260ce`, Hyperion `98f508a`, Aether `a9357c0`, slang-math `b05d0fa`): `core/HostThreads` (default max(1, min(cores/2, 8)) = 8 here), applied once through `scene::configureImageIoThreads` (`OIIO::attribute("threads")`); the tidy lane defaults to min(cpu − 2, cap) = 8 instead of 18 in all five repos; `win-shared` presets (compile pool 8, link 2, `slangc` in the pool) in every repository, verified by configuring Harmonia and Aether into a scratch directory | `HARMONIA_CPU_THREADS` (min(cores/2, 8)) | `test_host_threads.cpp` (default, parser, OIIO read-back); `test_tidy` in all five | — | —
| R7 | A `shared` machine profile (**done 2027-01-01**, Harmonia `920ae5c`): `core/MachineProfile` resolves profile + explicit variables with a per-field source, one INFO line at startup; `shared` sets courteous GPU queue priority and WDDM class, the below-normal CPU class also in the interactive window, guard scope `always`, the foreign-pressure warning, the thread cap and the host-commit warning; every explicit variable wins (log line shows `(HARMONIA_…)`). Images byte-identical across default, `shared`, `shared` + explicit scope (both renderers). Closes A9 | `HARMONIA_GPU_THROTTLE_PROFILE=shared` | `test_machine_profile.cpp` (10); functional proofs in both renderers | R4, R6 | —
| R8 | Tools under load (**done 2027-01-01**): the validation gate classifies the two machine advisories as non-failing and derives its timeout from the creation bound plus 60 s; `render_and_validate.py` has a per-process `--timeout` (1800 s; a timeout is a clean exit 1); `DISCOVERY_TIMEOUT 60` on every `gtest_discover_tests` (Harmonia 4, Theia 1, Hyperion 3, Aether 1, slang-math 1) and `TIMEOUT 3600` on the suites that lacked one; the tidy default follows the thread cap (R6); the pipeline cache writes atomically and retries a warm entry once before deleting it (A27; a first `FileRenameInfoEx` draft without a terminating `WCHAR` was caught by the two-writer test and fixed before the commit) | `OFFSCREEN_TIMEOUT_S`, `--timeout` | `test_check_vulkan_validation.py`, `test_atomic_file.cpp`, `test_pipeline_binary_cache_policy.cpp` | R6 | —

Order: R1–R9 done (2027-01-01); the robustness section is closed except the three measured limits A26 (GI JIT cliff), A25 and A28 (driver abort under a job limit). The seam work follows: S1 + S4 → S2 → S3.

### OpenPBR first-class pipeline: Blender 5.4 → Aether → engine (2026-12-31)

Blender 5.4 supports OpenPBR natively (`ShaderNodeBsdfOpenPBR`: the 41 OpenPBR 1.1.2 inputs, no
factor sub-sockets in build c90c5498ec8d) and is the first-class authoring tool. A read-only audit
of the whole chain (report in the work directory, `openpbr_pipeline_audit_20261231/report.md`)
found: all 41 values are in the format and used by the engine, but only 17 inputs plus `map_orm`
had a map key (23 texturable inputs could not be textured at all); the exporter silently dropped
texture settings it could not hold; Theia's forward pass ignored the coat-normal and tangent
maps that its GI pass and Hyperion apply.

**Done or in flight (2026-12-31):**

| Package | Content | Proof |
|---------|---------|-------|
| P1 exporter (Aether `17de492`) | every setting Aether cannot hold is refused with a message that names node and setting, or reported: texture transforms, projection, wrap, filter, layers, a named UV on a Normal Map node, the DirectX convention, sRGB images on data maps, material state (blended alpha, backface culling, displacement, thickness), volume/displacement/thickness outputs; reroutes followed; only used slots inspected; material `description` exported; `<scene>.materials.report.json`; probe for future factor sub-sockets | headless Blender tests, fail-before/pass-after 2/22 → 23/23 |
| P2.1/P2.5 format (Aether `17de492`) | `map_<input>` for the 23 texturable inputs with their colourspace keys; gamut validation covers every colour map | parser tests (+7), table tests (186 checks), Aether ctest 222/222 |
| P3.1/P3.2 engine (Harmonia `0cc71ff`) | new `GpuMaterial` texture slots (496 bytes, slots 0-40) (the 18 existing indices unchanged), `surface.slang` samples every map with the OpenPBR unit conversion for mapped lengths | layout tests, component tests, Harmonia 473/473, Hyperion 26/26, Theia 108/108, parity 15/15 |
| P3.3/P3.4 Theia forward (package G, Theia `613a920`) | coat-normal and tangent maps in the forward pass, as GI and Hyperion do | parity 15/15, validation gate, analytic-light proof | coat-normal and tangent maps in the forward pass, as GI and Hyperion do | parity, validation gate |
| T2 DirectX normal maps (Aether `17de492`) | the green channel flipped exactly into `<stem>_opengl.<ext>` for 8-bit PNG and float EXR; 16-bit PNG refused because Blender's writer corrupts it in this build; OpenGL maps copied byte-identical | 650 headless checks, per-pixel oracle |

**Next packages — features instead of warnings (owner decision 2026-12-31; named UV maps and a
second UV set are not planned).** Texture metadata is format-level, like the coloursspace key,
so OpenPBR Surface stays verbatim. The key names are fixed here so that the format, the engine
and the exporter are built against one contract:

| Metadata (per `map_<input>`) | Keys and values | Defaults |
|---|---|---|
| UV transform, Blender Mapping semantics (`p' = translation + Rot(rotation) * (scale * p)`) | `<map>_uv_scale = [sx, sy]`, `<map>_uv_rotation = <degrees>`, `<map>_uv_translation = [tx, ty]` | `[1, 1]`, `0`, `[0, 0]` |
| Wrap mode per axis | `<map>_wrap_u`, `<map>_wrap_v` in `repeat`, `clamp`, `border`, `mirror` | `repeat` |
| Filter | `<map>_filter` in `linear`, `nearest` | `linear` |
| Projection (object space of the instance) | `<map>_projection` in `uv`, `box`, `sphere`, `tube` | `uv` |
| Material metadata | `tags = [...]` next to `description` | none |

| # | Package | Content | Size | Depends on | Images of existing scenes |
|---|---------|---------|------|------------|---------------------------|
| T1 | Texture metadata: format + engine (**done 2026-12-31**: Aether `f7008d9`, Harmonia `15e2d06`, Hyperion `07bcb75`, Theia; `GpuTextureMeta` table per (material, slot) with the UV transform and the projection, 0 bytes for existing scenes, `sizeof(GpuMaterial)` stays 496; `scene::SamplerCache` with one `VkSampler` per wrap/filter; Aether 237/237, Harmonia 488/488, Hyperion 27/27, Theia 108/108, parity 15/15, functional proof with both renderers agreeing) | the keys above in `MaterialKwTables.hpp`, `MaterialDesc.hpp` (`TextureRef`), `MaterialLibrary.cpp`, `tools/scene_to_aether/openpbr.py` and the shared library writer; Harmonia: a sampler cache in `scene/Texture.cpp`, the sampler index packed into the high bits of the texture index, the UV transform and the projections in `shaders/surface.slang` | M | P2.1/P3.1/P3.2 (same files and slots) | unchanged (identity, REPEAT, linear, uv defaults); parity 15/15 plus a new textured test scene |
| T5 | Projection modes (**implemented 2026-12-31** with T1, but with Aether's own definitions; correction **T5b** below is open: Blender's source (`map_to_sphere`/`map_to_tube` in `util/math_float3.h`, EEVEE's GLSL) remaps the coordinate with `texco_remap_square` (centre at object-space (0.5, 0.5, 0.5)) and takes u = (1 − atan2(x, y)/π)/2, a quarter turn from Aether's u, with other tube v spans; box blends three colour samples and switches hard at `projection_blend = 0` where Aether blends UVs. The exporter therefore reports every projection as an approximation today) | M–L | T1 | unchanged until a scene uses a projection; proven with the T1 proof scene |
| T5b | Projections match Blender (**done 2027-01-01**, Harmonia `2906320`, Aether `029625d`): Blender's math read at the pinned build (`texco_remap_square` inside the Image Texture node for sphere and tube only; `map_to_sphere`/`map_to_tube`; box = hard switch at the default `projection_blend = 0`, X/Y/Z order, Blender's plane lookups), rewritten in Aether axes; verified by Blender CPU renders as the oracle (160/160 probes from the transcribed formulas, 256/256 engine probes through the real exporter on Blender's texel), Harmonia 490/490, Aether 238/238, Hyperion 28/28, Theia 109/109, parity 15/15, the asymmetric proof changes only the box third and identically in both renderers. A non-default `projection_blend` is refused with the source-backed reason. Known limits: the box switch uses the geometric normal where Cycles uses the pre-bump shading normal (differs only on smooth meshes, A25); `nearest` at an exact tile seam takes the other edge row (documented) | M | T1, T5, G | changed only where a projection is used | Replace Aether's definitions by Blender's source-verified math (sphere, tube, box with its hard switch) in the Aether README, `shaders/surface.slang` and the Python oracle, so that the exporter exports a projection exactly and drops the approximation entry; both renderers agree through the shared module | M | T1, T5, G (shared surface module) | unchanged until a scene uses a projection; proven with the T1 proof scene and a Blender-side oracle |
 exact conversion in the exporter's copy step: the green channel is flipped, the converted file is written next to the original and recorded in the report; OpenGL maps are copied untouched | S | — (exporter only) | unchanged |
| T3 | Material `tags` and the shared writer (**done 2026-12-31**, Aether `f7008d9`) | `tags` in `MaterialDesc`, written by the shared `write_material_library` together with `description`; the exporter writes both and drops its local writer | S | P2.1 (same files) | unchanged |
| E2 | Exporter maps the settings 1:1 (**done 2026-12-31**, Aether `a3369c5`: `texture_mapping` and Mapping nodes folded exactly or refused, `extension` → wrap on both axes, `interpolation` → filter with Cubic/Smart reported as approximations, `projection` with `Texture Coordinate.Object`, `tags` through the shared writer; the V-flip conversion `uv_rotation = −θ`, `uv_translation = [tx − sy·sin θ, 1 − ty − sy·cos θ]` proven by a mathutils oracle over 10 transforms × 81 points; 2135 headless checks, fail-before 320 failed sections on HEAD) | `texture_mapping` and a Mapping node folded into one transform (a composition that is not a scale-rotation-translation triple is refused with its reason), `extension` → wrap modes, `interpolation` → filter (Cubic and Smart exported as linear and reported as an approximation), `Texture Coordinate` Object output → projection; every conversion (V flip of the OBJ export, Y-up) proven by a UV point that lands on the same texel in Blender and in Aether; the refusals of P1.2 become exports | M | T1, T5, T3 (the keys must parse and the shared writer must accept them) | unchanged for scenes without the settings |
| G | Theia forward pass (**done 2027-01-01**, Theia `613a920`: one call to the shared `applyOpenPbrTextureMaps` for all 41 slots, the UV transforms and the projections through the per-texture combined samplers; coat frame from slots 4/5/6; object-space position as a varying and the object-space face normal from derivatives, proven by a GPU probe test incl. a mirroring transform; suite 109/109, parity 15/15 identical to the previous run; the decisive proof under analytic light: Theia's metadata scene now changes like Hyperion's (box 2.0088 vs 2.0803, UV transform 0.5854 vs 0.6068 per frame third; before 0.51 / 0.17), Hyperion vs Theia on that scene 0.710 → 0.072 mean, SSIM 0.9017 → 0.99825) | M | T1, T5 (Harmonia side) | changed only where coat-normal/tangent maps or metadata are used | coat-normal and tangent maps (P3.4), the new maps (P3.3), the UV transform, the projections and the per-map samplers in `forward_render.frag.slang`, so direct lighting under analytic lights agrees with GI and Hyperion | M | T1, T5 ( Harmonia side) | changed only for scenes with coat-normal/tangent maps or the new settings; parity and the validation gate |
| R | Robustness items R1–R9 above | see the robustness section | S–M | after G: the build directories and the GPU are free | unchanged |

Two latent defects the T1 package exposed and fixed: `renderer/Descriptors.cpp` hard-coded a
binding count of 11 (Hyperion's `CaptureHaze` caught it; now derived from the layout), and the metadata
table lacked `VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT` (found by the proof render's validation log,
which the ctest suites cannot see; a test now runs that path).

Order: P2.1/P3.x, T1, T5, T3, E2, G, T5b done → R. T2 needs nothing and starts now.

Reported, not implemented, because they are not OpenPBR Surface: blended or clipped alpha with
a threshold (OpenPBR resolves `geometry_opacity` stochastically), backface culling and
double-sided (a path tracer shades both sides), displacement and volume graphs, EEVEE thickness
and refraction depth, a named UV map on an image or Normal Map node (single UV set). The
refusals and warnings stay as the safety net for everything a package does not cover.

### The two major interfaces: seam work (2026-12-31)

The architecture designs two seams on purpose ([Harmonia `ARCHITECTURE.md`, The two major
interfaces](ARCHITECTURE.md#the-two-major-interfaces)): the scene description interface (Aether
today; OpenUSD or glTF would be another reader of the same description model) and the render
interface (the windowed `App` today; a Hydra render delegate or an ANARI device would be another
host on the same contracts). No standard or API is added; these items make the seams real.

| # | Item | What is not clean today | Change | Depends on | Images |
|---|------|-------------------------|--------|------------|--------|
| S1 | Renderers include no format library (**done 2027-01-01**, Aether `f2c5227`, Harmonia `6d95d8f`, Theia `cd34274`, Hyperion `6de76c6`): `aether::SkinPose` and `aether::CameraPose` are plain data of `aether::types` (`src/aether/types/AnimationPose.hpp`, moved verbatim, no caller changed); Harmonia's `SceneBase.hpp` and `CameraAssembly.hpp` include the plain-data layer only; `SceneBase::evaluatedCameraPose()` owns the evaluation and both renderers call it; `forbidden: aether` in both renderer contracts; Theia's `GiPass.hpp` already read its deadline through `core::envSeconds` (R9). Evidence: Harmonia 556/556 (+3 receipts for the new method), Hyperion 36/36, Theia 112/112, Aether 233/233, parity 15/15 identical; negative controls - an `aether/` include in Theia fails `check_seams` and `check_arch`, an `aether/format` include in a Harmonia header fails `check_seams` | S4 | none (same evaluation, new owner)
| S2 | Reader interface at the import port (**done 2027-01-01**, Harmonia `da5928e`, Hyperion `082513a`, Aether `e278c57`): the module `harmonia::scene_reader` (own layer between `rt` and `scene`) holds `ISceneReader` (7 methods: scene text in both forms, OBJ, opacity micromap, material library, the two vertex-count validators) and `ISceneEvaluation` (6 methods: both `evaluate` forms, skins, morph weights, camera pose, dual quaternions), every signature mirroring its Aether function; `AetherSceneReader` is the only Harmonia file that includes `aether/format`; `SceneLoader::load`, `scene::MaterialLibrary::load` and `SceneBase` take the interfaces with process-wide defaults, so no call site changed (Theia and Hyperion: zero source changes). Evidence: 17 differential receipts (`tests/unit/test_scene_reader.cpp`, member-by-member, one identical error text per reader method) and a recording fake that proves every evaluation of `SceneBase` routes through the port; Harmonia 573/573, Hyperion 36/36, Theia 112/112, parity 15/15 identical, Hyperion's 15 captures bit-identical to the previous run; negative controls: a reader include in `scene/SceneLoader.cpp` fails `check_seams`, a `scene` include in the reader fails `check_arch`. The material library is returned as an ordered sequence because a copied hash map does not keep its iteration order on MSVC (found by the new test before it could change the engine's metadata row order) | — | `SceneReaderPort.*`, `SceneEvaluationPort.*`; the existing loader, scene and animation tests | done | none (refactor)
| S3 | Headless render session (**done 2027-01-01**, Harmonia `57dd67e`, Theia `5bd66a2`, Hyperion `2c5b7c5`): `app::RenderSession` (`src/harmonia/app/RenderSession.hpp`, `RenderSession.cpp`, `RenderSessionScene.cpp` for the scene load and the guards, `RenderSessionCapture.cpp` for the capture loop) owns the engine's frame orchestration headless - context (nullable `Desc::window`), command pool, descriptors, pipeline-binary cache, HDR and denoised images, frame slots, scene load with the host-commit and budget guards, IBL probe, scene stages, `renderSceneReferred` with the completion drain, `captureOffscreen`, `saveExr`, the one animation clock; `app::ISessionClient` carries the render-related hooks (`renderer`, `sceneBuilder`, `onInitialize`, `onSceneLoaded`, `onSceneUnload`, `offscreenFrameCount`, `sceneFrameCompletion`, `onBeforeSceneStages`, `onSceneFrameReady`); `App` keeps SDL, swapchain, the display tone mapper and present path and drives the session with itself as the client (it implements `ISessionClient` with its existing virtual hooks and forwards its protected services, so Theia, Hyperion and the five fixtures compile unchanged). `AppConfig` derives from `RenderSession::Config` and the session holds it by reference (a scene load rewrites `stages`). Proof: a window-less `RenderSession` capture is pixel-identical to the window host's (`RenderSessionHeadless.*`), the Hyperion gallery 36/36 byte-identical, parity 15/15 identical lines with Hyperion's captures bit-identical, Theia 3/3 before/after identical; Harmonia 575/575, Hyperion 36/36, Theia 112/112. Theia's `AppOffscreen` doc mentions now name `RenderSession` | R1–R3, R6, R7, S1 | `RenderSessionHeadless.*` | done | none (refactor) |
| S4 | Description and host seams only at the seam (**done 2027-01-01**, all five repositories; allow-list shrunk to the reader module with S2; seam 2 added with S3): `tools/check_seams.py` 1.0.0 with a per-repo contract `tools/check_seams.toml` (`scope` / `forbidden` include prefixes / `allowed` files / `permitted` prefixes), its receipts `tools/test_check_seams.py` (18), registered as `test_seams` and `test_check_seams` (label `analysis`) and run in the CI lint step. Rules: **seam 1** - a renderer includes no `aether/` header (tests and shaders included); Harmonia includes the reader layer only in `src/harmonia/scene_reader/*` and never in a header; Aether's plain-data layer includes nothing of its reader layer. **Seam 2** - Harmonia includes no SDL header outside the window host files (`App.hpp`, `AppDetail.hpp`) and the context (`render-interface-window`); a renderer includes the window host header (`harmonia/app/App.hpp`) only in `src/demo/Application.hpp` (`render-interface-host`). slang-math includes nothing of the family. Negative controls run in the trees and undone with hash/diff proof | — | `test_seams`, `test_check_seams` | S1–S3 | none
| S5 | Later, not scheduled | — | Hydra render delegate, ANARI device, OpenUSD and glTF readers: each is a new host or a new reader on the seams above | S1–S4 | — |
| S6 | A rasterizer as a second client of the engine (owner idea, 2027-01-01; no date) | **Ready today:** the description is free of ray tracing (`aether::types`), seam 1 holds (a renderer consumes engine types only), `scene` includes no header of `rt` (gated by `check_arch`; `rt` and `scene_rt` are the only modules that do), every module is its own static library, and Theia's forward rasterizer (task/mesh shaders, the parity-locked raster primary) is the precedent for raster passes over the shared scene. **After S3:** a rasterizer is a second `ISessionClient` of `RenderSession` - `renderer()` writing a linear scene-referred image, `sceneBuilder()` with its own GPU layout and no acceleration structures - run headless or in `App`'s window | **Not ready:** (a) the device layer requires `VK_KHR_acceleration_structure`, `ray_tracing_pipeline` and `ray_query` at context creation without a fallback (`vulkan_init/Context.cpp` ~125), so a rasterizer host needs an RT-optional device profile selected by a parameter; (b) `harmonia_scene` links `harmonia::rt` although it includes none of it - the separability is checked in the include graph, not in the link; (c) the shader set compiles every RT entry unconditionally; (d) a rasterized realization of OpenPBR Surface is renderer work (approximation or baked, stated as such - never a silent stand-in for the shared BSDF) | S3 | a rasterizer host builds, loads a manifest scene through `SceneLoader` without `rt`, and renders a frame on a device without the RT extensions (a stub or software Vulkan) |

Rule (owner, 2027-01-01): **files are read in one place, and how the current or a future renderer interprets what was read is the renderer's decision.** The place is the reader: Aether's reader layer behind `harmonia::scene_reader` (S2) for every scene-format file - scene text, presets, material libraries, OBJ, opacity micromaps - producing the description (`aether::types`) as data. The engine passes the description on; every interpretation of it (which stages a `[render]` block asks for, what `post_tonemap` means, how a material is realized) belongs to the consumer that acts on it. The loader re-reading the scene TOML (A31) is the last violation of the rule and goes next.
Order: S1–S4 done and A31 done (2027-01-01): the owner's rule holds without exception - files are read in one place (the reader), interpretation belongs to the renderer - and both seams are clean and gated by `check_seams` in every repository. What remains is the status-quo verification. S5, S6 and the non-seam findings stay for another day.

**B. Documentation drift (claim → what the code does).** All rows were fixed on 2026-12-31 with the
code verified first (B11 with the exporter package). Two audit rows were wrong: B13's "5 AOV tests" is
correct, and A20 (recorded on the way) is not a defect — the GPU dispatch implements the
`aces_1_0_sdr_video` token (`shaders/tonemap.slang`, token 4) and the capture records the scene's
tone mapper on the GPU (`app/OffscreenCapture.cpp`). The table stays empty until the next audit.

`ARCHITECTURE.md` files, that is noted.

| # | Where | Claim | Actual |
|---|-------|-------|--------|

**C. Carried over from the v1.3.0 release work**

| # | Where | Finding | Proposed change | Depends on |
|---|-------|---------|-----------------|------------|
| C1 | Theia | The static-host-data release lowers the working set after the build (`1,487.0 → 758.4 MiB`), not the peak during the build, when every mesh is uploaded and built at once | Stream the meshes through the builder or release each host array right after its BLAS | pairs with A12 (the same release point, measured the same way) |
| C2 | Aether assets | `git show HEAD:<path>` returns Git LFS pointer blobs for LFS-tracked assets, so evidence exported that way is corrupted | Export from the working tree; add the rule to the tool that packages evidence | independent |
| C3 | this machine | A driver bugcheck `0x119` occurred during earlier long GPU runs and was not reproduced in the release gates; the pagefile is 2 GB, small for peak loads | Keep unattended runs supervised; raise the pagefile | independent |
| C4 | Hyperion | The Cycles re-sweep `hyp4` has not been run since v1.2.3 (section 3); Blender 5.4 Alpha or newer is a hard requirement | Unchanged; see the open follow-ups above | unchanged |

## 4. Quality pillar

Physical correctness of the rendered image: conformance to OpenPBR, with Hyperion as the
ground truth and MaterialX as the cross-check, and the agreement of Theia with Hyperion
(section 7).

OpenPBR Surface 1.1.2 is implemented ([README: Material
model](README.md#material-model--openpbr-surface-v112)). The active conformance work is
the Shader Playground checkpoint below, followed by the future 1.2 switch-over.

### OpenPBR Shader Playground alignment — 2026-12-01 consolidated checkpoint

**Stable continuation point.** The current rendering-code checkpoint is Harmonia
`4be47c2d41889b79f57e289c09bc77f5f2117616`, Hyperion
`0793cccf420faf01a9a0467c5acc9b08d6fff14a` and Theia
`19ccd09fc4a95fae8012a4409d355a66ba69b0c2`; later documentation-only revisions do not change the
rendering code. Hyperion and Theia consume these checkouts through the local dependency overrides.
The published `v1.0.0-pre-alpha` tags remain the backup and are not moved by this campaign. The `v1.1.0-pre-alpha` tags of 2026-12-07 carry the OpenPBR 1.1.2 unit and key conformance of Aether and the shared loader.
Large scene assemblies and captures stay outside the repositories; the source DPEL revision
is `50afea120244f83294e16320f0366676fcfaed70`.

The reference pipeline is linear Rec.709 and Hable/sRGB. The native baseline used exposure
compensation +0.25 EV; a four-view fit and actual previews select the +1.25 EV candidate.
This candidate improves MAE on every native view but lowers low-sample SSIM, so it remains
a documented pipeline candidate rather than an emission fix. Source camera poses and focal
lengths are unchanged, with a common 36 mm sensor gate for the close-ups.
Authored Arnold subdivision metadata is applied during the external USD-to-OBJ assembly;
the previous exporter evaluated Blender's viewport level 1 for every mesh, while 140 source
meshes are authored at level 2. The corrected water has 27,312 triangles (was 6,828).

Verified corrections in `2adbe85`:

- Separate absolute interior IOR for coated refraction, matching Adobe Eclair's slab
  preparation, with coated and exact-tape differential tests.
- Bulk-medium entry uses the 10 µm medium epsilon, not the 1 mm surface epsilon. The latter
  skipped 4.4–9.9 authored water mean free paths before scattering began.
- Coat darkening estimates the whole base, including neutral transmission. A white-furnace
  control showed the old coated jar glass retained only RGB `(0.289, 0.392, 0.331)` of the
  background while the uncoated control was correct at 0.99963.
- Subsurface albedo inversion uses the documented Arnold/Hyperion equations 48 and 50 from
  Portsmouth/Kutz/Hill, *OpenPBR: Novel Features and Implementation Details*. Adobe Eclair's
  van de Hulst alternative is not Arnold's implementation. The change is global, not a
  water-material exception. Water-only becomes bright milky purple; the full jar/water mean
  improves from `(0.297, 0.194, 0.063)` to `(0.338, 0.220, 0.070)` in the matched preview.
- Fail-to-pass tests cover these changes. Final suites: Harmonia 332/332 (one pre-existing
  production-convergence skip), Hyperion 84/84, Theia 94/94.

Latest native 256-spp Hyperion +1.25 EV candidate comparisons use identical dimensions, no
registration and no exposure normalization. MAE improves over the +0.25 EV baseline on every
view; SSIM decreases at the current noise level and is retained rather than hidden:

| View | Native size | SSIM | MAE (1/255) |
|------|-------------|------|-------------|
| Title | 1820×1024 | 0.533560 | 22.713 |
| MeetMAT | 2880×1620 | 0.428172 | 23.731 |
| Top-down | 2880×1620 | 0.500000 | 29.474 |
| Scissors/mug | 2880×1620 | 0.598231 | 24.562 |

Fresh external-scene Theia/Hyperion EXR comparisons at 320×240 and 256 samples/frames retain the
same limits. Title's default result is mean 30.918, Rel-MSE 10.621, SSIM .552965 and histogram
.997252; classic PT has SSIM .553112. MeetMAT's default improves the old extreme firefly burden to
mean 67.953 and Rel-MSE 28.943 (previously 277.663 and 61571.04), with SSIM .385163 and histogram
.996556; classic PT gives 66.310, 205.677 and .379328. Same-budget different-seed controls give
Hyperion/Theia self-noise SSIM .634261/.626998 on Title and .446504/.427039 on MeetMAT. Averaging
the two existing seeds per renderer gives a 512-equivalent Title result that passes all four limits,
including SSIM .605351; MeetMAT reaches .434551 and remains noise-dominated. No ReSTIR or fixed
visibility defect is demonstrated by these residuals, and no tolerance is loosened.

#### Next actions, in order

1. **Exact textured/coated-glass → bulk-volume caustic transport.** The full jar still lacks
   Arnold's purple volume and submerged-brush smearing even at 8192 spp; water-only works.
   Increasing the medium cap from 256 to 4096 has negligible effect. SMS local and off are
   bit-identical here: `smsOpaqueReceiver` excludes subsurface and `smsSmoothGlass` excludes
   textured/coated casters. Extend exact light transport rather than enabling straight-through
   shadows in Hyperion. Evaluate a volumetric MNEE/SMS suffix against an unbiased light-path /
   photon proposal; the authored USD has `enableFastRefractionShadow=false`. Before code,
   record an equal-time/error plan and a simple refractive-boundary/volume-caustic oracle.
   The preferred candidate for evaluation is **progressive refractive-volume photon mapping**:
   it has no two-interface manifold restriction and naturally handles textured/coated interfaces
   and scattering volumes. A volumetric MNEE/SMS suffix remains the alternative if it provides
   better equal-time convergence. Acceptance requires convergence to the high-sample PT oracle,
   lower error at equal wall time, an explicit convergent radius schedule, no firefly clamp, no
   double-counted PT/photon path class, and a hard frame error on photon-buffer overflow. The
   completed hollow-shell fixture is the first oracle; the generic submerged-object fixture is
   retained for nested-content checks.
   **Implementation state:** `photon_types.slang`, `photon_map.slang`, `photon_source.slang`
   and focused GPU tests cover fixed-capacity storage, deterministic
   (cellHash, photonIndex, eventIndex) ordering, collision-safe gathering, HG evaluation, fixed
   emitted-count normalization, and PBRT's infinite-area `SampleLe` position/direction densities.
   Generic source tests also cover area-emitting triangles/spheres, point/spot/rolled-rect/
   directional lights, explicit CDF probabilities, and the shared textured OpenPBR EDF. Hyperion's
   opt-in slice on Hyperion main performs real mixed-source tracing, multi-scatter deposition,
   selectable unique-camera-collision gathering, and bounded resumable medium chunks. PBRT's
   DielectricBxDF also corrected the initial importance-transport assumption: only radiance carries
   `1/etap²`; the adjoint has no eta factor. The new adjoint test failed on the old values
   2.25/4.32/0.4444 and passes at 1/1.92/1. Raw photon/path counts stay on the GPU; only
   completion/error reaches the host. Hollow-shell later-split controls improve equal-time error,
   but shell-free and official-scene acceptance remain open. `medium_state.slang` adds a tested
   two-level stack and relative-IOR exit primitive, including outer-state restoration, instance-tagged
   out-of-order removal and TIR. Hyperion uses the stack only for source-containment probes; multiple
   containing media still reject. No default render path enables photons.
2. **Explain Theia's remaining difference.** First reproduce with the classic shared estimator,
   then isolate ReSTIR firefly ownership and any persistent camera/visibility bias. A Theia-only
   RGB transparent-shadow approximation is permissible only as an explicitly measured real-time
   policy; it is not the exact reference and must not hide a shared defect.
3. **Calibrate one global view transform.** MeetMAT's authored emissive head remains too dim:
   official central sRGB is about `(0.999, 0.992, 0.723)`, Hyperion `(0.636, 0.562, 0.292)`.
   Use direct-emission anchors and all four views to select one tone mapper/exposure offset;
   never tune individual lights/materials or normalize each image independently.
4. **Regenerate evidence after acceptance.** Rerender the four native views, run fresh EXR
   parity and all three suites, then regenerate both renderer galleries under the existing
   gallery contract. Keep scene-specific assembly outside the repositories and commit reusable
   tools/tests with the corresponding general implementation.

### Cycles OpenPBR raw parity (meetmat) — pre-v1.2.3 investigation log (`hyp4` open)

**Status framing:** the dated bullets below are a **historical chronological log** (December
2026), kept verbatim as a record. Their dated 'Next action' and 'not fixed yet / readout does
not exist yet' lines describe their date, not the current tree: the light-path AOV is built in
both renderers (`LIGHT_PATH_AOV_DESIGN.md`), the 2026-12-20 nook offset was traced to reference
content plus AOV routing, and v1.2.3 changed bump/terminator and AOV transport. Current parity
truth: Theia↔Hyperion manifest parity passes 15/15 at unchanged limits; Cycles parity is **not**
re-verified after v1.2.3 and awaits `hyp4` on **Blender 5.4 Alpha or newer** (section 3 table and
the post-v1.2.3 status note at the end of this subsection).

Original December 2026 opening entry (historical):

- **Defect.** Against the Blender 5.4 f93 OpenPBR reference (meetmat, 320×180 / 256spp / seed
  305419896 / depth 12, raw EXR), SSIM is 0.496163 vs the 0.6 gate. `mean_diff`, `rel_mse` and
  `lum_hist_corr` pass; SSIM alone fails. The dominant cause is a concave nook at ~0.36× Cycles
  (env-driven first bounce on the `nook→adjacent→window→env` path), plus a jar at ~0.68×.
- **Reason it is not fixed at once.** The estimator is proven unbiased (BSDF-only vs MIS agree),
  so this is a model/geometry difference on one path direction (`f_adjacent` / form factor on the
  window→nook direction), not a sampling bias. 18 mechanisms were ruled out by direct test. The
  exact sub-path needs a deterministic per-component readout that does not exist yet; noisy ON/OFF
  differencing (~20 renders) already exhausted what it can show.
- **Next action.** Build the shared **light-path AOV** (spec: `LIGHT_PATH_AOV_DESIGN.md`) in
  `path_integrator.slang` — Cycles-compatible diffuse/glossy/transmission × direct/indirect +
  environment/emit buckets, gated so the estimator stays untouched. It localizes the nook's
  `diffuse_indirect` deficit deterministically, doubles as the lobe identity NRD needs, and is the
  Theia↔Hyperion alignment readout. Then fix the localized factor in the owning shared code and
  re-measure. The SSIM threshold must be calibrated against the measured 256spp noise floor
  (two same-signal renders score 0.5758) rather than lowered by eye. Full evidence + plan:
  external `SESSION_HANDOFF_20261203.md` and `PARITY_SPECULAR_CLOSURE_AND_NOISE_CEILING_20261203.md`.
- **Update 2026-12-17 — the light-path AOV is built (core + both outputs).** `path_integrator.slang`
  tags every contribution behind `aovEnabled` (the estimator is bit-identical with it off), Hyperion
  writes `<stem>_aov.exr` via `--aov`, and Theia decomposes the shared walk into the same eight
  buckets (v1 scope: the walk's terms only — the raster base, the reservoir direct term and the
  path-reservoir candidates are v2; `LIGHT_PATH_AOV_DESIGN.md` §Theia). The `aovEnabled` push word
  rides the shader-dead `restirPtEnabled` slot (offset 216; the 256-byte block is unchanged).
  Remaining in this action: the Cycles AOV export (design doc §Note on Cycles AOVs), the
  deterministic nook readout on it, then the fix in the owning shared code and the SSIM-threshold
  calibration.
- **Update 2026-12-05 — residual localized to hard-material energy/highlight, not scene/lighting.**
  With the scene fixed (the Arnold-hidden `orangeJuice_grp` excluded from both renderers) and the
  exposure aligned at `2^1.25`, denoised Cycles↔Hyperion SSIM is **0.84–0.95** across the four
  ShaderPlayground views and the raw gap is Monte-Carlo **variance**, not bias. Two independent
  formula audits (a clean-room MaterialX-reference audit and a Cycles-kernel-source audit) plus
  controlled render experiments narrowed the remaining bias to **hard-material total-energy /
  highlight behavior**. Dominant: the **rough thin-wall glass transmission** (green bottle ~0.5× of
  Cycles) — the flipped-lobe transmission is not energy-normalized (integrates to ~0.72× its smooth-
  sheet transmittance), while Cycles (`bsdf_microfacet.h:1549-1583`) uses Smith G2 + a Kulla-Conty
  transmission-alpha remap + `energy_scale = 1/E(µ,α_t)`. Secondary findings: specular-lobe weight
  `(1−m)(1−t)` and the `(1−E[fᴿ_spec])` substrate factor on transmission, multi-scatter Fss/E sources,
  metal `base_weight` F0 placement, SSS boundary model, emission fuzz/coat attenuation, thin-film
  µm/nm units, and `subsurface_radius`/`transmission_depth` cm-vs-m units (the two unit findings
  are resolved in v1.1.0: Aether stores the OpenPBR units and the loader converts). Full prioritized
  step-by-step fix plan: external `OPENPBR_PARITY_PLAN.md` (work dir). Theia↔Hyperion mirrors the
  same hard-material gaps (4/15 manifest pass; SSIM 0.84–0.95; `hist`/`relmse` fail on metals /
  transmission / dielectrics / subsurface / emission).

**Post-v1.2.3 status note (2026-12-27):** the shared light-path AOV is built in both renderers,
and v1.2.3-pre-alpha shipped per-channel pass weights plus Cycles per-closure bump/terminator
`M_c` inside shared `evalBSDF`/`sampleBSDF`. The Cycles and Theia↔Hyperion manifest parity numbers recorded earlier in
this section (including the 2026-12-05 4/15 manifest note) and in `hyp3` predate that transport
change and are historical only — they must not be quoted as current Cycles or manifest parity
(current manifest parity is 15/15). The open re-measurement is the `hyp4` re-sweep in
section 3's post-v1.2.3 verification table (Blender 5.4-alpha, scene-referred EXRs, unchanged
manifest limits and noise-floor calibration).

### OpenPBR 1.2 switch-over

The 1.2 specification is not released yet. The delta was read against the ASWF
versioning tool (OpenPBR pull request 307). The patch release 1.1.2 and the minor release
1.2 are separate steps.

| Change in 1.2 | Consequence for this library |
|--------------|------------------------------|
| Default of `emission_weight` and `emission_luminance` moves from 0 to 1000 (issue 231) | Parser default in Aether and the energy scale of emitters |
| `transmission_scatter` changes from a coefficient to an albedo (issue 286) | The formula for the scattering coefficient of both medium walks changes (`transmissionVolumeCoeffs`) |
| `specular_weight` is decoupled from refraction (issue 247) | Dielectric specular lobe |
| New `specular_haze` and `specular_haze_spread` dual-lobe distribution (issue 254) and `specular_retroreflectivity` (issue 255) | New lobes |
| Formula fixes deferred by policy: coat darkening (253), F82 clamps (238, 256), input clamps (277) | Not applied before 1.2 |

### Evaluated and not adopted

| Candidate | Reason |
|-----------|--------|
| Reservoir-based real-time subsurface layer | No measured subsurface defect: the random-walk BSSRDF is shared with Hyperion and `shaderball_subsurface` meets the limits (mean 32.9, SSIM 0.865) |
| Upgrade of the multiple-scattering Smith compensation | No measured defect; metals and coat meet the limits |
| Glint (sparkle) estimator | No measured glint defect and no glint assets |
| Re-checking single formulas against MaterialX (extinction and phase mapping, thin-walled lobe split, Smith masking function) | Belongs to the parity check; the masking function was verified to make no difference |
| Owner-only medium-boundary rewrite for immersed objects | Rejected after the contact-scale submerged-emissive control produced the same result with the old and candidate paths; the clear-shell EXR was bit-identical. The change was reverted. The remaining jar gap is caustic sampling, not a reason to add ownership complexity without a failing oracle |

Worth knowing: bounded visible-normal sampling (Eto and Tokuyoshi 2023) for reflection
lobes replaced an earlier port that was biased by up to 35 percent at grazing angles. It is
validated by importance-sampling consistency on the real Slang shaders on GPU. Its PDF
`GGX_VNDF_PDF` is gated to the exact cap support (`o_z > -b`); without that gate the PDF
integrated to 1.008–1.048 and leaked NEE MIS weights. Solid rough refraction uses standard
unbounded Heitz 2018 VNDF (`sampleGGX_VNDF_Unbounded` / `transmissionPdf`), because bounded
VNDF's half-vector cap excludes microfacet normals that refract into valid directions
(0.1–3% of BTDF energy). The anisotropic micrograin distribution (Lucas, Ribardière and
Pacanowski 2024) is implemented in `math.slang`.

### Known limitations

| Limitation | Measured state |
|-----------|----------------|
| `--deterministic-replay` and `--rng-debug` do nothing | Both are accepted and passed to the forward shaders of Theia as flag bits; no shader reads them. Hyperion repeats a run exactly without the flag; Theia does on most scenes, but not on every scene (see the known limitations of Theia's `PLAN.md`) |
| The 8-bit capture store is not exact round-to-nearest | On the reference GPU a display value flips to the next byte about 1/32 to 2/32 of a step above the rounding boundary (measured with a sweep across the boundaries). Below a tenth of a step, so invisible; `tests/integration/test_capture_glare.cpp` allows one step of 255 |
| The haze takes its in-scattered light from the environment map | The light is the map blurred to six degrees, the sun disc included. A sun disc with a physical radiance (about 1e5 times the sky) would make everything in its direction white where haze is present. The maps in use have their sun disc clipped to a few hundred times the sky, so the model is right for them and is not ready for a calibrated sun |
| The lens glare is not a lens model | A fixed 13-tap and tent chain with a level weight of 0.8: no ghosts, no anamorphic streak, no dependence on the aperture. Its strength and threshold are set per scene |
| A textured emitter is carried by the paths that hit it | No constant radiance stands for its emission, so it has no constant-radiance next-event estimation and no synthesized light: the shared emission guard adds its emission on every path that hits it, at every depth (unbiased, usually noisier). Every emitter is a light source, as OpenPBR defines it; `emission_as_light_source`, the switch that made an emitter visible only, is not an OpenPBR input and was removed |
| Every texture map is sampled at mip level 0 | No renderer derives a level from the ray footprint in a capture: Theia's material-LOD tier, which does, is on in the interactive window only. Fine tiling detail aliases at a distance and turns into variance. A large local test scene keeps its maps low in contrast and large in tile for that reason; a level chosen from the footprint would remove the limit |

## 5. Performance pillar

Frame time in the interactive renderer and convergence speed in the offline renderer.
Techniques that affect the estimator go into the shared estimator when both renderers
benefit.

### 5.1 Performance track

Two follow-ups from the 2026-11-27 dense-scene stress test are approved for investigation:

1. **One evaluated scene per animation instant.** Theia and Hyperion called
   `SceneAnimator::evaluateCamera()` and `SceneBase::setAnimationTime()` separately, so both
   evaluated the whole Aether scene. On the local 29,775-object scene the two intervals cost
   72–98 ms and 72–82 ms respectively. Implementation is in progress: Aether reusable evaluation
   is committed (`daf4a8f`, `a452305`), and both renderers now read camera and instances from
   one scratch evaluation. Full renderer gates and before/after GPU timing are still pending.
2. **Incremental instance synchronization and TLAS input.** `setAnimationTime()` stamps every
   renderer instance; Theia then rebuilds and uploads all transforms and world bounds, and the
   shared TLAS path recreates its instance upload and scratch buffers before a synchronous
   refit. Track changed instances and retain the buffers, after logging the synchronization and
   actual refit costs separately. The measured 13–23 ms interval currently combines both, so it
   is not yet evidence for a BLAS/TLAS algorithm change.

For scale, Harmonia `d44d55a` already removed repeated ticks inside an output frame: 256
accumulation frames over eight time samples now stamp eight times, not 256, and one output frame
takes 23 s including the 12 s scene load instead of 71 s. Every time sample keeps its instants
and accumulation weight.

**Reusability acceptance.** These changes are scene-independent: no production-scene names, mesh
names, hard-coded object counts or camera paths in the implementation, and no branch keyed to a
particular scene. Correctness means exactly the same evaluated instances and camera pose at each
instant and the same exposure weights. Prove that with deterministic regression tests and
scene-referred Theia/Hyperion EXR comparisons on an existing manifest scene and an independent
animated scene; the local pier scene is a consumer test, never an input to the renderer's design.

### Confirmed stress-test audit gaps (2026-11-27)

This table records the 2026-11-27 stress-test audit items and their closing state (several
rows below are completed fixes, with remaining pending verification noted per row).
Renderer-specific rows live in [Theia PLAN.md](../Theia/PLAN.md); shared items are collected
here so no finding is lost between sessions.

| Item | State | Evidence and next action |
|------|-------|--------------------------|
| Shutter weighting when frames do not divide by time samples | Shipped | Grouping gives the first `count % timeSamples` strata one extra frame and stratum widths proportional to frame counts; documented as current behavior in [README: Animation capture](README.md#animation-capture), with the 250/8 CPU regression test and unchanged 256/8 exact divisions |
| Thin-lens depth of field | Complete | `lens_radius` and `focus_distance` are parsed and validated by Aether, carried by SceneLoader and forwarded by `src/harmonia/renderer/CameraAssembly.cpp` into camera params; Hyperion samples the lens disk and Theia raster/GI share per-pixel lens origin/direction. Dedicated 256-sample DOF comparison passes (SSIM 0.827895, Rel-MSE 0.005727, histogram correlation 0.999931 — Theia `PLAN.md` roadmap) |
| DDS block-compressed textures | Implemented and verified | DDS/DX10 BC parsing and direct per-mip hostImageCopy upload are complete, including BC7 sRGB and every mip. The final serial suite passes 306/306; the full-resolution OpenPBR title package uses the smaller PNG path by owner choice, without changing the DDS feature |
| Declared material/texture failures still published a scene | Fixed and verified | Missing libraries/textures now abort instead of publishing defaults. The final v8 package resolves all 155 references and 148 unique textures; strict library and scene validation pass |
| Tone-map push-constant ABI omitted analytic light count | Fixed and verified | The display ABI is aligned; full-resolution v8 AgX PNGs independently match their EXRs within one 8-bit level, and the final Harmonia suite passes 306/306 |
| Coat/fuzz substrate attenuation omitted transmission | Fixed and verified | Continuous/delta transmission and bulk-subsurface entry are attenuated. Full family gates pass; the final 1920×1080 OpenPBR v8 Theia/Hyperion comparison has SSIM 0.826779, Rel-MSE 0.080253 and zero diagnostics |
| Textured HDR emission and stale shader dependencies | Fixed and verified | Mapped emission luminance preserves OpenPBR's [0,∞) range as texture × authored scale. Textured emitters use unbiased BSDF-hit ownership instead of constant-radiance NEE. All Slang source roots are build dependencies, so shared module edits rebuild importing entry shaders |
| High-precision PNG/TIFF sources | Implemented in Harmonia, focused GPU verification complete | Unconverted 16-bit sources upload as RGBA16_UNORM; half/float and converted 16-bit sources upload as RGBA16_SFLOAT. Exact adjacent-code-value readback, half sRGB and unchanged RGBA8 tests pass. MaterialX scalar/ORM precision is implemented in Aether; the v4 packager preserves six high-precision inputs instead of converting them to BC7 |
| Haze automated regression coverage | Implemented (with `haze` in manifest) | Numerical oracle, loader propagation and GI composite-site haze tests are complete per Theia `PLAN.md` roadmap ('Automated haze regression coverage: Complete'), and `haze` is one of the 15 scenes in `tools/validation_manifest.toml` (`motion_blur` is compared via shuttered sequence captures, not a scene of the 15-scene still manifest) |

Removed or parked techniques and the measurements that closed them:

| Technique | Measurement | Revisit when |
|-----------|-------------|--------------|
| Software ray reordering | At most about 6 percent gain at interactive ray counts; the sort costs two orders of magnitude more than it saves. The hardware reordering of the GPU is used instead | The triggers of the wavefront row |
| Wavefront rendering (the path tracer split into stages) | The first stage measured about twice the cost of the GI pass at 320p and at 1080p, dominated by record traffic; the implementation was reverted | Production scenes with millions of triangles, a new GPU or driver generation, or workloads bound by tracing above 1 ms per million rays |
| Multi-node ray forwarding | Out of purpose: both renderers are single-GPU and local | A multi-GPU or multi-node renderer is adopted |
| Importance-driven acceleration-structure updates | No premise: there is no schedule of per-instance updates to prioritize | — |

The ray reorder probe (`tests/component/test_perf4_reorder_probe.cpp` with
`shaders/perf4_probe.rgen.slang`) stays as the measurement rig for the first row.

In use: the acceleration-structure pipeline (TLAS refit versus rebuild with a periodic
rebuild, and compaction) and material level of detail by ray class (Theia, interactive
only).

### 5.2 Denoising and reconstruction

The shared denoiser is an à-trous filter with a fixed pixel radius. It does not converge
with the sample count, so it is kept off the capture path
([README: Presentation stages](README.md#presentation-stages-and-the-two-tier-output-contract)).
`tools/test_denoiser_contract.py` checks the rule: it renders with and without the
denoiser and requires identical captures.

The pass also contains the converging blend of Denisova et al. (I3D 2024). It estimates
the error of the denoised pixel (SURE, with one perturbed re-filtering), derives a
per-pixel weight from the convergence curve through the last two variance estimates (with
a 1/N fallback), and blends between the denoised and the accumulated input. It engages
from 16 samples and approaches the unfiltered image as the sample count grows.

**Known limitation.** The converging blend is reachable only through the pass setting
`convergingMode`. No command-line flag enables it and neither application turns it on,
so the interactive window uses the constant-weight blend.

**Possible next steps** (not planned): a command-line flag for the converging blend;
the switch to a magnitude strategy when the mean variance falls below the mean SURE
(the paper marks it as unproven); smoothing of the SURE image.

**Not adopted:** NRD as a replacement (a third-party dependency without a measured
defect).

**Measured values** (Rel-MSE against the matching high-sample reference; reproduce
with the test and the script described in [tools/README.md](tools/README.md)):

| Measurement | Value |
|-------------|-------|
| Synthetic pattern, constant-weight blend → converging blend, at 256 samples | 0.0034 → 0.0008 |
| Synthetic pattern, at 4096 samples | 0.0036 → 0.0002 |
| `dragon_teapot`: raw Rel-MSE slope against the sample count (log-log) | −1.024 (theory −1.0) |
| `dragon_teapot`: largest ratio constant-weight / raw at 256 or 1024 samples | 1.443 |
| `dragon_teapot`: constant-weight blend at 4096 samples → converging blend | 2.151e-4 → 2.493e-6 |
| `cornell_classic`: raw slope | −1.057 |
| `cornell_classic`: largest ratio constant-weight / raw | 1.374 |
| `cornell_classic`: constant-weight blend at 4096 samples → converging blend | 6.203e-5 → 2.066e-7 |

Converging blend divided by raw, per sample count:

| Scene | 16 | 64 | 256 | 1024 |
|-------|----|----|-----|------|
| `dragon_teapot` | 1.000 | 0.934 | 0.924 | 0.949 |
| `cornell_classic` | 1.000 | 0.955 | 0.962 | 0.965 |

At 16 samples the converging blend equals raw because there is no previous sample count
to estimate a variance from. The remaining error of the constant-weight blend is a
low-frequency history bias, not a loss of detail: its gradient energy at 4096 samples is
0.998 and 1.0005 times that of the reference.

**DN3-M4 production-scene ladder receipt (opt-in):** the component test
`SceneOutputCopyPass_DN3M4ProductionSceneConvergence` consumes Theia raw `dragon_teapot`
and `cornell_classic` accumulation EXRs at 16/64/256/1024/4096 samples from
`HARMONIA_DN3M4_DIR/<scene>_raw_<spp>.exr`, writes the `raw`, `cw` (shipped constant-W) and
`cv` (converging blend) arms under `out/`, and skips by design unless `HARMONIA_DN3M4_DIR`
is set (default `ctest` must stay green without receipt inputs — this is why test #229 skips).
Numeric curve acceptance lives in `tools/dn3m4_receipt.py --dir <dir>`. Open follow-ups:
(1) run the receipt on a fresh post-v1.2.3 ladder directory once prepared and record its
pass/fail result here; (2) replace the test's current flat `gNormal`/`gDepth` guide stand-in
with a real-guide dump (recorded follow-up in the test header) so the convergence claim also
holds under scene guides.

### 5.3 Interactivity track

No item is open. Two follow-ups remain possible and are not planned:

- Presentation at a target time with `VK_EXT_present_timing`. Only the timing query is
  used; the scheduling feature bits are not enabled.
- The rebuild half of a window resize still waits for the whole device to become idle.
  Relaxing it needs a synchronization contract for the renderer's `onResize`.

Present scaling (`VK_KHR_swapchain_maintenance1`) is not used: the reference GPU
reported no scaling mode.

### 5.4 Sampling track

No item is open. Owen-scrambled Sobol' is the single low-discrepancy sequence of the
library; no deficiency was measured (every scene of the manifest passes). The guiding slot is
unassigned (section 5.5).

### 5.5 Global illumination track

The ReSTIR path reuse of Theia is described in the Theia plan. This repository holds
the shared parts.

- `shaders/path_integrator.slang` carries capture hooks for the path reservoir
  (`NeeEventCapture`, `ReconnectionCapture` and `PathState.captureRe`). They only
  observe; a consumer that leaves `captureRe` at 0 sees no change of the random stream.
- Specular manifold sampling is described in [README: Shared
  shaders](README.md#shared-shaders).

**Measured values for specular manifold sampling** (Theia, on its test scenes):

| Measurement | Value |
|-------------|-------|
| Pooled-energy bias at 8192 frames (limit 2 percent) | 0.15 to 1.2 percent |
| Equal-time MSE on absorption-prefix chains with reuse | 2.5 times better than without |
| Frame-time cost of reuse | about 5 percent |
| Complex dragon and teapot scene: reuse against local-only at 8 s wall time | a tie (0.27 percent, 0.007 standard errors) |
| Same scene, plain path tracing against SMS at 2 s wall time | 26 times lower MSE for plain path tracing; SMS costs 6.4 times more per frame there |

The last two rows say that sampling effort spent on manifold paths does not pay on a
scene whose content is not a caustic regime.

**Evaluated and not adopted** (measured in Theia; recorded here because the decision was
made for the family):

| Candidate | Reason |
|-----------|--------|
| Path guiding with reservoirs | Met the parity limits after a bias fix, but measured flat to negative: farther from the reference when on (2.1, 4.6 and 2.5 percent at 2, 8 and 256 frames), with a worse variance proxy (2.788 against 2.948) |
| Control variates over neighbor and frame differences (ReSTCV) | Cannot be unbiased here: the reference implementation requires pairwise MIS, which Theia does not use, and its temporal part re-selects history |
| World-space light grids for secondary hits | No premise: secondary next-event estimation already uses the global power-proportional selection, and the scenes have few emitters |
| Gradient-domain reconstruction over ReSTIR paths | Watchlist |

In use in Theia: the world-space radiance cache (non-neural, interactive only) and
compatibility-guided neighbor selection.

Ideas without a plan (Theia): the BASIC estimator of RTXDI for the direct-light
reservoir, and tracing the visibility of merged temporal and spatial donors.

### 5.6 Research assessment

Papers are collected for the two active goals, quality (OpenPBR conformance and the
agreement of the two renderers) and speed, across all tracks. Anything outside these
goals (other APIs, code generators, lobes beyond OpenPBR 1.1.2) is parked.

The adoption criterion and the one-slot rule are in section 3. The slot assignments:

| Slot | Technique |
|------|-----------|
| Caustics | Specular manifold sampling |
| Denoiser convergence | The converging blend |
| Low-discrepancy sequence | Owen-scrambled Sobol' |
| Guiding | Unassigned (path guiding was removed) |
| Multiple-scattering Smith compensation | Unassigned |

**Decided conflicts:**

- ReSTIR direct illumination is absorbed by ReSTIR path tracing; the two are mutually
  exclusive and the code enforces it.
- Neural and learned techniques are excluded from the whole family (quality metrics,
  denoising, sampling, global illumination, inference): they carry a risk of bias that
  cannot be reduced and would move Theia away from Hyperion. This is not revisited.
- The denoiser is a presentation stage and is identity in a capture.
- The library carries exactly one low-discrepancy sequence.
- NVIDIA-authored techniques publish CUDA or TensorRT reference implementations. They
  are re-implemented for Vulkan compute and ray queries, without vendor extensions and
  without CUDA. Their code is an algorithm reference, never a dependency.

The individual rendering papers of SIGGRAPH 2026 are assessed once the Transactions on
Graphics issue and the ACM Open Access archive are indexed.

### 5.7 Parity-metric track

The compared metrics and the reported ones are implemented in `tools/compare_renders.py`
and tested by `tools/test_compare_metrics.py` (ctest `test_compare_metrics`). The
sequence comparison is `tools/compare_sequences.py`, tested by
`tools/test_compare_sequences.py` (ctest `test_compare_sequences`). Learned video metrics
are excluded with all neural techniques.

**Measured values** of `tools/check_consistency.py` on captures (denoiser off, no
clamps):

| Scene | Finding |
|-------|---------|
| `cornell_classic` | Pairwise ratio 0.504 (the expected 1/√N); bias floor 1.84 ≤ 4.0 (Theia at 1024 frames against Hyperion at 1024 samples) |
| `openpbr_metals` | Variance rate 0.674, in band; bias floor 27.9, above the limit |

The `openpbr_metals` number does not show a defect: at 1024 samples the sun-lit
environment reference is itself firefly-noisy. A bias-floor reading on a sun or
environment lit scene needs a converged reference (far more than 1024 samples) or a
fixture with a controlled sun strength.

Possible, not planned: FLIP and HDR-FLIP as heavier perceptual checks.

### 5.8 Vulkan capability adoption

**Grounding.** The development GPU is an NVIDIA RTX 5070. With driver 32.0.16.2147 (621.47)
and SDK 1.4.370.0 (Slang 2026.23.1) it reports 295 device extensions, 230 of them KHR or EXT,
and 152 KHR/EXT names that no document mentions (15 more are claimed by the `VK_KHR_video_*`
family wildcard). `tools/check_vk_extensions.py` compares the driver's inventory with every
KHR and EXT name written here and in `AGENTS.md`; the run of 2026-12-17 found every doc-named
extension present (64 names + 1 wildcard; `VK_EXT_debug_utils` is instance-level). Vendor
extensions (`VK_NV_*`) are outside the cross-vendor policy and are never candidates. A new
SDK brings a new shader compiler: rebuild all three repositories and run the test suites
before adopting anything.

**Adopted capabilities** are listed in [README: Device layer](README.md#device-layer).

**Standing priority.** Every release carries at least one replacement of a legacy API by
a modern one, or the adoption of a verified-present capability, as long as the
development hardware supports it.

**Available is not a candidate.** Admission needs a consumer in the family and a
measured need.

| Capability | Status | Revisit trigger |
|------------|--------|-----------------|
| `VK_EXT_descriptor_heap` | Stay on `VK_EXT_descriptor_buffer` | A `descriptor_buffer` limitation blocks an item; it reaches KHR or core with validation and Slang support (still EXT-only in SDK 1.4.363); a measured performance difference |
| `VK_KHR_unified_image_layouts` | Watchlist | The pass graph grows complex, transition cost shows in timings, or the extension reaches core |
| `VK_KHR_shader_untyped_pointers`, `VK_EXT_shader_replicated_composites`, `VK_EXT_shader_64bit_indexing`, `VK_EXT_shader_long_vector` (next-generation shader model) | Gated on Slang: the 2026.17 compiler exposes none of them | Re-run `tools/check_slang_ngsm.py` on every SDK release; a consumer |
| `VK_KHR_fragment_shading_rate` | Watchlist | A profile blames fragment shading time in Theia's forward pass |
| `VK_KHR_shader_subgroup_rotate` | Enabled; no shader uses it | Slang exposes a rotate intrinsic |
| `VK_KHR_shader_maximal_reconvergence`, `VK_KHR_shader_subgroup_uniform_control_flow`, `VK_KHR_shader_quad_control` | Enabled; no shader relies on them | A consumer |
| Present scheduling with `VK_EXT_present_timing` | Timing query only | Section 5.3 |
| Ray-tracing pipeline binaries in the pipeline binary cache | Created normally when the driver returns no usable key (observed on driver 621.14); without the cache every rebuild re-JITs and degrades exponentially (42 ms -> 2380 ms -> minutes within one process, measured 2026-12-18) | A driver that returns a usable key (then the cache removes the repeated JIT entirely) |
| `VK_KHR_compute_shader_derivatives` | Not adopted | A consumer |
| `VK_KHR_index_type_uint8`, `VK_KHR_zero_initialize_workgroup_memory`, `VK_KHR_shader_expect_assume` | Not adopted: no consumer and no Slang surface (measured 2026-12-17; the survey above keeps the evidence) | A family shader grows a manual workgroup zeroing or an index buffer, and Slang emits the capability |
| `VK_KHR_maintenance7` up to maintenance 11 | Nothing actionable (specification clarifications); enabled automatically when advertised | — |
| `VK_EXT_nested_command_buffer` | Watch only: there is no secondary command buffer to replace | — |
| Shader module identifiers | Dropped: modules are transient and their identity rides with the pipeline binary key | A cold-start profile that blames SPIR-V upload |
| `VK_EXT_shader_object` | No: the pipeline binary cache removed the cold-start cost (90.7 ms → about 0.1 ms) | — |
| Mixed precision: `VK_KHR_shader_bfloat16`, `VK_EXT_shader_float8`, `VK_KHR_shader_float16_int8`, `VK_KHR_cooperative_matrix` with `VK_EXT_cooperative_matrix_maintenance1` | No: the renderers are fp32 scene-referred by contract and no kernel has a tensor shape | — |
| `VK_KHR_video_*` | No consumer: captures are frames, encoded by `frames_to_video.py` | — |
| `VK_EXT_descriptor_indexing` | Subsumed: core since Vulkan 1.2 | — |
| NVIDIA ray tracing validation (`VK_NV_ray_tracing_validation`) | Rejected: a vendor extension | A KHR or EXT equivalent, or an explicit exception for a probe that is never released |

**Capability survey 2026-12-17 (SDK 1.4.370.0, Slang 2026.23.1).** One replacement was ready by
the standing rule and is adopted: `VK_KHR_device_fault` (a reworked API, not a rename) replaces
`VK_EXT_device_fault`, and the EXT path is deleted. The Vulkan 1.4 core promotions
`index_type_uint8`, `zero_initialize_workgroup_memory` and `shader_expect_assume` were
measured on 2026-12-17 and do not qualify: Theia rasterizes through task/mesh shaders and
binds no index buffer (the only index binding in the family is RT geometry as
`VK_INDEX_TYPE_UINT32`), no family shader zeroes workgroup memory manually (the one
`groupshared` array is write-before-read), and Slang 2026.23.1 emits neither the
`ZeroInitializeWorkgroupMemory` capability (even with `-zero-initialize`) nor an
expect/assume intrinsic (`__builtin_expect` is rejected, E30015). `maintenance6/7` is
tabled above. `VK_EXT_extended_dynamic_state3` was measured the same day and stays below the
admission bar: the forward rasterizer holds three graphics pipelines (`theia.forward.opaque`,
`theia.forward.transparent`, `theia.forward.sky`; dynamic state today is viewport and scissor),
opaque and transparent share their task/mesh/frag stages and differ only in depth-stencil and
blend state, so the extension merges two of the three — one pipeline object — and the pipeline
binary cache already removed the cold-start cost (90.7 ms to about 0.1 ms). Revisit when state
variants multiply (per-material blend modes, sidedness or cull variants, wireframe).
`VK_EXT_pipeline_creation_feedback` with `VK_EXT_shader_module_identifier` was resolved the
same day: pipeline creation feedback is core (promoted into Vulkan 1.3; the EXT is
`nofeatures`), so it needed no probe and no enable — `PipelineBinaryCache` chains
`VkPipelineCreationFeedbackCreateInfo` around every creation and logs the driver's own
duration and flags, which makes the GI kernel's start-up cost (3.7 s under the validation
layer) a log line instead of an anecdote. `VK_EXT_shader_module_identifier` stays dropped
(table above). The four investigation items were measured on the same day and none of them
has a consumer: `VK_KHR_compute_shader_derivatives` would replace the ray-cone
conservative-MIP policy with implicit-LOD sampling, but explicit `SampleLevel` is
parity-locked (the raster primary must stay texel-identical with Hyperion's shared
`texsampler.slang`; an implicit trilinear fetch measured SSIM 0.935 on
cornell_textured_cube) and the GI tier's cone footprint is the deliberate choice for
divergent secondary rays. `VK_EXT_shader_atomic_float` has no CAS emulation to drop: the
radiance cache (`kRadCacheSlots`, EMA 0.25) updates with plain read-modify-write stores, and
the family's only compare-exchange is an integer hash-key insert (`sms_compute.slang`).
`VK_KHR_workgroup_memory_explicit_layout` and `VK_EXT_subgroup_size_control` see no
production kernel: the GI and SMS kernels use no workgroup memory and no subgroup operations
(the only subgroup pair is the VK4 micro-benchmark). 53 vendor and 23 video extensions are
excluded as before. Each adoption is a work item gated by the suites and the parity manifest;
none of them is required for the status quo.

**Probe results of `tools/check_slang_ngsm.py`** (slangc 2026.23.1 on SDK 1.4.370.0, re-run
2026-12-17; identical to slangc 2026.17 on SDK 1.4.363.1):
`vector<uint, 64>` is rejected (error E38206, invalid element count); `Ptr<T>` is
undefined (E30015); C-style local pointers, composite copies and 64-bit indexing
compile but emit only the core capabilities (`Shader`, `Int64`). The SPIR-V capabilities
of the four extensions never appear.

**Names that were renamed or promoted.** The code uses the current name in each case.

| Older name | Current name |
|-----------|---------------|
| `VK_EXT_opacity_micromap` | `VK_KHR_opacity_micromap` (micromaps became acceleration structures) |
| `VK_EXT_host_image_copy` | Vulkan 1.4 core feature `hostImageCopy` |
| `VK_EXT_swapchain_maintenance1` | `VK_KHR_swapchain_maintenance1` |
| `VK_EXT_present_mode_fifo_latest_ready` | `VK_KHR_present_mode_fifo_latest_ready` |
| `VK_KHR_buffer_device_address`, `VK_EXT_buffer_device_address` | Vulkan 1.2 core feature `bufferDeviceAddress` |
| `VK_KHR_dynamic_rendering`, `VK_KHR_synchronization2` | Vulkan 1.3 core features |
| `VK_EXT_device_fault` | `VK_KHR_device_fault` — a reworked API, not a rename (`vkGetDeviceFaultReportsKHR`, `vkGetDeviceFaultDebugInfoKHR`); adopted 2026-12-17, the EXT path deleted |
| `VK_EXT_pipeline_creation_feedback` | Core since Vulkan 1.3 (`VkPipelineCreationFeedbackCreateInfo`; the EXT is `nofeatures`); the code uses the core names |
| `VK_EXT_debug_utils` | An instance extension; it is not a device extension |

## 6. Feature pillar

What a scene can represent beyond the core estimator: structure, animation and bounding
volumes. None of these changes the estimator. The format side is planned in
`Aether/PLAN.md`, the render-loop side in `Theia/PLAN.md` and `Hyperion/PLAN.md`.

### 6.1 Node hierarchy

Not a Harmonia task. The renderers always receive a flat list of world-space instances.
The node graph, the compounding of transforms and instanced subtrees are evaluated in
the Aether loader; Harmonia never walks a node tree. The earlier idea of compounding
transforms here was dropped.

### 6.2 Animation

The same division: Aether evaluates the node graph and the animation curves and produces
world-transform updates per instance. Harmonia conveys them as data, and each renderer
decides how to apply an update (TLAS refit or rebuild, motion vectors, scheduling).
Hyperion renders a sequence offline; Theia updates every frame.

Harmonia's parts: the loader keeps the parsed scene for scenes with tracks, skins or
morph targets; `SceneBase::setAnimationTime` stamps the evaluated transforms onto the
instances; `DeformPass` applies morph targets and skinning on the GPU; the shared
animation clock drives the capture flags; `CameraAssembly` places a camera that is bound
to a node; and the sequence capture integrates motion blur with a shutter
(`--shutter`, `--time-samples`, see [README: Animation
capture](README.md#animation-capture)): the clock places each accumulation frame of an
output frame at its own time inside the exposure, and the capture, not the renderer,
owns the restart of the accumulation. A shuttered capture agrees with the reference
within the parity limits on the Aether scene `motion_blur` (shuttered against shuttered:
SSIM 0.82, luminance-histogram correlation 0.81; sharp against shuttered fails both).
No item is open.

### 6.3 Bounding volumes

A mesh can carry an authored object-space bounding box (`bounds` in the scene file,
produced by Aether's `tools/obj_bounds.py`). The loader gives every sub-mesh of the mesh
this box as a conservative bound, and Theia uses it for culling. The consumer in the path
tracer was dropped with the wavefront rendering (section 5.1); it is revisited only with
a wavefront revival.

### 6.4 slang-math migration

Complete. This tree has no hand-written clamp-to-unit-range calls, no duplicate π
constants and no per-component vector trigonometry that a slang-math function could
replace. Scalar `std::` trigonometry on scalars stays as it is.

## 7. Parity methodology

The method, the contract and the limits are described in [README: Parity
methodology](README.md#parity-methodology). This section records how the limits were
measured.

**Method.** Two sets of renders are measured at the budget (320 × 240, 256 samples
against 256 frames):

1. The clean envelope: fresh Theia renders against their Hyperion references, over the
   14 manifest scenes of that calibration (before `haze` was added; the manifest now has 15
   scenes, see [README: Budget and limits](README.md#budget-and-limits)).
2. The "completely different" anchors: pairs of different scenes, an inverted image and
   an image with twice the exposure.

Each limit was placed strictly between the two sets.

| Metric | Clean envelope | Completely different | Limit |
|--------|----------------|----------------------|-------|
| `mean_diff` | ≤ 98.8 | Different scenes ≥ 240.4; inverted 240.7; twice the exposure 133.9 | 120 |
| Rel-MSE | ≤ 174.9 | Different scenes ≥ 27.0; inverted 37.6 | 250 |
| SSIM | ≥ 0.706 | Different scenes ≤ 0.195; inverted 0.098 | 0.6 |
| Luminance-histogram correlation | ≥ 0.869 | Different scenes ≤ 0.117; inverted 0.096 | 0.8 |

Negative controls: an image compared with itself passes; an inverted image and an image
with twice the exposure fail.

**Why the limits cannot be tighter at this budget.** Two independent Theia renders of
the same scene with 256 frames score 0.8206 (SSIM) and 3.558 (`mean_diff`) against each
other; Theia against Hyperion scores 0.8283. Both renderers improve with the square
root of the sample count at the same rate, so the remaining difference is noise.

**Rel-MSE** is dominated by fireflies on glass at this budget. Its limit is a guard
against gross errors; the other three metrics carry the separation.

**Known limitation.** All four metrics are based on luminance. A change that swaps color
channels and keeps the luminance (`mean_diff` 4.7, SSIM 0.79) passes every limit.

**Sequences.** `tools/compare_sequences.py` applies the same limits to every frame pair
of a sequence. On a four-frame animated Cornell sequence the worst frame has an SSIM of
0.886.

Repeatability depends on the scene: `cornell_classic` repeats byte-identical between runs,
other scenes can repeat only within a small measured Monte-Carlo envelope, and the local
stress-test scene does not repeat ([Theia README: Known
limitations](../Theia/README.md#known-limitations)). Compare against saved references or two
Theia runs only within that measured envelope, or against Hyperion (which repeats exactly).

The limits belong to the budget. When the resolution, the samples or the frame count
change, both sets are measured again.

## 8. Governance

### Definition of done

A change is not done until the build is free of warnings and a representative run
produces no validation message.

- **Warning-free build.** All repositories compile with warnings as errors
  (`/W4 /WX /permissive- /fp:strict` with clang-cl, `-Wall -Wextra -Werror -Wpedantic`
  with Clang or GCC, see `cmake/Platform.cmake`). A warning is a build failure; it is
  fixed, not silenced. When a suppression is unavoidable, its reason is written at the
  pragma and named in the commit.
- **Validation-free run.** Every run, headless or in the window, uses the validation
  layers and produces no validation message. Validation surfaces do not depend on the
  sample count, so a small resolution is enough to find them.
- **Per change:** `ctest` passes in each changed repository, a representative headless
  render is free of validation messages, the build is free of warnings.
- **Per release:** the above, plus `verify-full` (Harmonia has no on-demand-only consumer test
  class; its `ctest` includes the intentional #229 opt-in skip without `HARMONIA_DN3M4_DIR`),
  formatting check, clang-tidy and cppcheck, the parity comparison over the manifest
  (`tools/render_and_validate.py` with `tools/validation_manifest.toml`, 15/15 at unchanged
  limits), the `tools/check_vulkan_validation.py` default gate (60 runs = 15 manifest scenes ×
  2 renderers × plain and glare, zero Vulkan validation or app `][WARNING`/`][ERROR` lines),
  and regenerated screenshots (all 36 README PNGs per renderer) with zero Vulkan validation
  lines. Consumer slow test classes (Hyperion `Sms`/`Photon`, Theia `FrameFixture`) are **never**
  part of this release gate (owner policy 2026-12-19). Before the release push, reproduce the CI build and lint legs
  locally on Windows and Linux (WSL is the local Linux path); a Windows-only result does not
  prove the Linux CI leg. Fix any failure locally instead of using CI as the first build check.

**Screenshot gallery** (36 README PNGs per renderer: the 30 scenes of
`Hyperion/tools/generate_gallery.ps1` and `Theia/tools/generate_gallery.ps1` plus 4 Shader
Playground views and 2 static light-off Bistro views): 1280 × 720 with **validation layers
on**, Hyperion with 64 samples per pixel (fireflies accepted; 256 is too slow for the full
set), Theia with 256 frames. Repeat captures of Hyperion are byte-identical with the same
seed and settings; Theia `cornell_classic` repeats byte-identical and other scenes within
their documented envelope. **Parity references** are different: a clean Hyperion EXR with
256 samples at the 320 × 240 parity resolution.

### Guardrails

The rules are stated in [README: Conventions](README.md#conventions) and in
[AGENTS.md](AGENTS.md). The ones that decide roadmap items:

- Hyperion is unbiased in the estimator: no firefly clamp in the render path. Denoiser
  filtering and its impulse prefilter only touch presentation images, never the raw HDR EXR.
- The denoiser is a presentation stage: off on capture by default, never part of a
  reference/parity EXR, and its fixed-radius à-trous filter is never described as converging.
  `--denoise-capture` only opts the presentation PNG and `<stem>_denoised.exr` into it (primary
  EXR stays raw); `--no-postfx` disables both denoiser and lens glare. Distance haze (`[haze]`)
  is scene transport, not postfx.
- Theia's path reservoir has no temporal merge. A merge of re-selected history measured
  2.8 percent darker on the indirect light of the Cornell scene at 1024 frames and
  cannot be repaired with a cap on the sample count. Spatial reuse reads the unmerged
  local reservoirs; accumulation integrates over time.
- A technique on the converging path must meet the adoption criterion (section 3).
- The device layer has no fallback for a required feature. An optional capability is
  enabled only when its absence gives the same image.
- Assets come from the fetched copy of Aether. Editing a file in an Aether working tree
  has no effect on a render until the renderer is configured with
  `-DFETCHCONTENT_SOURCE_DIR_AETHER=<path>` or the pin is bumped. Two "different" renders
  with identical metrics are the symptom.
- A reference with few samples is noisy. Environment-lit scenes are compared against a
  Hyperion reference with enough samples.

### Documentation conventions

`RELEASE_NOTES.md` is historical like `PLAN.md` and is never rewritten; for the documentation gate (`tools/check_docs_refs.py`) both are in `skip_files` of `.check-docs-refs.toml` (a path a past release named may be deleted since).

The same names for the same things in every repository (owner decision 2026-12-31; Harmonia's
`ARCHITECTURE.md`, "How to read this document", holds the diagram rules).

- **Spelling.** American English in prose, as the code and the standards spell it: color,
  behavior, center, meter (centimeter, micrometer), normalize, labeled. Identifiers and quoted
  program output are never changed.
- **Terms.** "the family" is the five repositories, "the engine" what they build; "shared Vulkan
  library" (Harmonia), "file-format library" (Aether), "header-only math library" (slang-math),
  "offline path tracer, the reference renderer" (Hyperion), "real-time renderer" (Theia); "tone
  mapper", "tone mapping", "tone-mapped"; "swapchain"; "frame slot"; "scene-referred"; "bindless";
  "GPU-driven"; "OpenPBR Surface 1.1.2" spelled out at first mention; the family is C++23 and
  slang-math's library contract is C++20.
- **One number, one file.** A measured number (test counts, parity limits, caps, timeouts, flag
  counts) lives in exactly one file; every other place links to it. Of about 45 drifted claims
  verified on 2026-12-30, nearly all were numbers copied by hand into two or more files and
  updated in one. The cross-repository documentation audit of that day (every checkable claim
  compared with the code) is a release-gate step (A18).
- **One role per document.** `README.md` is the reference for people, `AGENTS.md` the orientation
  for coding agents, `ARCHITECTURE.md` the detailed design and the module contract, `PLAN.md` the
  open work, the known limitations and the release history (Harmonia's also holds the family
  roadmap), `tools/README.md` every tool.
- **Section names.** README: The repository family, What `<repo>` is (or How it works),
  Repository layout, Building, Testing, Running (renderers), Scenes (renderers), Conventions,
  Known limitations, Where to read more, Dependencies, References. AGENTS: What this repository
  is, Build and test, Gotchas. ARCHITECTURE: The machine contract, The modules, The frame in
  `<repo>`, The GPU scene, The host wiring, Running the check, Changing the contract. tools/README:
  Repository checks with one sub-section per script.
- **Diagrams.** Mermaid v13, one type per kind of view: `architecture` for the system context,
  `block` for layer stacks, `classDiagram` for inheritance and interface structures, `flowchart`
  with the grid layout for passes, data and decisions, `sequenceDiagram` for interactions over
  time, `stateDiagram` for lifecycles. The `-beta` keywords stay until GitHub renders v13. An
  arrow in a dependency diagram points from the provider to the consumer; a flowchart follows the
  frame or the data; a class diagram follows UML. Every diagram is parsed and rendered before it
  is committed (`tools/mermaid/check_mermaid.mjs` in every repository, A19).

### Releases

- Commit in each repository separately. Push only when asked.
- Release tags are annotated and pushed together with the release commits. After pushing,
  `git ls-remote --tags origin` must list the same tags as `git tag -l` (and dereferenced
  `^{}` commits match the release commits).
- Release order follows the dependency direction: slang-math, Aether, Harmonia, then
  Hyperion and Theia. Each downstream repository bumps its `FetchContent` `GIT_TAG` pin in
  its own release commit (along with project version).
- GitHub Releases are published as **prereleases only after hosted `Build` CI passes on
  both `windows-latest` and `ubuntu-26.04` on the exact release commit**. `build.yml`
  triggers on pushes to `main`, not on tags: push the release commit and its tag first,
  confirm hosted `Build` is green on that commit, then publish the GitHub prerelease.
- A renderer rebuild must recompile the shader binaries when a shared Harmonia shader
  changed: the entry shaders depend on the modules listed in the compile rule.
- **Documentation audit before a release.** Every checkable claim of the five repositories' current
  documents (counts, caps, flags, defaults, paths, limits) is compared with the code by a
  read-only audit, as on 2026-12-30 (about 45 drifted claims found) and 2026-12-31 (all fixed,
  table B empty); a drift found is fixed in the document with the code verified first (A18).
- Evidence and assets are exported from the working tree, never with `git show HEAD:<path>`:
  for a Git LFS asset that command returns the pointer blob, not the file (C2).
- This is a living document: finished work is removed from the work lists. When the last
  item of a track is done, the track becomes a one-line note.

## 9. Release history

Newest first. The verification numbers of the latest releases are in
[RELEASE_NOTES.md](RELEASE_NOTES.md); everything older is in `git log`.

| Version | Date | What it contains |
|---------|------|------------------|
| v1.3.0-pre-alpha | 2026-12-28 | Minor prerelease (estimator unchanged): static BLAS compaction, level-0-only material mip uploads in `--output` captures, VMA budget-aware pool sizing, memory-priority default off, non-crash budget guards and early swap warnings; plus `Swapchain.cpp` Cppcheck 2.23 cleanup and docs consolidation Harmonia `ctest` 472 passed + 1 opt-in skip (#229); parity 15/15 unchanged limits; validation gate 60/60; Aether pin to v1.3.0-pre-alpha |
| v1.2.3-pre-alpha | 2026-12-26 | Per-channel light-pass AOV weights matching Cycles; OpenPBR 1.1.2 conformance fixes (interior two-Fresnel exit split, bulk-SSS routing, unbounded rough-refraction VNDF with bounded-cap pdf gate, thin-film F/1-F pairing, smooth thin-walled mirror delta, rect-light Li fix); Cycles per-closure bump/terminator model (`M_c` and valid microfacet normals) symmetric inside shared BSDF via `meshNormal`/`geoNormal`, replacing the outer Chiang factor. 18 new real-shader GPU tests; `ctest` 471 passed + 1 conditional skip (472 entries); parity 15/15 at unchanged limits; validation gate 60/60 clean. Aether pin to v1.2.3-pre-alpha |
| v1.2.2-pre-alpha | 2026-12-20 | Patch: the light-path AOV follows Cycles' light-pass rule for light-source hits (a continuation's light hit is direct while no surface intervenes; `aovAccumLightHit`/`aovAccumEmissionHit`, MIS-coherent buckets); radiance bit-identical (max\|Δ\| 0). The `parity_batch1` mirror drops the stale opacity-gate draw. 448/448 on fresh builds |
| v1.2.1-pre-alpha | 2026-12-19 | The shared presence-gate roll: one `rng.slang::presenceRoll(pathSeed, surfacePos)` decision per (surface point, sample), consumed by the shared integrator gate and Theia's raster coverage gate (a cutout casts a cutout shadow); the roll varies per sample so accumulation stays unbiased. `gpu_types.slang` pins its struct layouts with compile-time size checks mirroring the CPU `static_assert`s (GpuMaterial 400, GpuVertex 48), so a drifted struct copy in any shader fails the build (the class behind Theia's playground routing glitch). 448/448 tests; the torn cutout chips are gone from the scissors/mug view. Aether pin → v1.2.1-pre-alpha |
| v1.2.0-pre-alpha | 2026-12-19 | The shared OpenPBR BSDF fix set: the Kulla-Conty thin-glass transmission-alpha remap with its 1/E energy scale, the initial-reflection-only ladder tint, the closure-color Kulla-Conty key, the exact smooth-mirror limit of the GGX directional albedo, and the evaluated-lobe coat estimate; the Vulkan capability wave. 171/171 tests (one opt-in DN3M4 skip); the coated thin-wall energy gate is green (full-jar G at 60 degrees 0.9954 vs 0.9919); mode-65 pdf derived float32-bit-exact; the Eclair case-13 coated row matches the Cycles f93 parity target to 0.1% |
| v1.1.0-pre-alpha | 2026-12-07 | Follows Aether v1.1.0-pre-alpha: OpenPBR's lengths are converted at load, 18 texture slots, vector inputs, every emitter a light source. ctest 440/440; parity 14/15 (`shaderball_transmission` is the known variance case); validation gate 60/60 |
| v1.0.0-pre-alpha | 2026-11-28 | ACEScg/`lin_ap1_scene` working spaces, OCIO-referenced three-space conversion, full ACES 1.0 SDR Video (`aces_1_0_sdr_video`), and chromaticity-aware EXR comparison; scene-wide `exposure_compensation_ev` is applied once by the shared camera assembly. OpenPBR dielectric/coat reflection uses exact Fresnel while metal retains F82; smooth/rough/medium/SMS radiance transport is consistent, failed rough refraction no longer emits false delta events, and bulk SSS uses the specification's van de Hulst albedo mapping without duplicating dielectric reflection. OpenPBR emission and the BSDF coexist after the opacity gate instead of an emissive hit terminating before NEE/BSDF sampling; same-seed render oracles pin additive emission and zero-opacity emission. Fractional OpenPBR transmission follows the reference opaque/translucent substrate mixture at every weight, with the common dielectric reflection above it; full-glass classification is resolved after textures and restricted to smooth interfaces; fractional delta events carry value/selection-PMF with explicit Fresnel transmission. Dielectric/conductor closures evaluate separately, and `base_weight` no longer suppresses SSS or leaks into the dielectric interface. Evaluation and sampling oracles cover 0.25/0.5/0.75/1, rough full glass, metallic mixtures, zero base weight and smooth/thin delta transmission. Motion blur in sequence captures (`--shutter`, `--time-samples`). Scene assets resolve against the scene's directory first, `--scene` accepts a path inside the assets directory, and a sub-mesh is bound by its `usemtl` name (a Blender export with several materials per object). Each pipeline has its own entry in the pipeline binary cache. The validation gate also fails on application warnings, which its pattern did not match. Distance haze of a scene (`[haze]` in Aether; the shared module `haze.slang` applies it in both renderers). Lens glare as a presentation stage (`--glare`, `--glare-threshold`; in the PNG of a capture, never in its EXR), with component and capture tests against a double-precision reference. The validation gate also captures with the glare. The tangent frame of the anisotropy is the tangent of the texture coordinates, as the reference implementation of OpenPBR binds it (before: a frame built from the normal alone, and a coat that inherited a base tangent map), with a shader test that pins the frame and one that measures the direction of the stretch. A shuttered output frame accumulates its frames grouped by time sample, so the scene is given a new time once per time sample and not once per accumulation frame: on 110,000 draw instances an output frame of 256 accumulation frames over 8 time samples takes 10 s instead of 57 s, with the same instants and the same share of frames per instant |
| v1.0.0 | 2026-11-26 | Stable baseline. Family-wide review; removal of deterministic analyzer findings; Aether declared as an external include boundary; strict documentation-reference checks. Pins: Aether and slang-math v1.0.0 |
| v0.12.0 | 2026-11-24 | Shared scene-camera assembly (`renderer::CameraAssembly`) for both renderers. Pins: Aether and slang-math v0.12.0 |
| v0.11.0 | 2026-11-23 | Documentation and roadmap aligned with the code; static-analysis repairs in the host and the animation mapping. Pins: Aether and slang-math v0.11.0 |
| v0.10.0 | 2026-11-20 | Camera-presence contract enforced in the scene loader; specular manifold sampling report complete (variance, stability, equal-time comparison, both galleries); vendored `check_arch` 1.5.1. Pins: Aether and slang-math v0.10.0 |
| v0.9.0 | 2026-11-16 | Skinning (linear blend and dual quaternion) and morph targets end to end (`DeformPass`); camera bound to a node and frame seek (`--frame`); time-based capture (`--capture-every-ms`, `--start-seconds`) with one animation clock; `frames_to_video.py`; parity limits recalibrated to the noise floor. Pins: Aether v0.9.0, slang-math v0.8.0 |
| v0.7.23 | 2026-11-07 | Pipeline binary cache (`VK_KHR_pipeline_binary`) |
| v0.7.22 | 2026-11-06 | Converging denoiser blend in the shared pass; capability surface extracted to `vulkan_init/Capabilities` |
| v0.7.21 | 2026-11-06 | Memory budget, present-timing telemetry, subgroup capability set with the compaction micro-benchmark |
| v0.7.20 | 2026-11-05 | Specular manifold sampling: resumable SMS pass, reservoir format, shared compute support |
| v0.7.19 | 2026-11-03 | Rendering correctness: discrete events no longer expose continuous densities; an accumulation stage that is requested but unavailable stops the scene load; retirement of frame slots, swapchain and images before reuse |
| v0.7.18, v0.7.17 | 2026-10-30 | slang-math pin updates |
| v0.7.16 | 2026-10-27 | Device-lost forensics (`VK_EXT_device_fault`, `VK_EXT_device_address_binding_report`) |
| v0.7.15 | 2026-10-17 | Fail-fast guards at the color-space seams. Pin: Aether v0.7.8 |
| v0.7.14 | 2026-10-16 | Layered CMake targets; the scene module is free of ray-tracing code (new `scene_rt` module); coverage lane |
| v0.7.13 | 2026-10-15 | Architecture check hardened (namespace check, file-level cycles, renderer isolation); `Xform` renamed to `Transform` |
| v0.7.12 | 2026-10-11 | Layering: the `rt` module and the layered namespaces |
| v0.7.11 | 2026-10-10 | Opacity micromap on the KHR acceleration-structure API |
| v0.7.10 | 2026-10-09 | CI on Windows and Linux; refactoring (denoiser parameter objects, shared host image upload, scene loader phases); `--frames-per-flip`; two validation fixes |
| v0.7.9 | 2026-09-26 | Bounded visible-normal sampling fixed (the earlier port was up to 35 percent biased); descriptor buffers with null descriptors; background priority for captures; anisotropic micrograin distribution |
| v0.7.8 | 2026-09-23 | `shaderDemoteToHelperInvocation` enabled; OpenPBR 1.1.1 conformance refresh; render presets; `tools/check_tidy.py`; sanitizer option |
| v0.7.7 | 2026-08-02 | Opacity micromap with the OpenPBR `geometry_opacity` presence weight and transparent shadows |
| v0.7.6 | 2026-08-02 | Pageable device-local memory; calibrated timestamps; host image copy; present pacing extensions |
| v0.7.5 | 2026-08-01 | Parity limits (Rel-MSE, SSIM, histogram correlation; manifest 3 → 14 scenes); `--no-postfx`; denoiser contract test |
| v0.7.4 | 2026-07-30 | Two-tier denoiser output contract |
| v0.7.3 | 2026-07-29 | Refactoring: RAII Vulkan handles, extracted classes, namespace consistency. No change of the rendered image |
| v0.7.2 | 2026-07-29 | Function extraction, shared helpers, latent bug fixes. No change of the rendered image |
| v0.7.1, v0.7.0 | 2026-07-26, 2026-07-25 | OpenPBR conformance work |
