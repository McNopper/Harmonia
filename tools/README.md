# Tools

Scripts in this directory compare and validate renders, check the source tree, the
documentation and the dependency closure, and produce reference values and receipts for
three test areas. The table says which one to reach for; every script has a section below.

| Task | Tool | Runs a renderer |
|---|---|---|
| Compare two EXR images and get a pass/fail result | `compare_renders.py` | no |
| Compare native display screenshots without registration or exposure normalization | `compare_native_view.py` | no |
| Compare two directories of EXR pairs over the manifest scenes | `validate_renders.py` | no |
| Render the manifest scenes with both renderers, then compare | `render_and_validate.py` | yes |
| Compare two animated sequences frame by frame | `compare_sequences.py` | no |
| CPU receipts of the metric additions of `compare_renders.py` (ctest `test_compare_metrics`) | `test_compare_metrics.py` | no |
| CPU receipts of the sequence gate of `compare_sequences.py` (ctest `test_compare_sequences`) | `test_compare_sequences.py` | no |
| Check that a renderer run produces no validation message and no application error | `check_vulkan_validation.py` | yes |
| Check the scene set of the glare runs of `check_vulkan_validation.py` without rendering | `test_check_vulkan_validation.py` | no |
| Tell noise from bias at increasing sample counts | `check_consistency.py` | yes |
| Check that the denoiser never reaches a capture | `test_denoiser_contract.py` | yes |
| Encode a captured sequence as a video | `frames_to_video.py` | no (needs ffmpeg) |
| Check the include graph against `ARCHITECTURE.md` | `check_arch.py` | no |
| Check that every Markdown link and backticked path resolves | `check_docs_refs.py` | no |
| Parse and render every Mermaid diagram of the repository with Mermaid v13 | `mermaid/check_mermaid.mjs` | no (needs Node) |
| Find dead code | `check_dead.py` | no |
| Run clang-tidy over the compile database | `check_tidy.py` | no |
| Check the pinned vcpkg dependency closure against the OSV advisory database | `check_vcpkg_advisories.py` | no (needs network) |
| Measure test coverage | `coverage.py` | runs the test suite |
| List the driver's KHR/EXT extensions and compare them with the docs | `check_vk_extensions.py` | no |
| Probe which shader-model extensions the Slang compiler emits | `check_slang_ngsm.py` | no |
| Regenerate the curved-glass reference for the SMS tests | `sms_curved_oracle.py` | no |
| Regenerate the texture-coordinate oracle for the per-map UV transform and projections | `texture_coordinates_oracle.py` | no |
| Evaluate the denoiser convergence test against its acceptance limits | `dn3m4_receipt.py` | no |

`ARCHITECTURE.md` is at the repository root, the other files are in this directory.
The comparison tools are written for the pair Hyperion (reference) and Theia
(candidate) and assume the contract described under [Comparing renders](#comparing-renders).

## Requirements

- Python 3.11 or newer (the batch tools read the manifest with `tomllib`).
- `numpy` for every comparison tool; the `OpenEXR` and `Imath` packages to read EXR
  files; `imageio` when a heatmap or a crop is written; `Pillow` for
  `compare_native_view.py` and `test_denoiser_contract.py`.
- Built `hyperion.exe` and `theia.exe` for every tool in the "Runs a renderer" column.
- `ffmpeg` on `PATH` for `frames_to_video.py`.
- Node and the pinned install of `tools/mermaid` (`npm ci` there) for
  `check_mermaid.mjs`; network access for `check_vcpkg_advisories.py`.
- `ctest`, `cmake` and a configured build directory for `coverage.py`, `check_tidy.py`
  and the never-compiled check of `check_dead.py`.

The tools keep Vulkan validation on. A GPU is used by one job at a time: run one
render, test suite or comparison, wait for it, then start the next.

## Comparing renders

All comparison tools assume the same inputs:

- The reference is a Hyperion EXR and the candidate is a Theia EXR, both written by
  `--output` (scene-referred linear values, not tone-mapped, denoiser disabled). A PNG
  is never compared.
- Both images have the same resolution and were rendered in the same working color
  space (same `[render]` preset).
- A reference rendered with few samples per pixel is noisy and inflates every
  difference. Budget and limits: see the README, [Budget and limits](../README.md#budget-and-limits)
  under Parity methodology; the batch tools take them from `validation_manifest.toml` below.

### validation_manifest.toml

The manifest is the single source of the compared scene set and its limits. It is
read by `validate_renders.py`, `render_and_validate.py` and `check_vulkan_validation.py`.
The budget and the limits it carries are stated once, in the README
([Budget and limits](../README.md#budget-and-limits)); the table names the keys and what
they decide.

| Key | Decides |
|---|---|
| `reference_template`, `candidate_template` | File name pattern per scene (`{scene}.exr`) |
| `threshold` | The `mean_diff` limit (in 1/255 units) |
| `rel_mse_threshold` | The Rel-MSE limit |
| `rel_mse_eps` | Denominator floor of Rel-MSE (squared luminance) |
| `ssim_threshold` | The SSIM limit |
| `lum_hist_threshold` | The luminance-histogram correlation limit |
| `channel` | Channel compared by the scalar metrics |
| `width`, `height` | The render resolution of the budget |
| `hyperion_spp` | The Hyperion samples per pixel of the budget |
| `theia_frames` | The Theia accumulated frames of the budget |
| `scale_aware` | Scenes routed through the relaxed `scale-aware` mode (none today) |
| `[[scene]] name` | The compared scenes |

The 15 compared scenes are `cornell_classic`, `cornell_spheres`, `cornell_suzanne`,
`cornell_textured_cube`, `dragon_teapot`, `shaderball_metal`, `openpbr_metals`,
`openpbr_specular`, `openpbr_coat`, `shaderball_transmission`, `openpbr_dielectrics`,
`shaderball_subsurface`, `shaderball_emission`, `bunny_shaderball` and `haze`.

The thresholds belong to this budget. When the resolution, the samples per pixel or
the frame count change, measure the clean envelope and the "completely different"
anchors again and recalibrate; the method and the measured values are recorded in
`PLAN.md`, section 7.

### compare_renders.py

Compares one pair of EXR images, prints every metric and decides whether the limits hold.

```text
python tools/compare_renders.py <reference.exr> <candidate.exr> [options]
```

The four limit options default to the parity limits of the README
([Budget and limits](../README.md#budget-and-limits)); the batch tools pass the manifest's
values as overrides.

| Option | Default | Meaning |
|---|---|---|
| `--threshold` | the parity limit | `mean_diff` limit, in 1/255 units |
| `--rel-mse-threshold` | the parity limit | Rel-MSE limit |
| `--ssim-threshold` | the parity limit | SSIM limit |
| `--lum-hist-threshold` | the parity limit | Luminance-histogram correlation limit |
| `--psnr-threshold`, `--relative-threshold` | off | Extra checks, included in the `all` mode when given |
| `--tm-mean-threshold` | off | Tone-mapped mean-diff limit, included in the `all` mode when given |
| `--tonemap {aces,agx}` | aces | Tone mapper for the tone-mapped metrics |
| `--rel-mse-eps` | 1e-2 | Rel-MSE denominator floor |
| `--hist-bins` | 256 | Luminance-histogram bins (plus one bin for black) |
| `--allow-small-ssim` | off | Permit a region smaller than the 11x11 SSIM window (a different, non-windowed statistic) |
| `--gate {all,mean,psnr,relative,any,scale-aware}` | all | Mode of the pass/fail rule |
| `--channel {r,g,b,luminance}` | luminance | Channel of the scalar metrics |
| `--heatmap PATH`, `--no-heatmap` | written next to the candidate | False-color difference image |
| `--signed`, `--signed-heatmap PATH` | off | Signed statistics and a diverging difference image |
| `--mask-box X0,Y0,X1,Y1` | whole image | Restrict all metrics to a normalized sub-rectangle |

Modes:

- `all`: every limit must hold (`mean_diff`, Rel-MSE, SSIM, histogram correlation, plus
  the extra checks that were given). This is the mode the manifest uses.
- `mean`, `psnr`, `relative`: single-metric diagnostics.
- `any`: passes when at least one of the available metrics passes (a loose diagnostic).
- `scale-aware`: passes when `mean_diff` holds, or when the relative mean error is at
  most 2.5 percent and PSNR is at least 20 dB (defaults). Use it for ad-hoc comparisons
  of very bright, transmissive content; the manifest does not route any scene through it.

The loader reads OpenEXR `chromaticities` for Rec.709, Rec.2020, and ACEScg/AP1 and
converts both inputs to canonical scene-linear Rec.2020 before every metric. As required by
OpenEXR, absent chromaticities mean Rec.709. Unknown primaries are rejected rather than guessed.

Metrics:

| Metric | Computed on | Meaning |
|---|---|---|
| `mean_diff` | selected channel, linear | Mean absolute difference, scaled so that 1.0 is 255 |
| `max_diff`, `p99_diff`, `p99.9_diff` | selected channel, linear | Maximum and percentiles of the same difference |
| `MSE`, `PSNR` | selected channel, linear | Squared error; PSNR relative to a peak of 1.0 |
| `rel_mean_%` | selected channel, linear | Mean difference divided by the mean reference value |
| `rel_mse` | selected channel, linear | Mean of `(ref - cand)^2 / (ref^2 + eps)`. The reference alone is the denominator |
| `SSIM` | tone-mapped sRGB (ACES or AgX) | Structural similarity, 11x11 Gaussian window |
| `tm_mean_diff`, `tm_PSNR` | tone-mapped sRGB | Difference and PSNR in the display domain |
| `ictec_dE` | BT.2100 ICtCp | Per-pixel color distance in a perceptually uniform HDR space (1.0 scene-linear is taken as 10000 nits) |
| `lum_hist_corr` | RGB luminance, linear | Pearson correlation of the log-spaced luminance histograms, with one extra bin for black pixels |
| `black_frac` | RGB luminance, linear | Fraction of black pixels in each image (diagnostic) |
| `signed` | selected channel, linear | Mean, 5th and 95th percentile of `cand - ref`; positive means the candidate is brighter |

The `luminance` channel always uses Rec.2020 coefficients. The tone-mapped metrics
mirror the tone mappers in `tonemap.slang`, so SSIM judges the image the display
would show. Identical images score a `mean_diff` of 0, an SSIM of 1 and an infinite PSNR.

Output: one line per metric with its limit, the result of the limit checks and a final
`RESULT` line with `PASS` or `FAIL`. The heatmap is blue for no difference and red for
a large one, scaled by the 95th percentile. The signed heatmap is blue where the
candidate is darker and red where it is brighter.

Exit code: 0 when the limits hold, 1 when they do not or an input is missing or unreadable.

### compare_native_view.py

For a published display image rather than an EXR parity gate: compares two same-sized RGB
images exactly as supplied. It performs no resizing, registration or exposure
normalization. Resize only to make an explicitly labeled preview; a preview is not native
acceptance evidence and this tool does not replace the scene-referred EXR parity contract.

```text
python tools/compare_native_view.py <reference> <candidate> <output_prefix>
```

Both images are converted to RGB; different sizes are a usage error. Output: the metrics
as JSON, printed and written to `<output_prefix>.json` (SSIM on the encoded values, the
mean absolute error in 1/255 units overall and per channel), a side-by-side review image
(`<output_prefix>_side_by_side.jpg`) and the absolute difference as a grayscale image
(`<output_prefix>_diff.png`). Exit code: 0 after the files are written, 2 on a usage error.

### compare_sequences.py

Runs the `all` limit checks on every frame pair of two sequences and aggregates the
results over time. It is the animated counterpart of the still comparison; no learned
or neural video metric is used.

```text
python tools/compare_sequences.py <reference_dir> <candidate_dir> [options]
```

Every `.exr` file in each directory is a frame. Frames are paired by the trailing
`_<index>` of their file name (the pattern written by `--sequence-frames`) when both
directories carry one, otherwise by sorted order. A missing or extra frame index is an
error; the directories are never truncated to the shorter length.

Options: the four threshold options (same defaults as `compare_renders.py`),
`--psnr-threshold`, `--relative-threshold`, `--tm-mean-threshold`, `--tonemap`,
`--channel`, `--gate`, `--hist-bins`, `--rel-mse-eps`, `--allow-small-ssim`.

Output: a table with one row per frame (`mean_diff`, Rel-MSE, SSIM, histogram
correlation, `PASS`/`FAIL`); an aggregate per metric with its mean, its worst value and
the frame it occurs on, and the change from the first to the last frame (a drift that
builds up over time shows here); the list of failed checks.

Exit code: 0 when every frame passes, 1 otherwise. One failing frame fails the sequence.

### validate_renders.py

Compares a set of scene-named EXR pairs with the manifest's limits.

```text
python tools/validate_renders.py <reference_dir> <candidate_dir> [options]
```

Options: `--manifest`, `--scene NAME` (repeatable; replaces the manifest's scene list),
`--scale-aware NAME` (repeatable), `--reference-template`, `--candidate-template`,
the threshold options of `compare_renders.py` as overrides, `--rel-mse-eps`,
`--hist-bins`, `--channel`, `--heatmap-dir`, `--no-heatmap`, `--fail-fast`.

Output: one line per scene with `PASS` or `FAIL` and its `mean`, `relmse`, `ssim`,
`hist` and `blackd` values, then `summary: N passed / M failed`. A missing EXR or a
resolution mismatch counts as a failure and prints the reason.

Exit code: 0 when every scene passes, 1 otherwise.

### render_and_validate.py

Renders every manifest scene with both renderers and compares the batch. This runs the
complete parity comparison.

```text
python tools/render_and_validate.py <hyperion_exe> <theia_exe> <output_root> [--manifest PATH] [--scene NAME] [--no-validate] [--timeout SECONDS]
```

For each scene it runs, with validation on:

```text
hyperion.exe --scene <scene> --spp <hyperion_spp> --output <output_root>/<scene>/hyperion.exr --width <width> --height <height>
theia.exe    --scene <scene> --no-postfx --offscreen-frames <theia_frames> --output <output_root>/<scene>/theia.exr --width <width> --height <height>
```

`--no-validate` only renders. The values come from the manifest. The comparison step passes
file patterns that use a backslash as separator, so it works on Windows.

Every process, the two renders of a scene and the comparison, runs under a timeout
(`--timeout`, default 1800 s), so a renderer that hangs under machine load cannot hang the
sweep. A renderer that exceeds it is terminated, and the run ends with exit code 1 and one
message that names the scene; a renderer that exits non-zero ends the run the same way,
naming a clean refusal (exit code 1) or a failure. Nothing partial is compared.

Exit code: 0 when the renders and the comparison succeed, 1 on a timeout, a renderer exit
or a failed comparison.

### check_vulkan_validation.py

Runs both renderers over a scene set with validation on and fails a run on any validation
message in its output and on any warning or error line logged by the application.

```text
python tools/check_vulkan_validation.py [--theia PATH] [--hyperion PATH] [--manifest PATH]
    [--scene NAME] [--glare-scenes NAME] [--width N] [--height N] [--frames N] [--glare F]
    [--window-seconds N] [--renderers theia,hyperion]
```

Defaults: the executables are expected next to this repository in `Theia/build` and
`Hyperion/build`; the scene set is the manifest; the resolution is the manifest's;
`--frames` is 4 (accumulation frames for Theia, samples per pixel for Hyperion);
`--glare` is 0.1; the glare scenes are the scenes of the manifest; `--window-seconds` is 0.

The lens glare is a stage of the host that both renderers share, but it scatters the
light of the scene. Every scene of the manifest (or every scene named with
`--glare-scenes`) is captured a second time with `--glare F`, once per renderer, with the
mode `glare`; a scene that is not rendered gets no glare run. `--glare 0` skips these
runs. With `--window-seconds N` the window of these scenes is opened with the glare as
well (mode `win+glare`). `tools/test_check_vulkan_validation.py` checks the scene set
of the glare runs without rendering.

A line in a renderer's output fails the run when it contains one of these patterns: `VUID-`, `UNASSIGNED`, `Vulkan warning`, `Vulkan error`, `][WARN]`, `][WARNING]` or `][ERROR]` (the logger writes lines as `[TAG][LEVEL] message`; an application warning or error fails the run, an information line does not). Two kinds of warning describe the machine, not the renderer, and are counted as advisories instead (`memory pressure:` host-commit and foreign-GPU-memory lines, and the pre-capture `GPU memory heap ... of budget` advisory): another process holding memory must not fail the gate. An offscreen run also fails when the renderer exits with an error or does not finish within `OFFSCREEN_TIMEOUT_S` seconds, which is Harmonia's pipeline-creation bound (`kCreationWaitTimeoutNs`, 1200 s) read from `src/harmonia/core/OneShot.hpp` plus a 60 s margin; `test_check_vulkan_validation.py` pins the relation.
With `--window-seconds N` the
interactive window is also opened for N seconds per scene and its output is checked the
same way.

Output: a table (renderer, scene, mode, result, number of offending lines, time, note),
the first offending line per failed run, then `N/M runs clean` and
`Zero Vulkan validation warnings/errors.` The captures are written to a `_vk_logs`
directory beside this file.

Exit code: 0 when every run is clean, 1 when a run fails, 2 when an executable is missing.

### check_consistency.py

Decides whether Theia's remaining difference to Hyperion is noise or bias. It renders
Theia at increasing frame counts with `--no-postfx` and renders a Hyperion reference.

```text
python tools/check_consistency.py <theia_exe> <hyperion_exe> <output_dir> --scene NAME
    [--frame-scales 64 256 1024] [--hyperion-spp 1024] [--bias-threshold 4.0]
    [--width 320] [--height 240] [--skip-hyperion] [--reuse] [-- --extra theia args]
```

Two checks:

1. Variance rate. With at least three frame counts, the `mean_diff` between
   consecutive accumulations is compared from one step to the next. Quadrupling the
   frame count should halve it; the ratio of the two differences must lie in
   [0.30, 0.85]. A lower ratio means the samples are correlated (bias appearing as
   variance); a higher one means no improvement.
2. Bias floor. `mean_diff` between the largest Theia accumulation and the Hyperion
   reference must not exceed `--bias-threshold` (4.0, in 1/255 units).

Output: the pairwise differences, the ratios with their result, the bias floor with
its result and a summary. Files are written as `theia_<frames>f.exr` and
`hyperion_<spp>spp.exr` in the output directory; `--reuse` uses files already there.

Exit code: 0 when both checks hold, 1 otherwise. On a scene lit by a sun or an
environment map the reference needs many more samples; a reference that is itself
noisy fails the bias floor without indicating a defect.

### test_denoiser_contract.py

Checks the two-tier output contract: a capture must not depend on the denoiser.

```text
python tools/test_denoiser_contract.py <hyperion_exe> <theia_exe> <output_dir>
    [--scene NAME] [--width 320] [--height 240] [--hyperion-spp 8] [--theia-frames 8]
    [--skip-renderer hyperion|theia]
```

For each renderer it renders the same scene twice, once plainly and once with the
denoiser explicitly requested (`--denoiser-strength 0.9 --denoiser-iterations 4
--denoiser-history`), and requires the two EXR files to be pixel-identical. For Theia
it also checks a capture made with `--no-postfx`. Low sample counts are enough: the
test is about determinism, not convergence.

Exit code: 0 when every pair is identical, 1 otherwise.

### frames_to_video.py

Encodes a numbered image sequence into an H.264 video.

```text
python tools/frames_to_video.py <input_dir> <output.mp4> [--fps N | --interval-ms X] [--pattern "*.png"] [--crf N]
```

Frames are ordered by the trailing `_<index>` of their file names, not alphabetically.
`--fps` (default 30) suits captures on the tick grid. `--interval-ms` takes the value
of `--capture-every-ms`, so the playback duration equals the captured time range (10
frames every 100 ms give a 1.0 s video at 10 fps). `--crf` (default 18) sets the
quality. Odd dimensions are padded to even ones.

## Repository checks

The scripts of this section are the repository checks: the module contract, the
seam gate, the documentation gate, dead code, clang-tidy, coverage, the Mermaid gate
and the dependency-advisory gate. The first seven are vendored in every repository of
the family; the advisory gate lives here, and the other repositories run it from the
Harmonia checkout next to them.

### check_arch.py

Checks the include graph of the sources against the contract in `ARCHITECTURE.md`:
only declared dependencies, the layer order, every file in a declared module, no
include cycles, headers opening their namespace, a size limit per file, and no drift
of the generated diagrams. The rules and their meaning are described in that document.

```text
python tools/check_arch.py [--repo DIR] [--doc FILE] [--report] [--json]
python tools/check_arch.py [--repo DIR] [--doc FILE] --diagram      # regenerate the diagrams
python tools/check_arch.py --derive [--scan DIRS] [--out FILE]     # draft a contract from the sources
python tools/check_arch.py --selftest
```

Output: the violations, one per line. `--report` adds the layer stack and the measured
module graph; `--json` prints the summary as JSON. The code-smell indicators
(hub, pass-through, orphan modules) are reported only; they never fail a run.

Exit codes: 0 clean, 1 violations, 2 configuration or usage error, 77 skipped.
The same check is registered as the ctest `test_arch` (label `analysis`) in every checkout
(the engine is vendored in this directory) and runs as a step of the CI lint job.

### check_docs_refs.py

Checks every tracked Markdown file for references that resolve to nothing: a relative link
whose target does not exist, and (with `--strict`) a backticked repository path that names
no tracked file. Truth is the clean checkout (`git ls-files`), so an ignored or generated
file does not count. The repository's settings are in `.check-docs-refs.toml` at the root:
which extensions and path prefixes are references, which files and directories are skipped,
which paths are generated artifacts, and which sibling repositories are trusted.

```text
python tools/check_docs_refs.py . [--strict] [--local] [--config FILE]
python tools/check_docs_refs.py --selftest
```

`--local` resolves against the working tree instead of the clean checkout. Without
`--strict` a dangling path is a warning; with it, a finding.

Exit codes: 0 clean, 2 findings, 1 usage or I/O error, 77 selftest skipped. The same check
is registered as the ctest `test_docs_refs` (label `analysis`) in every checkout and runs as
a step of the CI lint job.

### check_dead.py

Its CPU receipts run as `tools/test_check_dead.py` (`test_check_dead`, label `analysis`,
always registered): synthetic trees including a case-sensitive filesystem simulation, since a
scanner that lowercases paths must still open files by their exact on-disk case.

Finds code that nothing uses.

```text
python tools/check_dead.py [--repo DIR] [--family DIR] [--report]
python tools/check_dead.py --version
```

| Check | Finding |
|---|---|
| Orphan headers | A header that no file includes |
| Never compiled | A source file that is neither in the newest compile database nor named in any CMake file |
| FetchContent | A declared dependency that is never made available |

`--family DIR` gives an orphaned header a second chance: when a sibling repository
under DIR includes it, the header is listed as a cross-repo consumer instead of a
finding. Every finding needs a decision before anything is deleted. A justified
finding goes into `check_dead.exceptions` in this directory, one line per entry:

```text
<check> <path-or-name> <reason>
```

Exit codes: 0 clean, 1 findings, 77 nothing scanned. The same check is registered as
the ctest `test_dead` (label `analysis`) where the sibling checkouts exist next to the
repository; a checkout without siblings (a CI runner) skips the registration, because the
family mode is what keeps a cross-repo header from being reported. `--version` prints the
version of the check (`check_dead 1.1.3`).

### check_seams.py

The seam gate (the same file in every repository of the family). A seam is an interface two
parts of the family agree on; the gate turns the major seams of this repository's `PLAN.md`
("Architecture seams") into include rules, so a seam is checked on every build instead of
remembered. The rules live in the per-repository contract `tools/check_seams.toml` as
`[[seam]]` tables (`name`, `scope`, `forbidden`, `allowed`, `permitted`); nothing is
per-repository in the script. In this repository three rules hold. Two are on seam 1 (the scene description interface): the description's reader layer (`Aether/src/aether/format/`, its parsers
and CPU evaluation) is included by the files of the reader module the contract allow-lists
(`src/harmonia/scene_reader/`, the implementation of `ISceneReader` and `ISceneEvaluation`) and
never by a header, so a reader cannot reach a file through an include chain; every other file
includes the plain-data layer (`Aether/src/aether/types/`) instead. Tests are out of scope: a test
may include the reader to test it. The third is on seam 2 (the render interface): no SDL header outside the
window host files (`src/harmonia/app/App.hpp`, `src/harmonia/app/AppDetail.hpp`) and the context that creates
a window's surface (`src/harmonia/vulkan_init/Context.*`) - `RenderSession` and `ISessionClient` are headless.

```text
python tools/check_seams.py [--repo DIR] [--contract FILE]
python tools/test_check_seams.py
```

Output: one `info  seam <name>: <n> files in scope` line per rule, then one
`seam  <name>: <file>:<line>: #include "<path>"` line per finding and
`check_seams: <n> finding(s) - ...`; a clean run ends with `check_seams: clean (<n> files,
<n> rule(s))`.

Exit codes: 0 clean, 1 findings or a broken contract, 77 no contract or nothing scanned
(skipped). The same check is registered as the ctest `test_seams` (label `analysis`) and its
receipts on synthetic trees as `test_check_seams`; the CI lint job runs the gate.
`tools/test_check_seams.py` needs no build and no GPU.

### check_tidy.py

Runs clang-tidy in parallel over every project translation unit in the compile
database and sorts the findings as the `.clang-tidy` file demands: `clang-diagnostic`,
`clang-analyzer` and `bugprone` findings fail the run; `modernize`, `performance` and
`portability` findings are summarized. clang-tidy is looked up in the newest Visual
Studio installation. The complete output is written to `build/clang_tidy.log`.

```text
python tools/check_tidy.py [--db PATH] [--jobs N]
```

Without `--jobs`, the number of parallel clang-tidy processes is
`min(cpu_count - 2, HARMONIA_CPU_THREADS)`: the family's CPU headroom cap, half of the
machine's logical CPUs and at most 8 (18 processes on a 20-thread machine before), or the
whole-number value of `HARMONIA_CPU_THREADS` between 1 and 1024. The lane is the heaviest
CPU load the family produces, so it leaves half of a shared machine to other work; an
explicit `--jobs N` is taken as given.

Exit codes: 0 clean, 1 failing findings, 77 when clang-tidy or the database is missing.
Also registered as the ctest `test_tidy` (label `analysis`).

### coverage.py

Builds an instrumented tree, runs the test suite, merges the profiles and prints a
line coverage report for the sources.

```text
cmake -S . -B build/coverage -G Ninja -DCMAKE_BUILD_TYPE=Release <compiler and toolchain flags> -DHARMONIA_COVERAGE=ON
python tools/coverage.py [--build DIR] [--skip-build] [--show]
```

The option requires Clang (GNU builds are configured with `--coverage` flags, but the
report needs `llvm-profdata` and `llvm-cov`, which the script looks for next to the
compiler and then on `PATH`). The default build directory is build/coverage; the
generator, compilers and toolchain are copied from the main build when it exists.
`--show` prints annotated sources instead of the summary.

Exit codes: 0 report produced, 1 test or coverage failure, 77 LLVM tools missing,
2 usage problem.

### check_mermaid.mjs

The diagram gate. `tools/mermaid/` pins Mermaid 13 (`package.json`, `package-lock.json`); install
it once with `npm ci` in that directory. The script parses and renders every Mermaid block of
the tracked Markdown files of the repository with Mermaid v13 and the grid layout, so a diagram
that does not render fails before it is pushed.

```text
node tools/mermaid/check_mermaid.mjs ..            # the whole repository
node tools/mermaid/check_mermaid.mjs .. --only=<file:line substring>   # a subset
node tools/mermaid/check_mermaid.mjs .. --svg=<dir>                   # also write the rendered SVGs
```

Output: one line per block (`OK` or `FAIL` with the parser message and the block's file and line),
then the counts. Exit codes: 0 clean, 1 a block failed, 2 usage or an unclosed fence. The CI lint
job runs it as the step "Mermaid diagrams (v13)"; ctest registers it as `test_mermaid` (label
`analysis`) where Node and the install exist.

### check_vcpkg_advisories.py

The dependency-vulnerability gate. It resolves the transitive closure of the
repository's `vcpkg.json` (host tools included) to the versions the `builtin-baseline`
pins and queries every (port, version) pair against the OSV `vcpkg` ecosystem. A pinned
closure member with a known advisory fails the gate: a vulnerable version is upgraded or
replaced, never shipped silently. The `vcpkg` source is sparse, so a control query
against a data-rich ecosystem runs first; when it reports no advisory the gate fails
instead of passing as a clean scan. The script needs network access.

```text
python tools/check_vcpkg_advisories.py [path/to/vcpkg.json] [--baseline <sha>] [--json] [--quiet]
```

Without a manifest path the `vcpkg.json` of the repository is read; `--baseline`
overrides the `builtin-baseline` commit. Output: the manifest, the baseline and the size
of the pinned closure, the control probe, then one `FINDING <port>@<version>` line per
advisory (`--quiet` prints the findings only, `--json` the same as JSON).

Exit codes: 0 no advisory affects the pinned closure, 1 at least one closure member has a
known advisory, 2 environment problem (network, manifest or registry failure, or a failed
control probe). The CI lint job runs it as the step "vcpkg advisories (OSV)"; the other
repositories of the family run this copy against their own `vcpkg.json`.

## Driver capability checks

### check_vk_extensions.py

Lists the KHR and EXT extensions of the installed driver and compares them with every
`VK_KHR_*` and `VK_EXT_*` name written in `PLAN.md` and `AGENTS.md`. Run it after every
driver or SDK update and record the counts in `PLAN.md`, section 5.8.

```text
python tools/check_vk_extensions.py [--sdk DIR] [--dump FILE] [--list-unadjudicated]
```

`vulkaninfoSDK` is found through `--sdk`, the `VULKAN_SDK` variable or the newest
directory under `C:/VulkanSDK`. `--dump` reads a saved output instead. A name ending
in an underscore stands for a family (`VK_KHR_video_` matches every video extension).

Output: the number of device extensions, how many of them are KHR or EXT, how many
doc-named names exist and how many are device-level, and with `--list-unadjudicated`
every device extension that no document names. A name that the driver lacks entirely
is listed under `MISSING from the driver entirely`.

Exit codes: 0 every doc-named extension is available, 1 a doc-named extension is
missing, 2 the environment is unusable.

### check_slang_ngsm.py

Compiles five small kernels with the SDK's `slangc` and lists the SPIR-V capabilities
they emit. It answers whether the Slang compiler can already use the next-generation
shader-model extensions (`VK_KHR_shader_untyped_pointers`,
`VK_EXT_shader_replicated_composites`, `VK_EXT_shader_64bit_indexing`,
`VK_EXT_shader_long_vector`). Each kernel is checked with `spirv-val`; when available,
`spirv-dis` supplies the capability list.

```text
python tools/check_slang_ngsm.py [--sdk DIR]
```

Without `--sdk` the script reads the `VULKAN_SDK` variable. It expects the Windows SDK
layout, with the tools in the `Bin` directory of the SDK.

Output: one line per probe with its status (`REJECTED by slangc`, `spirv-val FAILED`
or `compiled+valid`), then a matrix for the record in `PLAN.md`, section 5.8.

Exit code: 0 when the probe ran, whatever the individual results are.

## Reference values and test receipts

### sms_curved_oracle.py and curved_oracle.json

Solves a curved-glass chain in double precision with NumPy: a receiver, two
refractions through one sphere and a light. The result includes the two surface
points with their derivatives and the geometric factor obtained by finite
differences. The values in `curved_oracle.json` are the independent reference of the
curved geometric-term test in `test_sms.cpp`.

```text
python tools/sms_curved_oracle.py [output.json]
```

Without an argument the script overwrites `curved_oracle.json` in this directory.

### texture_coordinates_oracle.py

The independent Python reference of the per-map texture coordinates that the shipped shader
function `textureCoordinates` (`shaders/gpu_types.slang`) evaluates: the UV transform and the
`box`, `sphere` and `tube` projections of the Aether format. Two references, neither written from
the shader: the Cycles source of Blender build `c90c5498ec8d` (`texco_remap_square`,
`svm_node_tex_image_mapping`, `svm_node_tex_image_box` in Cycles' kernel svm/image.h,
`map_to_sphere` / `map_to_tube` in Cycles' util/math_float3.h), transcribed in Blender's
Z-up object space, and the probes of a Blender CPU render (Blender 5.4.0 Alpha, Cycles, a unit
cube with a 4×4 cell image under each projection on its top, front and right faces). The script
proves the Blender to Aether axis conversion (Blender `(x, y, z)` is Aether `(x, z, -y)`) and the
V flip (the engine samples the first row of an image at `v = 0`, Blender the last) on every case
and a grid of points, checks that the source formulas reproduce every cell Blender rendered and
that the Aether-axis lookup lands on the same texel of the file, and emits the cases and the 128
render probes for `tests/component/test_texture_coordinates.cpp` into
`tests/fixtures/texture_coordinates_oracle.inc`.

```text
python tools/texture_coordinates_oracle.py [--check]
```

Without `--check` the script rewrites the header. With `--check` it compares the header with
the reference and fails when they differ (ctest `test_texture_coordinates_oracle`, label
`analysis`), so the committed oracle cannot drift. Exit codes: 0 written or up to date,
1 a failed axis conversion, a render probe the formulas do not reproduce, or a differing header.

### dn3m4_receipt.py

Evaluates the production-scene convergence test of the denoiser
(`SceneOutputCopyPass_DN3M4ProductionSceneConvergence` in
`test_scene_output_copy_pass_dn3m4.cpp`) against its acceptance limits. The test is
skipped unless `HARMONIA_DN3M4_DIR` names a prepared directory, so the default suite
does not depend on it.

1. Prepare the directory with raw Theia captures named `<scene>_raw_<spp>.exr` for
   `dragon_teapot` and `cornell_classic` at 16, 64, 256, 1024 and 4096 samples per
   pixel. A capture is raw accumulation because `--output` disables the denoiser.
2. Run the component test with `HARMONIA_DN3M4_DIR` set to the directory. It runs the
   shared denoiser pass over every image in two modes and writes
   `out/<scene>_cw_<spp>.exr` (the default constant-weight blend) and
   `out/<scene>_cv_<spp>.exr` (the converging blend).
3. Evaluate:

```text
python tools/dn3m4_receipt.py --dir <HARMONIA_DN3M4_DIR>
```

The reference is the raw 4096-sample image of the same scene. All errors are Rel-MSE
against it. Acceptance, per scene:

1. The raw Rel-MSE falls about as 1/samples: the log-log slope over 16 to 1024 samples
   lies in [-1.3, -0.7], and the values do not increase from one sample count to the
   next (a rise of up to 5 percent is tolerated).
2. The default constant-weight blend crosses over: its Rel-MSE reaches at least 1.1
   times the raw Rel-MSE at 256 or 1024 samples, and at 4096 samples it is at least
   5 times the converging blend's Rel-MSE.
3. The converging blend is never worse than 1.1 times raw up to 1024 samples and ends
   below half the constant-weight blend at 4096 samples.

Output: one summary line per scene with the measured values and `PASS` or `FAIL`, then
the overall result. In the `out` directory it writes `<scene>_curves.csv` (mode,
sample count, Rel-MSE), signed difference images for both modes at 1024 and 4096
samples, and tone-mapped crops of the three modes at 4096 samples.

Exit code: 0 when every check passes for every scene, 1 otherwise.
