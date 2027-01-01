# Harmonia

[![Build](https://github.com/McNopper/Harmonia/actions/workflows/build.yml/badge.svg?branch=main)](https://github.com/McNopper/Harmonia/actions/workflows/build.yml)

The shared Vulkan foundation of the two renderers of the family,
[Hyperion](https://github.com/McNopper/Hyperion) (the offline path tracer, the reference
renderer) and [Theia](https://github.com/McNopper/Theia) (the real-time renderer). It holds
everything the two renderers need except the renderer itself and the
[Aether](https://github.com/McNopper/Aether) file format: the application host, scene
loading, the OpenPBR material model and path-integration shaders, tone mapping and
presentation, and the tools that compare the two renderers.

> *[Harmonia](https://en.wikipedia.org/wiki/Harmonia) is the Greek goddess of harmony
> and concord, who reconciles opposing forces into a unified whole.* The library unifies
> the two renderers on one foundation: Vulkan core, GPU scene upload, color management,
> tone mapping and SDR/HDR presentation.

```mermaid
---
config:
  layout: grid
---
flowchart LR
    SM["slang-math<br/>math"]@{ row: 2, column: 1 }
    A["Aether<br/>file format"]@{ row: 2, column: 2 }
    H["<b>Harmonia</b><br/>shared Vulkan library (this repository)"]@{ row: 3, column: 3 }
    Hy["Hyperion<br/>offline path tracer · reference renderer"]@{ row: 2, column: 4 }
    T["Theia<br/>real-time renderer"]@{ row: 4, column: 4 }
    SM --> A
    SM --> H
    A --> H
    H --> Hy
    H --> T
```

The repositories live next to each other, and each dependency points to the left:
slang-math is used by Aether and Harmonia, Aether by Harmonia, Harmonia by both
renderers. The renderers never depend on each other.

## Contents

- [Scope](#scope)
- [Repository layout](#repository-layout)
- [How a frame is rendered](#how-a-frame-is-rendered)
- [Command-line flags](#command-line-flags)
- [Scene loading](#scene-loading)
- [Material model — OpenPBR Surface v1.1.2](#material-model--openpbr-surface-v112)
- [Shared shaders](#shared-shaders)
- [Presentation stages and the two-tier output contract](#presentation-stages-and-the-two-tier-output-contract)
- [Lens glare](#lens-glare)
- [Device layer](#device-layer)
- [Parity methodology](#parity-methodology)
- [Testing](#testing)
- [Building](#building)
- [Consuming Harmonia](#consuming-harmonia)
- [Conventions](#conventions)
- [Where to read more](#where-to-read-more)
- [Dependencies](#dependencies)
- [References](#references)

## Scope

| Area | What it contains |
|------|-----------------|
| Application host | `harmonia::app::RenderSession`: the frame orchestration without a window - device, frame slots, scene loading, the scene stages, the offscreen capture and the one animation clock. `harmonia::app::App`: the window host (SDL window, swapchain, display tone mapper, present loop) that drives a session with itself as the client. A renderer plugs in through `harmonia::app::IRenderer` and the hooks of `harmonia::app::ISessionClient` |
| Vulkan core | Context and device creation, capability probes, buffers, images, command pools, barriers, shader modules, logging |
| Shared GPU types | `GpuVertex`, `GpuMaterial`, `GpuLight`, `GpuEmissiveTriangle`, `CameraData`, `PushConstants` and the `Tonemapper` / `LightType` enumerations |
| Scene | Loader, material library, textures, procedural geometry, IBL probe, lights, per-frame vertex deformation |
| Ray-tracing scene state | Acceleration structures, opacity micromaps, TLAS build and refit, emissive-triangle collection |
| Render passes | Accumulation, denoiser, lens glare, specular manifold sampling (SMS), tone mapping |
| Color management and tone mapping | Three linear working color spaces, Rec.2020 (default), Rec.709 and ACEScg (`lin_ap1_scene`); five tone mappers, the ACES fit of Stephen Hill, AgX, Reinhard, Hable and the full ACES 1.0 SDR Video transform |
| Presentation | Swapchain with six outputs: SDR, linear SDR, Display P3, scRGB, HDR10 and HLG. The tone mapper is applied for the SDR and Display P3 outputs (the full ACES transform also for linear SDR); HDR10, HLG and scRGB use their own transfer functions |
| Shared Slang modules | The OpenPBR BSDF, the path integrator, the medium walk, the distance haze, environment-map sampling, RNG and math helpers |
| Image I/O | PNG and JPEG loading, EXR loading and saving with chromaticities (OpenImageIO) |
| Tools | The comparison, validation and analysis scripts in `tools/` |

Harmonia does not contain a renderer or a renderer's GPU scene. Hyperion's scene is
built around index buffers and a ray-tracing pipeline, Theia's around meshlets and mesh
shaders; each carries its own `Scene` and instance layout. The two applications are
thin subclasses of `harmonia::app::App` that inject their renderer. Only code that both
renderers use identically lives here.

## Repository layout

| Path | Content |
|------|---------|
| `src/harmonia/` | The shared vocabulary: `DeviceContext.hpp`, `GpuTypes.hpp` |
| `src/harmonia/utils/` | Color spaces, tone mapping, math helpers, RNG, output color space |
| `src/harmonia/core/` | Buffers, images, command pools, barriers, shader modules, descriptor-buffer writer, host image upload, logger, pipeline binary cache |
| `src/harmonia/vulkan_init/` | Instance, validation layer, physical-device selection, device creation, capability probes, debug utilities, device-fault reporting |
| `src/harmonia/rt/` | Acceleration structures, TLAS builder, opacity micromaps |
| `src/harmonia/scene_reader/` | The reader port of the scene description interface: `ISceneReader` (files to `aether::types`), `ISceneEvaluation` (a description and a time to the evaluated state) and `AetherSceneReader`, their implementation over Aether's reader layer |
| `src/harmonia/scene/` | Scene loader, material library, textures, meshes, geometry, lights, IBL probe, procedural geometry, deformation pass |
| `src/harmonia/scene_rt/` | The ray-tracing side of a scene: triangle meshes, analytic spheres, TLAS build, refit and update policy, emissive triangles |
| `src/harmonia/renderer/` | Camera, camera assembly, shared descriptors, ray-tracing pipeline helper |
| `src/harmonia/pipeline/` | Render-pass interface, accumulation pass, denoiser pass, glare pass, SMS pass |
| `src/harmonia/presentation/` | Swapchain, tone mapper, image capture |
| `src/harmonia/app/` | The window host `App`, the headless `RenderSession` and its client interface `ISessionClient`, CLI parser and configuration, offscreen capture, frame synchronization, frame completion, the green-screen renderer |
| `shaders/` | Shared Slang modules and the entry shaders Harmonia compiles |
| `tools/` | Comparison, validation and analysis tools, the repository gates (architecture contract, documentation references, Mermaid diagrams, vcpkg advisories) and the Python reference of the texture coordinates (`texture_coordinates_oracle.py`); see [tools/README.md](tools/README.md) |
| `tests/` | Unit, component and integration tests; the SMS fixtures are in `tests/assets/sms` |
| `cmake/` | Platform flags, Vulkan SDK discovery, the Slang compile rule (`CompileShaders.cmake`), the cppcheck integration (`cppcheck.cmake`) |
| `papers/` | Links to the papers behind the implemented techniques |

The directories form a layer stack. An include may only point to a lower layer and only
along a declared dependency. [ARCHITECTURE.md](ARCHITECTURE.md) describes the architecture of
the whole engine top-down (system, software, detailed design; static and dynamic views) and holds
Harmonia's checked layer contract.

## How a frame is rendered

```mermaid
---
config:
  layout: grid
---
flowchart TB
    R["Renderer<br/>Hyperion or Theia"]@{ row: 1, column: 3 }
    C["Frame completion<br/>optional continuations"]@{ row: 2, column: 3 }
    A["Accumulation pass"]@{ row: 3, column: 3 }
    D["Denoiser pass<br/>interactive window only"]@{ row: 4, column: 3 }
    G["Glare pass<br/>with --glare"]@{ row: 5, column: 3 }
    T["Tone mapper"]@{ row: 6, column: 3 }
    S["Swapchain image"]@{ row: 7, column: 3 }
    F["EXR, and PNG with the glare<br/>(offscreen capture)"]@{ row: 7, column: 4 }
    R --> A
    C --> A
    A --> D
    D --> G
    G --> T
    T --> S
    A -->|"offscreen capture"| F
    T -->|"offscreen capture"| F
```

1. **Start-up** (`App::run`). The window host creates an SDL window (hidden when `--output`
   is set) and a `RenderSession` (`src/harmonia/app/RenderSession.hpp`) with that window and
   itself as the client. The session creates the Vulkan context with the validation layers
   on by default, the pipeline binary cache, a command pool, the shared descriptors, the HDR
   image (`RGBA32F`, scene-referred linear values in the working color space) and the frame
   slots with their timeline; the host adds the swapchain, the per-image synchronization,
   the display tone mapper and the display stages. The host then calls the renderer's
   `onInitialize()`, loads the scene through the session and starts the offscreen capture or
   the interactive loop. A host without a window creates the session with no window - no SDL
   call anywhere on that path - and drives the same session directly
   (`tests/integration/test_render_session_headless.cpp`).
2. **Scene load** (`App::loadScene` resolves the path, `RenderSession::loadScene` loads it).
   Described under [Scene loading](#scene-loading).
3. **Render** (`RenderSession::renderSceneReferred`). The renderer records its commands into the
   HDR image and leaves it in `VK_IMAGE_LAYOUT_GENERAL`. When the renderer needs more
   than one GPU submission for a frame, it provides a frame-completion adapter: the
   session submits the first part, waits for it and records the continuations until the
   adapter reports that the frame is ready. Only completion and error status are read
   back; workgroup counts stay on the GPU. A scene with a `[haze]` section has its
    distance haze applied here, by the renderer, to the radiance of every camera ray
    through the shared module `shaders/haze.slang`. Then the scene stages run: accumulation
   (a running average over the frames) and, in the interactive window, the denoiser.
4. **Present** (`App::presentFrame`). With `--glare` above zero the glare pass of the session
    computes the lens glare of the frame. The tone mapper converts the denoised image, or the
    HDR image when the denoiser is off, adds the glare to it and writes the swapchain
    color space; the image is presented. The shared order inside a frame is: renderer,
    scene stages, glare, tone map. A resize recreates the swapchain, the images, the
    passes and the renderer's resources.
5. **Capture** (`RenderSession::captureOffscreen`). Described under
   [Offscreen capture](#offscreen-capture).

The same three sequences as diagrams (start-up, a frame in the window, the capture), the
window lifecycle and the memory and GPU-time guards are in
[ARCHITECTURE.md](ARCHITECTURE.md#a-frame-in-the-window): the session calls the renderer
through `IRenderer`, `IFrameCompletion`, `ISceneBuilder` and `SceneBase`, which are listed under
[Static view of the interfaces](ARCHITECTURE.md#static-view-of-the-interfaces).

## Command-line flags

Both renderers parse their command line with `CliParser::applyCommonArg` in
`src/harmonia/app/CliParser.cpp`, so every flag below works in Hyperion and in Theia.
Each renderer adds its own flags: Hyperion has `--spp` and `--depth`, Theia has its
renderer switches (for example `--sms-mode`, `--no-restir-pt`, `--no-taa`). An
argument that does not start with a dash also names the scene. A flag that neither
Harmonia nor the renderer knows stops the program with an error (exit code 2).

The defaults below are the effective defaults of both renderer applications: `AppConfig` in
`src/harmonia/app/AppConfig.hpp` defaults to 1920×1080, which both renderer `main` functions
override to `kDemoWidth` × `kDemoHeight` (1024×768) before `CliParser` runs.

### Scene, output and resolution

| Flag | Default | Effect |
|------|---------|--------|
| `--scene <path>`, `-s <path>` | `cornell_classic` | The scene to load. The path is resolved as described under [Scene loading](#scene-loading) |
| `<path>` (argument without a flag) | | Also names the scene; the last one given wins |
| `--output <file>`, `-o <file>` | none | Headless capture: no window is shown, the image is rendered, written to the file and the program exits. See [Offscreen capture](#offscreen-capture). There is no `--offscreen` flag |
| `--width <n>` | 1024 | Width of the window and of the rendered image, in pixels. A value below 1, or one that does not parse, becomes 1 |
| `--height <n>` | 768 | Height, handled like the width |
| `--validation` | on | Enable the Vulkan validation layers (the default). Context creation fails when `VK_LAYER_KHRONOS_validation` is not installed |
| `--no-validation` | | Disable the validation layers. The validation layers stay on for every test, tool and parity run; this flag exists for interactive use on a machine without the layer |

### Offscreen capture

These flags take effect together with `--output`.

| Flag | Default | Effect |
|------|---------|--------|
| `--offscreen-frames <n>` | 4 | Number of frames accumulated into one output image. In a sequence this is the count per output frame. Hyperion takes the count from its `--spp` flag instead |
| `--sequence-frames <N>` | 0 | Render N animation frames instead of one image. Each output frame is an independent accumulation. 0 keeps the single capture. See [Animation capture](#animation-capture) |
| `--frame <N>` | 0 | Start the animation clock at frame N. Output frame k of a sequence renders animation frame N + k; the interactive window starts at frame N |
| `--capture-every-ms <ms>` | 0 | Sample the animation every M milliseconds of animation time (M is the value), instead of once per animation frame. Requires `--sequence-frames`; without it the capture stops with an error. Must be greater than 0 |
| `--start-seconds <s>` | derived | First captured time, in seconds (0 or greater). When not given, the time is N divided by the animation frame rate, where N is `--frame` |
| `--shutter <f>` | 0 | Motion blur for a sequence: the fraction of one frame interval during which the shutter is open (0.5 is a 180 degree shutter). Each accumulated frame of an output frame then renders at its own time inside the exposure. Requires `--sequence-frames`, `--time-samples` of at least 2, and at least as many `--offscreen-frames` as `--time-samples`. Values outside 0 to 1 are rejected |
| `--time-samples <n>` | 1 | Number of times per output frame at which the accumulation frames are spread over the open shutter. Each needs one accumulation frame. Values above 1 require `--shutter` greater than 0 |
| `--aov` | off | Also write `<stem>_aov.exr` for an OpenEXR `--output` path: a 27-channel EXR with `Combined` (raw beauty) and the eight light-path buckets. See the capture rules below and [LIGHT_PATH_AOV_DESIGN.md](LIGHT_PATH_AOV_DESIGN.md) |

For `--offscreen-frames`, `--sequence-frames`, `--frame`, `--frames-per-flip`,
`--time-samples`, `--rng-seed`, `--denoiser-iterations`, `--capture-every-ms`,
`--start-seconds`, `--shutter`, `--glare` and `--glare-threshold`, a value that does
not parse is reported as an error and the default stays unchanged.

**Offscreen capture.** With `--output`, the host renders the requested number of
frames into the HDR image and saves it:

- A path ending in `.png` writes only the PNG.
- A path with any other extension must name the OpenEXR writer (`.exr`): it writes the
  scene-referred EXR (linear, 32-bit float RGB, tagged with the chromaticities of the
  working color space) and a PNG with the same stem. A path that resolves to another
  OpenImageIO writer (for example `.tif`) is refused: no scene-referred file is written,
  an error is logged and the capture ends with exit code 1.
  The PNG is 8-bit sRGB and is produced by the same GPU tone mapper the interactive window
  uses; a CPU tone map is used only when the tone-mapper stage is unavailable.
- The denoiser is off by default for every capture, whatever the `--denoiser-*` flags say.
  `--denoise-capture` opts the **presentation outputs** into the same shared denoiser used by
  the window: the PNG and an additional `<stem>_denoised.exr` are both exported from the
  denoised scene-linear image. The primary EXR is still written from the raw HDR estimator
  image. `--no-postfx` overrides the opt-in and forces the raw path.
- The lens glare is in the PNG of a capture that asks for it with `--glare`, and in
  no EXR: the glare is computed after the EXR was written.
- With `--aov` and an OpenEXR `--output` path `<stem>.exr`, the primary `<stem>.exr` is written
  unchanged and a second multilayer file `<stem>_aov.exr` is saved through
  `ImageCapture::saveExrAov`: 27 float RGB channels — `Combined` (the raw beauty) plus eight
  albedo-inclusive buckets (`DiffDir`, `DiffInd`, `GlossDir`, `GlossInd`, `TransDir`,
  `TransInd`, `Env`, `Emit`), averaged over the capture's accumulation frames so they sum to
  `Combined`. The buckets use per-channel `float3` pass weights `wD` and `wG` from
  `evalBSDFPassWeights` (`wT = 1 - wD - wG`, `shaders/aov_types.slang`) and Cycles' light-pass
  rule on light-source hits (`aovAccumLightHitW` / `aovAccumEmissionW`): `direct` when no
  surface intervenes between the camera-visible surface and the light, `indirect` otherwise.
  A camera-ray miss to sky goes to `environment` and a camera-ray emitter/panel hit to `emit`.
  The estimator is bit-identical with AOV on or off. A non-EXR output extension is refused
  because `saveExrAov` writes an OpenEXR container. In Theia the buckets decompose the `aovMain`
  second dispatch's own shared-estimator walk (not the raster base or ReSTIR reservoir terms).
  Design and scope: [LIGHT_PATH_AOV_DESIGN.md](LIGHT_PATH_AOV_DESIGN.md).
- The capture runs at below-normal CPU priority so the desktop stays usable. A warning
  is logged before the capture when a device-local memory heap is above 80 percent of
  its budget or has less than 1.5 GiB of headroom; the line splits the usage into this
  process's own part and the part the other processes on the machine hold
  ([Memory guards](#memory-guards)).
- If a frame fails, the capture stops with exit code 1; frames of a sequence that were
  already written stay on disk.

### Animation capture

An animated scene needs `--sequence-frames` with `--output`. Both renderers warn when an
animated scene is captured with `--output` without it (`Hyperion/src/demo/Application.cpp` and
`Theia/src/demo/Application.cpp`), because the accumulation restarts at every tick and the result
is a single-sample image of the last animation frame.

For output frame k, all accumulation frames render the same animation state:

| Mode | Animation time of output frame k |
|------|----------------------------------|
| Tick grid (`--capture-every-ms` not given) | (N + k) / animation frame rate, where N is `--frame` |
| Time based (`--capture-every-ms <ms>`) | start + k × ms / 1000 seconds, with start from `--start-seconds` or N / frame rate |
| With `--shutter <f>` | The accumulation frames of output frame k are shared among `--time-samples` equal parts of the open shutter, the frames of one part running consecutively, each at a jittered time inside its part |

The animation frame rate is the scene's `[animation_clock] fps`. One clock in the session
(`RenderSession::animationClock`, reached by a renderer through `App::animationClock`) supplies
this time and a key that changes whenever the time changes. Scene state, vertex deformation,
TLAS updates and the scripted camera all read the same clock, so they cannot disagree.

The jittered position of a time sample depends on `--rng-seed`, on the output frame and
on the sample's part of the shutter. Two captures with the same seed, in either
renderer, integrate the same instants; with different seeds they are two different
estimates of the same blur. A shuttered frame is therefore compared between the
renderers with the same flags and the same seed.

The accumulation frames of one time sample run consecutively: all frames of the first part of
the shutter, then those of the second, and so on (`RenderSession::timeSampleOfFrame`). A part's width in
the exposure is proportional to its accumulation frames; the remainder goes to the first parts.
An exact division keeps the former equal-width strata and their jittered instants. This weighting
keeps the estimate unbiased when the counts do not divide; grouping changes only how often the
scene is given a new time: once per time sample instead of once per accumulation frame.
On a scene of 110,000 draw instances an animation tick costs the host about 100 ms (stamping
the instances, updating the acceleration structure) and a frame with a moving scene takes four
times a frame of a standing one. An output frame of 256 accumulation frames over 8 time samples
took 57 s while the parts alternated and takes 10 s grouped.

Files are written as `<stem>_0000.exr` and `<stem>_0000.png`, `<stem>_0001.exr`, and so
on, with a four-digit frame index.

### Interactive window

| Flag | Default | Effect |
|------|---------|--------|
| `--frames-per-flip <n>` | 1 | Accumulation frames rendered per swapchain flip. With 1 every rendered frame is presented. A higher value lets the displayed image converge faster on a still camera, at the cost of flip rate and input latency. Values below 1 become 1. Every 300 rendered frames a `pacing:` log line reports rendered frames and flips |
| `--no-postfx` | off | Turn off every post-processing stage: the shared denoiser and the lens glare here and TAA in Theia. The window then shows the raw estimator result, the same image a capture produces |
| `--display-overlay` | off | Draw the `[post_tonemap]` display renderer into the window after the tone-mapped image. The only one provided clears the window to flat green, so the flag tests the presentation path without a renderer. A scene can request it with `renderer = "green_screen"` in its `[post_tonemap]` section (carried by `SceneDesc::postTonemapRenderer`). It draws only into the window's swapchain image, never into `--output` files |
| `--indirect-ambient <f>` | 0.0 | Accepted by the shared parser and stored in Theia's `ForwardRenderer` (clamped to 0 or more) into push-constant `presentationParams.x`, which no Theia shader reads; it does not change the image. Hyperion ignores it |
| `--ibl-diffuse-resolution <n>` | 256 | Stored in the configuration; no code reads it, the flag has no effect |

A minimized window (no drawable) suspends rendering without destroying anything: the loop
polls events, calls the update hook and pauses 16 ms per iteration, so it takes no processor
time while the window stays minimized and notices a restore within one frame.

The window ends with exit code 1, after the device was brought to rest, when a frame fails,
when the renderer reports that it could not rebuild its resources for a resized window
(`IRenderer::onResize`), when the swapchain, the HDR image or a requested tone mapper cannot be
recreated for the new extent, or when acquiring or presenting a swapchain image fails with an
error other than `VK_ERROR_OUT_OF_DATE_KHR` / `VK_SUBOPTIMAL_KHR` (which resize the swapchain).
A failed resize or a failing presentation engine is never rendered on against: the loop stops
after the failing frame instead of logging one error per frame.

### Memory guards

Two guards keep a run from exhausting the machine, and one warning reports what other
processes hold. None of them changes an image.

- **Device-memory budget guard** (`HARMONIA_FAIL_OVER_BUDGET=1`, `HARMONIA_MAX_DEVICE_MEMORY_MIB`).
  The decision is `core::evaluateBudget` over the usage, the OS budget (`VK_EXT_memory_budget`),
  the cap and the fail-over flag of the device-local heap with the largest budget. It is armed
  only by one of the two variables; without them the budget is reported only. Where it runs is
  `HARMONIA_BUDGET_GUARD_SCOPE`: `capture` (default) before and between the frames of an
  offscreen capture, `always` also before a scene load, after the renderer set up the scene and
  every 30 frames of the window. A refusal logs the usage with its own/foreign split, quiesces
  the device and ends the run with exit code 1; a capture never exports a partial image.
- **Host-commit guard** (`HARMONIA_HOST_BUDGET_MIB`, `HARMONIA_HOST_COMMIT_FLOOR_MIB`,
  `HARMONIA_FAIL_OVER_HOST_BUDGET`). Before a scene load the available host commit is compared
  with the budget a large load expects: less is a `memory pressure:` WARNING (or a refusal with
  exit code 1 under `HARMONIA_FAIL_OVER_HOST_BUDGET=1`). Under the floor the load is refused,
  and a load that is already running stops before it decodes a texture or imports a mesh with
  `VK_ERROR_OUT_OF_HOST_MEMORY` (exit code 1), before a host allocation can throw.
- **Foreign-pressure warning** (`HARMONIA_FOREIGN_PRESSURE_WARN_MIB`, default 1536). The usage
  the OS reports for a heap is everything on it: this process's VMA blocks are its own part,
  the rest is foreign (the other processes on the machine). A heap with less of its budget
  remaining than the threshold is reported once per pressure level (pressure under 1536 MiB,
  critical under 384 MiB, exhausted at the budget) at startup, after the scene load and every
  30 frames of the window, as `memory pressure: device-local heap ... own ... foreign ...`. The
  pre-capture advisory carries the same split.

Both advisories carry the `memory pressure:` prefix: they describe the machine, not the render,
and a gate can classify them by it.

### Shared machine

Another person, process or agent may work on the same machine while a renderer runs. The
profile `HARMONIA_GPU_THROTTLE_PROFILE=shared` bundles what a process can do to leave such a
machine usable. It changes no pixel: priorities, process classes, thread counts and the two
guards above do not touch the image.

| The profile sets | Effect | Variable that wins over it |
|------------------|--------|----------------------------|
| Low GPU priority | `VK_QUEUE_GLOBAL_PRIORITY_LOW`, per-queue priority `0.0` and the below-normal WDDM process class, for the whole process: the window and captures | `HARMONIA_GPU_LOW_PRIORITY` |
| Below-normal CPU class in the window | The interactive window runs at `BELOW_NORMAL_PRIORITY_CLASS`, as a capture always did; nothing else changes in the loop. There is no variable of its own; `courteous` keeps the window at its normal priority | none |
| Budget guard everywhere | The scope `always`: captures, the scene load and every 30 frames of the window (armed by `HARMONIA_FAIL_OVER_BUDGET` or `HARMONIA_MAX_DEVICE_MEMORY_MIB`, as before) | `HARMONIA_BUDGET_GUARD_SCOPE` |
| Foreign-pressure warning on | The `memory pressure:` lines of the device-local heap when other processes leave less than 1536 MiB of its budget | `HARMONIA_FOREIGN_PRESSURE_WARN_MIB` |
| 80 % duty cycle for captures | As under `courteous`: a capture sleeps after a completed frame, never during one | `HARMONIA_THROTTLE_DUTY_PCT` |
| Thread cap | `HARMONIA_CPU_THREADS` at its default: half of the machine's logical CPUs, at most 8 | `HARMONIA_CPU_THREADS` |
| Host-commit warning on | `memory pressure: host commit ...` before a scene load that has less commit than `HARMONIA_HOST_BUDGET_MIB` | `HARMONIA_HOST_BUDGET_MIB` |

Every explicit variable wins over the profile. One INFO line at start-up names the profile and
the source of every value:

```text
Machine profile 'shared' (HARMONIA_GPU_THROTTLE_PROFILE): gpu_low_priority=true (profile), cpu_background_class=true (profile), capture_duty_pct=80 (profile), budget_guard_scope=always (profile), foreign_pressure_warn_mib=1536 (default), cpu_threads=8 (default), host_budget_mib=12288 (default)
```

An explicit value is named where it won, for example `budget_guard_scope=capture
(HARMONIA_BUDGET_GUARD_SCOPE)`. A variable that is set but not valid keeps the profile's value
and is reported in one WARNING line per variable and run.

**One GPU job at a time is unchanged.** The profile makes one job courteous; it does not make
two jobs fit. Two Playground- or Bistro-scale captures never fit on one machine, with or
without the profile.

**How another agent's load shows up.** The usage the OS reports for a device-local heap is
everything on it. The `memory pressure:` advisories split it into this process's own part (its
VMA blocks) and the foreign part (the other processes), at startup, after the scene load and
every 30 frames of the window:

```text
memory pressure: device-local heap 0 at startup - own 250 MiB, foreign 9500 MiB (other processes), 1120 MiB of the 10870 MiB OS budget remain; level 1 (pressure)
```

The levels are pressure (less than `HARMONIA_FOREIGN_PRESSURE_WARN_MIB` of the budget left),
critical (less than a quarter of it) and exhausted (at the budget). The pre-capture advisory
carries the same split. A machine short of host commit reports
`memory pressure: host commit before the scene load`; a foreign CPU or GPU load shows as
slower work: the window is paced by its present mode, a capture by its duty cycle, and a
slow driver JIT as a longer pipeline creation, bounded by `HARMONIA_PIPELINE_CREATE_TIMEOUT_S`.

### Denoiser

These flags tune the shared denoiser. It runs in the interactive window and, when
`--denoise-capture` is explicitly requested, in the offline presentation path. The PNG and
`<stem>_denoised.exr` are exports of the same denoised linear image; primary reference EXRs
remain raw in every case.

| Flag | Default | Effect |
|------|---------|--------|
| `--denoise-capture` | off | Opt offline presentation into the shared denoiser; exports the PNG and `<stem>_denoised.exr` from the same denoised linear image while the primary EXR stays raw. `--no-postfx` takes precedence |
| `--denoiser-backend <asvgf\|nrd>` | `asvgf` | Startup-only backend selection shared by both renderer applications. The existing A-SVGF pass remains the default. An active `nrd` request currently fails before rendering/export because the production NRD adapter is not implemented; it never falls back to A-SVGF, raw output or OIDN. Invalid or missing values are command-line errors |
| `--denoiser-strength <f>` | 0.45 | Strength of the spatial filter, clamped to 0 to 1 |
| `--denoiser-iterations <n>` | 2 | Number of filter passes, clamped to 1 to 8 |
| `--denoiser-history-blend <f>` | 0.15 | Weight of the previous frame's result, clamped to 0 to 1 |
| `--denoiser-gradient-alpha <f>` | 0.2 | Weight of the previous frame's gradient estimate, clamped to 0 to 1 |
| `--denoiser-history`, `--denoiser-no-history` | history on | Enable or disable the temporal blend |
| `--denoiser-gradient`, `--denoiser-no-gradient` | gradient on | Enable or disable the adaptive gradient |

Backend selection alone does not change the raw-capture defaults: an `--output` capture still
requires `--denoise-capture` to run either presentation backend, and `--no-postfx` overrides both
backend selection and that opt-in. Backend switching at interactive runtime is not supported.
`pipeline::NrdAdapter` provides native NRD host ownership and dispatch planning.
`pipeline::NrdVulkanAdapter` adds isolated, synchronous Vulkan ReLAX resource creation and
execution for component tests using explicit synthetic images. `pipeline::DenoisingResources`
defines the backend-neutral physical input, ownership and validation contract, and
`pipeline::NrdGuidePipeline` uses the pinned NRD shader helpers for isolated packing,
demodulation/remodulation and scene-linear composition. Unsupported transport has explicit
`error` or `preserve` behavior; neither policy substitutes another backend or raw output.
These synchronous test facilities do not generate renderer guides, execute a combined
production pipeline, export renderer output or provide asynchronous frame integration, and
do not make the unavailable production rendering path selectable.

A value outside its range is clamped to the range. Theia replaces the default strength
with 0.55 while its ReSTIR PT mode is on, unless another strength was given on the
command line.

### Glare

These flags control the lens glare of the presentation, in the interactive window and
in a capture. The stage is described under [Lens glare](#lens-glare).

| Flag | Default | Effect |
|------|---------|--------|
| `--glare <f>` | 0 | The share of the light a lens scatters from the bright parts of the frame that the tone mapper adds to the frame before its curve. 0 is no glare |
| `--glare-threshold <f>` | 1.0 | Scene-linear luminance above which the light of a texel is scattered; 1.0 is reference white. A scene whose exposed sky lies above the threshold gets a veil from its sky, so the threshold is raised there to its light sources |

A value that does not parse, or is negative (for the threshold: not above 0), is
reported as an error and the default stays unchanged. `--no-postfx` turns the glare off.

### Random numbers

| Flag | Default | Effect |
|------|---------|--------|
| `--rng-seed <n>` | 305419896 (`0x12345678`) | Base seed of the random-number composition (pixel, sample and bounce index) |
| `--deterministic-replay` | off | Accepted, and passed to the forward shaders of Theia as a flag bit; no shader reads it. It does not make a run repeatable: Hyperion repeats a run exactly without it, Theia does on most scenes (see the known limitations of its `PLAN.md`) |
| `--rng-debug` | off | Accepted and passed on like `--deterministic-replay`; no shader reads it |

### Environment variables

| Variable | Effect |
|----------|--------|
| `HARMONIA_FRAME_TIMING=1` | With `--output`: wait for each accumulation frame and log its render time as `frame_timing_ms:<i>:<ms>`. Process start-up and image encoding are not included. In the interactive loop, log the existing slot wait, nonblocking timeline queue depth and prior chain age for the first four frames as `frame_timing: wait ...`; this adds no GPU wait. Theia also logs extracting a node-bound camera's pose from the evaluated scene (`camera_timing_ms:<ms>`) and each animation tick (`tick_timing_ms: stamp <ms> \| tlas <ms>`, the second interval including transform/bounds synchronization) |
| `HARMONIA_PRESENT_TIMING=1` | Request and drain `VK_EXT_present_timing` records, logging present-interval statistics every 120 records: `[present-timing] n=<count> mean_interval=<ms> max_interval=<ms> incomplete=<count>`. Records are not requested when this is off. A full timing queue drains its records and uses the bounded swapchain-rebuild recovery path; nothing is scheduled from these numbers |
| `HARMONIA_PIPELINE_BINARY_CACHE` | Directory of the pipeline binary cache, or `off` / `0` to disable it. See [Pipeline binary cache](#pipeline-binary-cache) |
| `HARMONIA_MEMORY_PRIORITY=1` | Opt in to `VK_EXT_memory_priority` + `VK_EXT_pageable_device_local_memory` (`pageableMemorySupported`). Off by default so device-local allocations carry no OS eviction-priority tags (more stable under VRAM pressure on shared Windows/WDDM GPUs). Residency hint only, never changes images |
| `HARMONIA_MEMORY_REPORT=1` | Diagnostics only: before an offscreen capture, log per-heap VMA block/allocated/unused-in-block bytes and counts. Logging only, never changes rendering |
| `HARMONIA_TEXTURE_MIP_CHAIN` | Material-texture mip-chain policy: `1` / `on` forces full mip chains, `0` / `off` forces level-0-only. Default: full chains in interactive windows, level-0-only in `--output` captures (where material LOD is off and GI, forward raster, opacity and SMS all sample explicit LOD 0 — mip 0 is bit-identical and ~25 % texture memory is saved). Environment/IBL maps always keep their own chain. Set `1` when forcing material LOD on in a capture (`THEIA_MATERIAL_LOD=1`) |
| `HARMONIA_FAIL_OVER_BUDGET=1` | Opt-in non-crash budget guard (default off = warn only): if device-local memory usage exceeds the OS `VK_EXT_memory_budget` budget, refuse with exit code 1 and a clear error before submitting frames (and between the frames of a capture, quiescing the device), never exporting a partial image. Where the guard runs is `HARMONIA_BUDGET_GUARD_SCOPE`; see [Memory guards](#memory-guards) |
| `HARMONIA_MAX_DEVICE_MEMORY_MIB` | Opt-in device-local memory cap in whole MiB (default unset): when exceeded before or during an offscreen capture, abort cleanly with exit code 1 and no partial image, same non-crash path as `HARMONIA_FAIL_OVER_BUDGET`. A value that is not a whole number is reported once and leaves the cap unset |
| `HARMONIA_BUDGET_GUARD_SCOPE` | Where the device-memory budget guard of `HARMONIA_FAIL_OVER_BUDGET` / `HARMONIA_MAX_DEVICE_MEMORY_MIB` runs: `off` (never), `capture` (default: before and between the frames of an offscreen capture, as before) or `always` (captures, the scene load before and after the renderer set up the scene, and every 30 frames of the interactive window). Unset, the `shared` machine profile gives `always`, otherwise `capture`. On a refusal the device is quiesced and the run ends with exit code 1. Any other value is reported once and keeps the unset value |
| `HARMONIA_FOREIGN_PRESSURE_WARN_MIB` | Device-local budget that other processes must leave to this one, in whole MiB (default `1536`; `0` switches the warning off; the `shared` machine profile keeps it on). A device-local heap with less of its OS budget remaining is reported once per pressure level at startup, after the scene load and every 30 frames of the window, as a `memory pressure:` WARNING with the split of the usage into this process's own part (its VMA blocks) and the foreign part (the other processes on the machine). See [Memory guards](#memory-guards) |
| `HARMONIA_HOST_BUDGET_MIB` | Host (system) commit a large scene load is expected to need, in whole MiB (default `12288`, the measured Playground ceiling rounded up; the `shared` machine profile keeps the warning on). Before a scene load, less available commit than this is reported in a `memory pressure:` WARNING and the load continues, or refused with exit code 1 when `HARMONIA_FAIL_OVER_HOST_BUDGET=1`. Windows reads `GlobalMemoryStatusEx`, Linux `/proc/meminfo` |
| `HARMONIA_HOST_COMMIT_FLOOR_MIB` | Host commit that must stay available, in whole MiB (default `2048`). Under the floor a scene load is refused with exit code 1 before it starts, and stops with exit code 1 before it decodes a texture or imports a mesh, so the load never reaches a failing `std::bad_alloc` |
| `HARMONIA_FAIL_OVER_HOST_BUDGET=1` | Refuse a scene load that has less host commit available than `HARMONIA_HOST_BUDGET_MIB` (exit code 1) instead of warning. Default off (warn). A load that fails to allocate host memory anyway ends through the renderers' `std::bad_alloc` handler: one `host memory exhausted` ERROR line and exit code 3 (both renderers' READMEs list their exit codes) |
| `HARMONIA_ONE_SHOT_TIMEOUT_S` | Bound of every one-shot submission (uploads, readbacks, test frames) in seconds (default `60`): a submission that has not completed by then reports `VK_TIMEOUT` and fails its caller instead of blocking the host. The submission stays in flight |
| `HARMONIA_PIPELINE_CREATE_TIMEOUT_S` | Bound of one pipeline creation in seconds (default `1200`): a creation that takes longer is abandoned and reported as fatal instead of blocking the host. A fresh `theia.gi` measures 512 s of driver JIT (Harmonia `PLAN.md`, A26); the former fixed 600 s left 88 s of margin, the default keeps more than twice the measurement. Raise it on a machine whose driver compiles slower |
| `HARMONIA_QUIESCE_TIMEOUT_S` | Bound of the device-quiescence retry in seconds (default `60`): when `vkDeviceWaitIdle` keeps failing with an error other than a device loss, the retry pauses 1 ms, doubling to 100 ms, for at most this long and then returns the last error, which fails the caller like any other unsuccessful quiescence |
| `HARMONIA_DRAIN_DEADLINE_S` | Bound of one frame's completion drain in seconds (default `60`): a producer that reports neither completion nor an error before the deadline fails its frame with `VK_TIMEOUT` (exit code 1) instead of submitting continuations forever. Both renderers' frame drains are bounded by it; Theia's manifold-sampling frame also by `HARMONIA_SMS_FRAME_DEADLINE_S` |
| `HARMONIA_SMS_FRAME_DEADLINE_S` | Bound of one Theia manifold-sampling frame in seconds (default `60`): a queue that has not reached Ready by then fails the frame with its diagnostics dumped. Documented with the pass in [Theia's README](https://github.com/McNopper/Theia/blob/main/README.md#specular-manifold-sampling) |
| `HARMONIA_GPU_THROTTLE_PROFILE` | GPU throttle profile: `server` / `full` / unset = full speed (default: medium global queue priority, per-queue priorities 1.0/0.5, no throttle sleeps); `courteous` / `desktop` = desktop-courteous preset: low global queue priority (core Vulkan 1.4 `VkDeviceQueueGlobalPriorityCreateInfo`, probed per queue family with fallback retry), low per-queue priority (`0.0`), below-normal WDDM process GPU scheduling class on Windows (`D3DKMTSetProcessSchedulingPriorityClass`, restored on exit; CPU `BELOW_NORMAL` stays active as always), and `80%` duty-cycle target for captures (individual knobs below override parts of it); `shared` = the shared-machine profile, the same values plus the below-normal CPU class in the interactive window and the budget guard everywhere, with every explicit variable winning over it: see [Shared machine](#shared-machine). Active global low priority is reported on `DeviceContext::lowQueueGlobalPriority`. Never changes images or frame indices |
| `HARMONIA_GPU_LOW_PRIORITY` | Override the low-GPU-priority part of the profile: `1` requests `VK_QUEUE_GLOBAL_PRIORITY_LOW` plus per-queue `0.0` and WDDM `BELOW_NORMAL` GPU priority; `0` disables that part even when `HARMONIA_GPU_THROTTLE_PROFILE` is `courteous`, `desktop` or `shared` (one resolved value drives the queue priorities and the WDDM class). Anything else keeps the profile's value and is reported once |
| `HARMONIA_THROTTLE_DUTY_PCT` | Offscreen capture GPU duty-cycle percent (`1`–`100`, clamped; non-numeric ignored). Default: `80` under the `courteous`/`desktop`/`shared` profile, `100` (off) otherwise. Below `100` each accumulation frame is observed to completion on its timeline semaphore (true GPU work time measured) and then sleeps `work_ms * (100-duty) / duty` capped by `HARMONIA_THROTTLE_MAX_SLEEP_MS`, giving other applications guaranteed idle windows |
| `HARMONIA_THROTTLE_MAX_SLEEP_MS` | Per-frame maximum throttle sleep in ms (default `100`, clamped to `1`–`2000`) — bounds worst-case idle pause so one slow frame cannot cause a multi-second stall |
| `HARMONIA_CPU_THREADS` | Worker threads one process of the family may use, a whole number between 1 and 1024. Default `max(1, min(logical CPUs / 2, 8))`: half of the machine and at most eight, so a build or another agent keeps the rest. Applied once at start-up to OpenImageIO's worker threads (`scene::configureImageIoThreads`, read back as `Host threads:` in the log) and the default of `tools/check_tidy.py`; the `shared` machine profile resolves the same cap. A value that is not valid keeps the default and is reported once. Changes no decoded pixel |
| `HARMONIA_DN3M4_DIR` | Tests only: directory of the denoiser convergence test; see [tools/README.md](tools/README.md) |

Every run logs bounded `startup:` milestones from SDL window creation through scene setup; the interactive path also logs the first present's return and its window age.

Every `HARMONIA_*_S` bound above is a finite number of seconds between 1 and 86400, and every
`HARMONIA_*_MIB` amount a whole number of MiB; an empty, non-numeric, non-finite or out-of-range
value keeps the documented default and is reported in one WARNING line per variable and run. Each
variable is read once per process. The profile and the six variables it interacts with
(`HARMONIA_GPU_LOW_PRIORITY`, `HARMONIA_THROTTLE_DUTY_PCT`, `HARMONIA_BUDGET_GUARD_SCOPE`,
`HARMONIA_FOREIGN_PRESSURE_WARN_MIB`, `HARMONIA_CPU_THREADS`, `HARMONIA_HOST_BUDGET_MIB`) are
resolved together, once, by `core::machineProfile()` (`src/harmonia/core/FrameThrottle.hpp`).

At configure time CMake reads `VULKAN_SDK` (required) and the `win` preset reads
`VCPKG_ROOT`.

## Scene loading

Aether defines the scene file format (a `.scene.toml` file with material libraries,
meshes, instances, camera, render and tonemap sections). Its parser is described in
`Aether/src/aether/format/SceneParser.hpp`. Harmonia's `SceneLoader` in
`src/harmonia/scene/SceneLoader.cpp` runs that parser and does everything that needs the
file system or the GPU.

### Finding the scene

`--scene` is resolved in this order:

1. A path that exists (absolute, or relative to the working directory) is used as is.
2. Otherwise the argument is taken as a path into a subdirectory of the assets
   directory: a Blender export is one folder. The suffix `.scene.toml` is optional.
3. Otherwise the argument is taken as the name of a scene in the root of the assets
   directory, again with an optional suffix.
4. When nothing matches, the name is still resolved against the assets root and the
   loader reports that the file does not exist.

The assets directory is the renderers' copy of the Aether assets (`assetsDir` in the
configuration).

### Finding the files a scene refers to

Every relative mesh, material-library, opacity-micromap and environment path written in a scene
is searched in the scene file's directory first, then in the assets directory. An absolute path is
used as is. A texture path belongs to the material library that declares it: when the file exists
relative to that library's directory, that path is used; otherwise the same scene-directory then
assets-directory fallback applies. This keeps libraries in `materials/` with `../textures/` valid,
and two libraries that use the same relative name for different files do not share a cache entry.
The texture cache also distinguishes source color spaces. A declared library or texture that cannot
be opened aborts the scene load; no partial scene or image is published. A `reference` preset in any
of the five settings sections (`[render]`, `[camera]`, `[tonemap]`, `[post_tonemap]`, `[haze]`) is read
by the reader (`ISceneReader::readScene` with the scene file and `assetsDir`), searched in the scene
file's directory first and then in the assets directory. A reference found in neither directory, or
one that is not valid TOML, fails the parse with an error naming the reference, the section and the
searched directories: `SceneLoader` logs that reader message and refuses the scene load before any
content is loaded, with no warning-only inline fallback. Stage toggles (`enable_*_stage` and
`stages.*` of `[render]`, also from its preset) and `[post_tonemap]` `renderer` are interpreted from
`SceneDesc::renderStages` and `SceneDesc::postTonemapRenderer`; `SceneLoader` never re-reads scene
TOML and the `harmonia_scene` library does not link toml++.

`[render] environment_rotation` is a normalized xyzw map-local-to-world quaternion. Environment
radiance and PDF lookups use its inverse; CDF samples rotate forward to world space with unchanged
solid-angle PDF. `matte = true` on an instance/node is an opaque primary-camera-ray black holdout:
secondary and shadow rays still intersect it, and scalar or textured partial opacity is rejected.
The holdout remains black through camera-haze composition and emits no SMS/ReSTIR contribution.

A scene without any instance is legal: it is a pure environment render, image-based lighting and no
geometry. `SceneBase::build` (`src/harmonia/scene/SceneBase.cpp`) accepts it, the renderer's scene
builds an empty TLAS, and nothing in it is lit by a light or an emitter. A camera placement is still
required.

### Textures: decoded sources and block-compressed DDS

`Texture::loadFromFile` (`src/harmonia/scene/Texture.cpp`) takes one of two paths,
selected by the file extension.

**Every format but DDS** is decoded with OpenImageIO, with the source precision selecting the GPU
representation. An 8-bit source keeps the original RGBA8 path. An unconverted 16-bit integer source
is uploaded as `R16G16B16A16_UNORM`, retaining every source code value. A half/float source, or a
16-bit source that needs a transfer-function or primaries conversion, is read as float and uploaded
as `R16G16B16A16_SFLOAT`; values outside finite half range are rejected, never clamped. The levels
below the first are generated on the GPU when the format supports the blit chain. Synthetic GPU
readback tests distinguish adjacent 16-bit values that collapse to one 8-bit value, check linear half
sRGB decoding, and pin the unchanged RGBA8 path. Input channels are unassociated color/data:
`oiio:UnassociatedAlpha=1` prevents OIIO from multiplying RGB by alpha while reading formats such as
PNG. A hermetic RGBA16 test covers independent color and alpha values, including the scalar-map case
where equal luminance/alpha would otherwise be squared.

**A `.dds` file is never decoded.** Its blocks are uploaded as they are, and the image has
the format of the file. Three pieces make the path:

- `core::DdsImage` (`src/harmonia/core/DdsImage.hpp`) parses the file and owns its bytes:
  magic and header sizes, dimensions, the mip count against the chain the dimensions allow,
  the format, and the byte range of every level. It returns the Vulkan format, the extent,
  the precomputed level count and, per level, the offset and size of its blocks. A file
  that is truncated, inconsistent or of an unsupported format is rejected with a reason;
  nothing is guessed.
- `HostImageUploadDesc::mips` (`src/harmonia/core/HostImageUpload.hpp`) hands
  `uploadHostImage` a caller-supplied chain: one `HostImageMipLevel` per level with the
  host pointer, its byte length and its texel extent. The image is created with exactly
  that many levels, and one `vkCopyMemoryToImage` region per level writes it, each at the
  level's texel extent from the first block of the level. No level is generated: the path
  needs neither a blit nor `TRANSFER` usage. The chain is validated before the first Vulkan
  call (level extents, a host range that covers the level's blocks, a format whose texel
  footprint is known), and the format must support sampling, linear filtering for the
  descriptor's sampler, and — `VUID-VkImageCreateInfo-imageCreateFormatFeatures-09048` —
  host transfer. A missing feature is `VK_ERROR_FORMAT_NOT_SUPPORTED`; there is no
  fallback that would decode to RGBA8. Without `mips` the single-level upload behaves
  exactly as before.
- `Texture::loadFromFile` applies the color-space rules below and builds the levels from
  the parsed file.

**Supported DDS content.** A single-layer 2D texture in a block-compressed format: BC1,
BC2, BC3, BC4, BC5, BC6H and BC7, from the DX10 header (`DXGI_FORMAT_BC*`, the TYPELESS
variants of the 8-bit families included) or from the legacy FourCC header (`DXT1`…
`DXT5`, `BC4U`/`BC4S`, `BC5U`/`BC5S`, `ATI1`, `ATI2`, `A2XY`, `BC6H`, `BC7L`). BC7 is the
format the assets use. Not accepted: arrays, cubemaps, volumes, 1D textures, uncompressed
formats, `BC6H_TYPELESS` (the file does not say whether its blocks are UF16 or SF16) and
the channel-swizzled DXT5 variants. Whether the device can sample a given BC format is
queried, not assumed.

**Color spaces.** A block-compressed texture cannot be converted after the fact, so a
conversion is either represented by the format or refused — never applied to the result.
The only conversion a BC format can represent is the sRGB decode, done by the hardware
through the `*_SRGB` variant of the format.

| Scene color space | Working space | DDS result |
|-------------------|---------------|------------|
| `data` | any | Blocks read linearly (`BC7_UNORM_BLOCK`, …). The file must not declare sRGB. |
| `lin_rec709_scene` | `lin_rec709_scene` | Linear, as above. |
| `lin_rec2020_scene` | `lin_rec2020_scene` | Linear, as above. |
| `srgb_rec709_scene` | `lin_rec709_scene` | Hardware sRGB decode (`BC7_SRGB_BLOCK`, …). The format family must have an sRGB variant. |
| any color space whose primaries differ from the working space, sRGB included in `lin_rec2020_scene` | — | `VK_ERROR_FORMAT_NOT_SUPPORTED`: the primaries conversion cannot be represented. |

A file stored as sRGB that the scene declares `data` or linear contradicts itself and is
refused as well. **Consequence:** in the default `lin_rec2020_scene` working space, a DDS
is accepted for `data` and for `lin_rec2020_scene` textures, and refused for `srgb_rec709_scene`
and `lin_rec709_scene` ones; those keep the decoded path. A refused texture is logged and
the material slot keeps its default, as for any texture that fails to load. Not read: the
alpha mode of the DX10 header (premultiplied alpha is neither detected nor undone) and the
legacy NVTT sRGB flag.

**Making DDS files.** Any encoder that writes standard DDS with a complete mip chain
works; the assets use Microsoft DirectXTex `texconv` in CPU mode:

```text
texconv -nogpu -m 0 -f BC7_UNORM input.png
texconv -nogpu -m 0 -f BC7_UNORM_SRGB -srgbino input.png
```

The tests and their fixtures are described in `tests/assets/dds/README.md`.

### What the loader does

- Loads the material libraries and converts their colors into the scene's working color
  space.
- Binds the sampler of every map from the scene's sampler cache (`SamplerCache` in
  `src/harmonia/scene/Texture.hpp`): one `VkSampler` per distinct wrap modes and filter — at
  most 4 × 4 × 2 of them — created on first use and shared by every map with that sampling
  ([Aether README, Texture metadata](https://github.com/McNopper/Aether/blob/main/README.md#texture-metadata)). A texture is bound once per image, color space and
  sampling, so the same image under two wrap modes is two textures sharing one image file.
- Collects the per-map UV transform and projection of every material into the scene's
  texture-metadata table (rows of `GpuTextureMeta`, uploaded by `SceneBase::build` as the
  shaders' `textureMeta`) and hands it to the scene through
  `ISceneBuilder::attachTextureMetadata`; a builder that cannot hold it refuses a scene that
  uses it, before any material reaches it.
- Reads the working color space from `[render] working_color_space`.
  `lin_rec2020_scene` (the default), `lin_rec709_scene`, and `lin_ap1_scene`
  (ACEScg) are accepted; any other value stops the scene load.
- Imports every declared mesh once, in object space: an OBJ file, a box or a sphere.
  Each `o` or `g` group of an OBJ becomes one sub-mesh. Instances of a mesh share its
  geometry and its bottom-level acceleration structure.
- Resolves the opacity micromaps of a mesh. A scene that uses micromaps does not load
  on a device without `VK_KHR_opacity_micromap`.
- Places the instances with their translation, rotation and scale and resolves the
  material of every sub-mesh.
- Builds the analytic lights of the scene (`[[light]]`) and hands them to the scene
  through `addLight`, in declaration order. See [Analytic lights](#analytic-lights).
- Binds skins and morph targets to the imported vertices and keeps the parsed scene
  for scenes that have animation tracks, skins or morph targets, so the animation can
  be evaluated every frame.
- Loads the environment map as an IBL probe. The file must be an EXR with linear
  values; any other encoding stops the scene load instead of falling back to a
  procedural sky. When the file cannot be read at all, a warning is logged and the
  procedural sky is used.
- Reads the camera. A scene needs a `[camera]` placement: without both `translate` and
  a rotation the scene load stops. Neither renderer keeps a private default view.
- Reads the distance haze of a scene with a `[haze]` section: the extinction per meter
  at height zero and the height at which it has fallen to 1/e. Both are handed to the
  renderer, which applies the haze to the radiance of every camera ray.
- Applies the stage switches and the tone mapper of the scene. Supported tokens are
  `aces` (the Stephen Hill fit), `agx`, `reinhard`, `hable`, and
  `aces_1_0_sdr_video` (Academy RRT 1.0.3 plus RGB-monitor ODT 1.0.3). All five are
  rendered by the GPU tone mapper of the window and of the capture, and the CPU fallback
  of a capture (`ImageCapture::savePng`) implements all five as well.

### Analytic lights

A `[[light]]` entry of the scene becomes exactly one of the light classes the renderers already
consume from `SceneBase::addLight`; no second light system exists. The construction is pure CPU
work in `makeLights`, so the unit tests cover it without a device.

| Aether `type` | Class | Placement and parameters |
|---------------|-------|--------------------------|
| `point` | `PointLight` | `translate` is the position; `range`; `unit` candela or lumen |
| `spot` | `SpotLight` | Position and direction; `inner_angle` and `outer_angle` in degrees as the two cone half angles; `range`; candela or lumen |
| `rect` | `RectLight` | Position and emission normal; `half_extents` as the half extents along the light's local X and Y axes; nit |
| `directional` | `DirectionalLight` | Travel direction; lux |

The light's local −Z axis is its emission axis, the camera's forward convention:
`direction = rotation * (0, 0, -1)`. The local X axis is `rotation * (1, 0, 0)`.

`color` is converted on the path of the material colors: from the light's declared
`color_space` into the working color space, Rec.709 → Rec.2020 or Rec.2020 → Rec.709 when the two
differ and unchanged otherwise.

A scene without lights makes no `addLight` call and loads exactly as before. A scene builder
without light storage that is handed a light is an error that stops the scene load; a light is
never dropped silently.

The classes pass the photometric value through unchanged in `toGpu()`: scene-linear radiance is
photometric everywhere in Harmonia, since the environment (`environment_unit_nits`) and emissive
materials (`emission_luminance`) reach the shaders in cd/m² as well. With `map_emission_luminance`,
the scalar is an authored scale and the sampled value is its normalized multiplier; their product is
the OpenPBR [0,∞) luminance. Legacy mapped materials with scalar zero use a scale of one. A shader reading
`GpuLight::intensity` gets the luminance in cd/m² of a rectangular light, the luminous intensity in
cd of a point or spot light (cd/m² is the illuminance in lux at distance d) and the illuminance in
lux of a distant light. Textured emissive materials are excluded from constant-radiance triangle NEE;
their BSDF hits carry the textured EDF at every depth, while untextured emitters retain power-sampled NEE.
This preserves the spatially varying emission without a fabricated constant power distribution.
OpenPBR's EDF and BSDF coexist: after the stochastic opacity gate selects the surface, emission is
added through the MIS ownership guard and the same vertex still receives NEE and a BSDF continuation.
Emission neither replaces reflection/transmission nor terminates the path; an opacity pass-through
emits nothing because it selected the ambient medium instead of the surface.
A rect light, an emissive surface and an environment of the same photometric
value therefore shade alike; the unit test `AnalyticEmittersShareThePhotometricScaleWithEmissiveAndEnvironment`
pins the three against each other. The only conversion is the unit change of a lumen value to
candela for an isotropic source, `cd = lm / 4π`.

A rect light carries its orientation in its plane: `RectLight::tangent` is its local X axis, the
one `halfWidth` spans, and the loader sets it from the light's transform. `toGpu()` writes it as a
roll about the normal into the descriptor's `cosInner` slot, which a rect light does not use,
measured from the canonical in-plane frame that the rect sampling shader builds from the normal
alone. A light without an orientation (zero tangent, the default) has roll 0 and shades as before.
The normal, the half extents and the area do not change under a roll; a 90 degree roll turns the
sampled rectangle's axes.

Both renderers sample analytic lights with `evalAnalyticLightNEE` in the shared path
integrator: point, spot and directional lights use their analytic attenuation and cone rules, and
a rectangular light is sampled uniformly over its rolled area. The contribution passes the same
BSDF, visibility tracer and shadow-terminator handling as the other NEE terms. Only the analytic
prefix of the light buffer is sampled; synthesized emissive lights remain owned by emissive-triangle
NEE. Theia's forward pass owns primary analytic direct lighting and the shared NEE starts on the
secondary bounces there, so a light is never counted twice.

### Material of a sub-mesh

An instance names its material with `material` for the whole mesh and, optionally, with
a `materials` table for single sub-meshes. The first match wins:

| Order | Key in the `materials` table | Falls back to |
|-------|-------------------------------|---------------|
| 1 | The sub-mesh's `usemtl` name | |
| 2 | The sub-mesh's `o` / `g` group name | |
| 3 | | The instance's `material` |
| 4 | | The material library's default material |

A key that matches no sub-mesh of its mesh is ignored, and a warning names it once
per mesh and key. The `usemtl` name is checked first because a Blender export with
several materials names every sub-mesh after its object; only the `usemtl` names tell
them apart.

### Camera defaults

`harmonia::renderer::CameraAssembly` turns the parsed camera into the shared camera
parameters, so both renderers derive the same values:

| Value | Rule |
|-------|------|
| Position and target | `[camera] translate`, and the forward direction of the rotation |
| Up | The up direction of the rotation, else (0, 1, 0) |
| Vertical field of view | `vertical_field_of_view`, else 39.1 degrees |
| Exposure | `ev100` when the scene gives it, else the default physical camera (f/8, 1/100 s, ISO 100). Every sample's radiance is multiplied by the photographic calibration `1 / (1.2 × 2^EV100)`, evaluated once in `utils::ColorSpace::ev100ToExposure`: a luminance of 1.2 nits is the scene-referred value 1.0 at EV100 = 0. This is the conversion the OpenPBR Surface specification refers to (Lagarde 2014) and the family's single exposure convention; a tool that reproduces a render elsewhere applies the same factor instead of the renderer changing its constant |
| Thin lens | `lens_radius` and `focus_distance` in the `[camera]` table or a camera preset: `lens_radius` in meters (default 0 = pinhole camera); `focus_distance` in meters (default camera-to-target distance). `SceneLoader` stores `cameraLensRadius`/`cameraFocusDistance` and `CameraAssembly` passes them into `Camera::Params` (`src/harmonia/renderer/CameraAssembly.cpp`); Aether validates `lens_radius >= 0` and `focus_distance > 0` |
| Near and far plane | Derived from the distance between camera and target |

A camera bound to a node (`[camera] node = "<id>"`) is placed from that node's evaluated
transform at every animation tick.

## Material model — OpenPBR Surface v1.1.2

The shared OpenPBR 1.1.2 BSDF (`evalBSDF`, `pdfBSDF`, `sampleBSDF`, `evalBSDFPassWeights` in
`shaders/bsdf.slang`, built on `shaders/bsdf_shared.slang` layer primitives, which `bsdf.slang`
re-exports) is used identically by both renderers. This section describes the implementation;
the renderer READMEs link here. Conformance is tested by executing these shipped Slang shaders
on GPU in Harmonia's `harmonia_component_tests` (`OpenPbrConf_*`, `BsdfSamplerConsistency_*`,
`AovLightPass_*`, `BumpTerminatorFixture.*`, `RectLightMisFixture`, `ThinSmoothSampleFixture`;
see [Testing](#testing)).

Conductor reflectance uses the OpenPBR generalized-Schlick **F82-tint** model
(`base_color` = F0, `specular_color` = the 82° tint); specular/coat microfacets use GGX
with the spec's anisotropy remapping plus Turquin/Kulla-Conty multiple-scattering energy
compensation on reflection and solid rough-transmission lobes (so rough glass
does not lose energy). Constant-coefficient rough thin-wall transmission instead uses
single-scattering GGX: its coefficient already represents the two-interface window, and
Fresnel-keyed compensation could push near-unit transmittance above unit directional energy. The F82 conductor Fresnel carries the
`F90 = saturate(50·F0)` vanishing-interface fade (Lagarde/Frostbite — no lobe-weight gates).

**The tangent frame of the anisotropy** is the tangent of the texture coordinates. OpenPBR's
reference implementation binds `geometry_tangent` and `geometry_coat_tangent` to the tangent of
the geometry (`Tworld` in `open_pbr_surface.mtlx`), so without a tangent map an anisotropic
highlight stretches along the direction of increasing u, projected into the plane of the normal;
the microscale grooves run along the bitangent. `map_geometry_tangent` and `map_geometry_coat_tangent` store a
direction `(x, y)` in the plane of the texture coordinates and turn the base and the coat each
on their own. Without a usable tangent (zero, or parallel to the normal) the frame is built from
the normal alone, which the spec allows. Both renderers build the frame in
`shaders/surface.slang` (`buildAnisotropyFrame`). `tests/component/test_surface_frame.cpp` pins
the frame, and `tests/component/test_bsdf_measure.cpp` measures the direction of the stretch in
the BSDF.

**Lengths and vectors.** Aether stores OpenPBR's lengths in the units of the specification:
`transmission_depth` and `subsurface_radius` in centimeters, `thin_film_thickness` in
micrometers. The loader (`scene/MaterialLibrary.cpp`) converts them once into the working units of
the shaders, meters and nanometers, through `aether::kMetresPerOpenPbrLength` and
`aether::kNanometresPerOpenPbrThickness`; the maps of the three lengths are converted by the same
factors in `shaders/surface.slang`, so a texel is in the OpenPBR unit like the scalar. The vector inputs
`geometry_normal`, `geometry_tangent`, `geometry_coat_normal` and `geometry_coat_tangent` are
material values in world space. Their default, the zero vector, leaves the geometry's own normal
and the texture-coordinate tangent; an authored normal replaces the shading normal and an authored
tangent is the start of the anisotropy frame. Every emitter is a light source: OpenPBR defines no
switch that makes emission visible only, and no material key of a renderer exists.

**Texture maps** are applied by the same `shaders/surface.slang`, from one table
(`applyOpenPbrValueMaps`). Every `map_*` key of the Aether format has a bindless slot: 41 slots in
twelve `GpuMaterial::textureIndices*` groups, four per group, slots 0–17 at their historical
positions and 18–40 the maps of the inputs that had none, in the order of the specification
(`TextureSlot` in `scene/Material.hpp`, the `kSlot*` constants in `shaders/gpu_types.slang`;
`SceneLoader` binds them through `MaterialLibrary::MaterialTextureRefs`). A float input reads the
red channel of its map, a color3 input RGB; a map replaces the value of its input at the hit,
before `evalBSDF`/`sampleBSDF`. The conventions, table-driven in `shaders/surface.slang`:
`map_base_color` replaces the base color; the G and B of `map_orm` replace roughness and
metalness (its R channel is not read), and a map of one of those two inputs itself
(`map_specular_roughness`, `map_base_metalness`) replaces that value after the ORM map, as read;
`map_emission_color` multiplies the emission color and `map_emission_luminance` the luminance;
the weight maps are saturated; a length map stores the input's OpenPBR unit and is converted like
the scalar (`map_transmission_depth`, `map_subsurface_radius` in centimeters,
`map_thin_film_thickness` in micrometers); and a texel outside the range of its input gets the
treatment the loader gives that scalar (saturate for the [0, 1] inputs, raised to 0 for
`specular_weight` and `transmission_dispersion_scale`, clamped to [-1, 1] for the two scatter
anisotropies, raised to 1 for the three IORs and the Abbe number; the BSDF ranges the rest
itself). `map_geometry_opacity` resolves the presence weight and the four geometry maps the
frames, as before. Every map is sampled at mip level 0:
Hyperion always; Theia on a camera ray and everywhere in a capture, because its material-LOD
tier, which picks a level from the ray footprint, is on in the interactive window only. `v = 0`
is the first row of an image file and nothing flips the image; the bitangent of the normal-map
frame is N × T, so the +Y of a normal map points toward the last row of the file. A vertex
without texture coordinates samples at (0, 0).

**Texture metadata.** Every map carries its lookup metadata from the Aether format
(`map_X_uv_scale`, `_uv_rotation`, `_uv_translation`, `_wrap_u`, `_wrap_v`, `_filter`,
`_projection`; Aether README, Texture metadata), and every renderer resolves it the same way:

- *Sampler.* The wrap modes and the filter select the `VkSampler` the map is sampled with. The
  scene's `SamplerCache` holds one per distinct (`wrap_u`, `wrap_v`, `filter`) — created once,
  lent to every texture of that sampling, owned by the scene (`SceneBase::samplers()`), outliving
  the textures. The default (`repeat`, `repeat`, `linear`) is exactly the sampler every texture
  had before: REPEAT on both axes, bilinear magnification and minification, linear mipmaps,
  anisotropy `min(16, maxSamplerAnisotropy)`, so a scene without metadata renders byte-identically.
  `clamp` is `CLAMP_TO_EDGE`, `border` is `CLAMP_TO_BORDER` with a transparent black border,
  `mirror` is `MIRRORED_REPEAT`. `nearest` is one texel: nearest magnification, minification and
  mip level, no anisotropy. The sampler rides in the bindless combined image sampler each
  renderer already binds, so no sampler index is carried in the material.
- *Texture coordinates.* `textureCoordinates` (`shaders/gpu_types.slang`) evaluates, in this
  order, the projection of the hit — `uv` is the mesh texture coordinate; `box`, `sphere` and
  `tube` are Blender's Image Texture node projections as Cycles evaluates them at the default
  `projection_blend` of 0 (build `c90c5498ec8d`), built from the hit's position and geometric
  normal in the object space of the instance, with the formulas of the Aether README (Aether is
  Y-up, Blender `(x, y, z)` is Aether `(x, z, -y)`; Blender counts `v` from the last row of the
  image and the engine from the first, so the engine's `v` is Blender's `1 - v`, the V flip of the
  OBJ export). `box` picks one of the three axis planes by the dominant component of the
  object-space normal (Cycles' order X, Y, Z, a tie falls back to X) and mirrors `u` on the sides
  the normal faces away from; `sphere` and `tube` take the direction from the object-space point
  that is Blender's `(0.5, 0.5, 0.5)`, Aether `(0.5, 0.5, -0.5)` (Blender's `texco_remap_square`),
  with `u = 0.5 - atan2(c.x, -c.z) / 2π`; the tube's `v` is `1 - p.y`. A non-default
  `projection_blend` is not exported (the exporter refuses it). The three projections are written as
  straight-line arithmetic (`step`, `lerp`, `atan2`, `acos`; no select or branch inside a projection):
  the GI megakernel inlines them at every texture site, and the drivers' JIT time on that kernel is
  sensitive to control flow there (Theia `PLAN.md`, the codegen cliff). Then the UV transform
  `p' = translation + Rot(rotation) · (scale · p)`, rotation counter-clockwise in UV space by
  `uv_rotation` degrees (the host stores cos and sin). The identity returns the projected
  coordinates untouched, bit for bit. Every consumer of the shared texture-map population passes
  a `TextureCoordinates` (mesh UV, object-space position, object-space normal): Hyperion's
  closest hit, photon closest hit, shadow any-hit and photon sources, Theia's GI pass and its
  shadow-traversal opacity; `reconstructTriangleObjectGeometry` (`shaders/surface.slang`) derives
  the object-space half from the object-space vertices, so both renderers agree. The normal is
  the geometric normal of the hit triangle; Cycles reads the shading normal `sd->N` in object
  space, which is the same on flat-shaded meshes and differs from it in the switch zones of the
  box projection on smooth-shaded ones (the one known limit of the projections).
- *Layout.* `GpuMaterial` has no room for 41 maps of seven values, so the transform and the
  projection live in a separate table: `GpuTextureMeta`, 32 bytes per (material, slot)
  (`uvScaleRotation` = scale, cos, sin | `uvTranslationProjection` = translation, projection), one
  row of `kMaterialTextureSlots` entries per material that has any non-identity entry, appended
  as the library loads the materials. `GpuMaterial::fuzzRoughPad.y` holds the material's row plus
  one (0, the zero-initialized value: no row, every map uses the identity and no table read
  happens); `fuzzRoughPad.z` is 1 when any map projects. A scene without metadata has no table
  (a null descriptor). Bindings: Hyperion set 1 binding 11 (`Hyperion/shaders/common.slang`, written by
  `Descriptors::updateSceneSet`); Theia GI set 0 binding 22, the layout's reserved slot
  (`Theia/shaders/gi.comp.slang` and the SMS scene
  adapter, written by `GiPass`). `sizeof(GpuMaterial)` stays 496 in C++ and Slang.
- *Paths without object-space data.* The SMS work record carries none: a receiver whose maps
  project (fuzzRoughPad.z) is not captured by `smsCapturePathReceiver` and stays PT-owned, and
  the compute pass passes `textureCoordinatesWithoutObjectSpace`, which makes any projection but
  `uv` NaN — never the untransformed mesh coordinates. Theia's ReSTIR reconnection shifts rebuild
  a vertex from a record without object-space data and fall back to the full replay for such a
  material. Hyperion's photon sources refuse a sphere emitter whose material projects (the sphere
  record has no object-space frame). Theia's forward pass reads the samplers (wrap and filter)
  but ignores the transform and the projection until the forward-pass package wires them.
- *Tests.* `tests/component/test_texture_coordinates.cpp` runs the shipped shader function on
  the cases of `tests/fixtures/texture_coordinates_oracle.inc`, generated by
  `tools/texture_coordinates_oracle.py` — an independent Python reference written from the Cycles
  source of build `c90c5498ec8d`, which proves the Blender → Aether axis conversion and the V
  flip, and on the 128 probes of a Blender CPU render (Blender 5.4.0 Alpha, Cycles, a unit cube
  with a 4×4 cell image under each projection: the shader function must land on the texel Blender
  rendered at every probe); the script is itself a ctest (`test_texture_coordinates_oracle`).
  `tests/component/test_sampler_cache.cpp` pins the cache (one sampler
  per sampling, reuse, the default spec), `tests/component/test_texture_metadata_scene.cpp` loads a material with
  every metadata key and checks its textures, samplers and table row.

Textured emissive materials are the one special case of light sampling: no constant radiance
stands for a texture, so they are excluded from constant-radiance NEE and their textured
emission is carried by BSDF hits at every depth (unbiased, usually noisier; see [Analytic
lights](#analytic-lights) and the known limitations in `PLAN.md`). Every emitter is still a
light source; the pre-1.1.0 `emission_as_light_source` switch is gone.

`transmission_weight` mixes the opaque and translucent dielectric substrates at every value in
`[0,1]`; the primary dielectric reflection sits above their mixture. Only full transmission on an
effectively smooth nonmetallic dielectric uses the optimized Fresnel-split delta-glass path. Smoothness,
delta classification and `glassMode` all use the same coat-roughened effective roughness as eval/PDF;
raw-smooth glass under a rough coat remains continuous, including exiting solid transmission. Rough full glass
retains its GGX reflection. Fractional smooth/thin delta events carry the full-mixture value divided
by their selection PMF and retain Fresnel transmission when the separate reflection owns reflection.
`base_weight` scales the diffuse and metallic responses, not subsurface scattering or the dielectric
interface. Dielectric and conductor closures are evaluated separately so it cannot leak between them.
These rules are resolved after texture evaluation and pinned by evaluation/sampling oracles.

**Thin-walled dielectric** uses the two-interface internal-reflection series from OpenPBR
1.1.2 and Adobe's reference: clear sheets have `R = 2F/(1+F)` and `T = (1-F)/(1+F)`.
For a smooth colored sheet with angle-adjusted single-pass absorption `c`, the exact RGB
ladder is `T = c(1-F)^2/(1-F^2c^2)` and `R = F + FcT`; black sheets therefore retain only
front-interface reflection. Fractional sheets carry `T` directly and use `R` only in their
translucent reflection allocation. Full smooth glass selects reflection with probability
`luminance(R)` and carries `R` / `pR` or `T` / `(1-pR)`, so colored absorption does not assume
`R+T=1`. Clear sheets reduce to the complementary `Rwindow` / `Twindow` ownership.
Smooth sheets keep undeflected delta transmission and, when the raw sheet alpha is almost specular
(`alphaIsAlmostSpecular`, Cycles `alpha_is_almost_specular`), singular mirror reflection about the sheet normal
(`isDeltaDielectricReflection`: zero continuous reflection eval/pdf and a discrete mirror sample with the smooth
ladder weight — Cycles `bsdf_thin_glass_reflection_setup` / `m_singular`); rough sheets use a flipped GGX transmission
lobe and VNDF reflection lobe with matching evaluation/PDF, so ordinary transmitted NEE/MIS remains available.
`transmission_color` is the
normal-incidence absorption and is raised to the angle-dependent internal path length;
`transmission_depth` is ignored. Coated sheets use the same coat-relative reflection eta
for `F` in both the reflection and transmission ladders; clear and roughened clear-sheet
coefficients therefore remain complementary, while smooth absorption is included exactly in
`R` and `T`. The absolute refraction eta remains in the angular absorption path, while solid
refraction continues to use it for bending. This avoids independently evaluating two
non-complementary window coefficients. Absorption is identical from either side.
The Fresnel-series reflection correction applies only to the translucent fraction of a
partially transmitting sheet and is added after any thin-film reflection mix. An actual-shader
four-batch directional-energy test covers the exact coated rough sheet, coat/transmission-off
controls, grazing angles and both geometric sides; restored separate-eta and compensated
negative controls fail the unchanged unit-energy bound.

**Layer stacking** follows the official OpenPBR 1.1.2 albedo-scaling equation rather than
a linear blend: `R_out = R_top + (1 − E_top(ωo))·R_base` (specification lines 187–194).
The coat integral uses the `geometry_coat_normal` frame, as required by the official graph's
`coat_bsdf` connection. Solid interior hits do not cross the exterior coat; thin-wall
backfaces retain the term. This view-side convention is intentionally non-reciprocal.

`E_coat` is evaluated with MaterialX's analytic GGX directional-albedo approximation, which
the specification permits as an implementation of the directional integral. Because Harmonia's
actual coat lobe includes multiple-scattering compensation, the same compensation is included
in its directional reflectance. The coat uses exact dielectric Fresnel (`F90=1`), not the
base-specular low-F0 `F90` fade. Nonzero anisotropic roughness uses the same averaged alpha as
coat evaluation; the authored smooth limit uses exact dielectric Fresnel. MaterialX also offers
table and Monte Carlo directional-albedo implementations; neither is required for semantic
parity, and no Adobe table data is embedded. At the horizon, only a negative coat cosine
suppresses the exterior passage; smooth `cos=0` evaluates exact Fresnel and therefore has zero
base transmittance, while rough zero uses the analytic model rather than an added clamp.

The analytic approximation is not claimed to match the compensated actual lobe exactly. The
4096-sample focused furnace probe retains the existing 0.005 limit; the earlier 65536-sample
run still left roughly a 1% residual. Thin film belongs to the base microfacet interface, not
the separate `coat_bsdf`; the coat therefore uses an exact-dielectric GGX helper with no film
input, and an on/off probe proves that changing film parameters cannot perturb that coat.

**Coat darkening** implements the specification's recommended general model (lines 975–1011):
`Ks` is directional `F(ωo, eta_c)`; `Kr` uses the printed hemispherical-Fresnel approximation
from lines 1681–1689; `K = lerp(Ks, Kr, rb)`; `rb` follows the `rd` / `rm` equations using the
coat-aware unmodulated normal-incidence `Fs`; and `Delta=(1-K)/(1-Eb*K)` is modulated by
`coat_weight*coat_darkening`. `Eb` is the component-slab estimate in
`openpbrBaseAlbedoEstimate`, including neutral nonabsorbing transmission. The official
reference graph's Kr-only darkening is a simplification of this recommendation. Adobe's
average-Fresnel `Ks`, component-specularity-weighted roughness, adjusted roughness, and
particular `Eb` are different production heuristics, not substitutes for these equations.
The opaque glossy-diffuse estimate includes the specification's
`E_glossy + (1-E_glossy)*base_color` redistribution (lines 658–671), using the modulated,
coat-relative IOR and colored specular response. Independent known answers cover colored
specularity, subsurface, transmission and the unchanged metal control; clean-room Cycles commit
`1db8da84a861fa12b27fb9449eb7418ab82e2f60` independently uses the same redistribution. Adobe case
13 remains outside its unchanged 5% differential bound because Adobe's average-Fresnel `Ks`,
component-specularity roughness and particular `Eb` are not the specification's equations. The
correction is not presented as an Adobe-parity fix, and Cycles' different already-modulated-IOR
`rd` convention is not copied.

**Coat absorption** uses the specification's view-dependent two-pass factor (lines 1014–1024).
Since `Tcoat²=coat_color`, the implementation takes `Tcoat=sqrt(coat_color)` and applies the
refracted input/output path exponents in the coat frame. The official graph's simple
`coat_color` mix is a normal-incidence simplification. Sampling applies the incoming passage
before selection and the outgoing passage to delta base events; continuous events obtain both
through `evalBSDF`.

For a **solid exiting** hit (spec lines 1421–1433), only dielectric transmission is dimmed and
roughened by coat/fuzz. Base reflection uses raw base roughness and the uncoated internal Fresnel
ratio; it receives no coat darkening, directional attenuation, or fuzz attenuation. Dielectric
reflection uses the two-Fresnel solid-exit split: the `transmission_weight + subsurface_weight`
share reflects with untinted internal `F(eta_trans)` (TIR-capable) and the remaining
`specularWeight − (transmission_weight + subsurface_weight)` share with `specular_color · F(eta_opaque)`
at the non-inverted exterior IOR ratio, so the two shares sum to `specularWeight` and stay bounded
under TIR (`shaders/bsdf.slang`). The exterior coat contributes no eval/PDF/selection event. Interior transmission receives one absorption
passage at `-dot(transmitted_direction, coat_normal)`, matching Adobe's inside-branch oracle,
never an exterior incoming passage. The inside fuzz reflection receives one coat-absorption
passage, following the spec's tint statement. Thin-walled materials stay on their existing path.

The dielectric diffuse/subsurface base sits under the specular layer (`1 − E_spec`), applied
symmetrically in view/light. The eight lobe weights (diffuse, subsurface, specular, metal,
transmission, coat, fuzz, diffuse transmission) are computed in `computeLobeWeights`.

**Thin-film iridescence** is the spec model — a faithful port of MaterialX
`mx_fresnel_airy` (Belcour & Barla 2017): a full s/p-polarized Airy summation with the
spectral Gaussian sensitivity. For metals it uses the true **complex-IOR conductor
phase** (with `(n,k)` recovered from `base_color` + `specular_color` via the Gulbrandsen
2014 artist-friendly mapping), so anodized metals show vivid, physically-correct
interference color; dielectric bases use the Schlick interface, and the two are blended
by `base_metalness`.

**Fuzz/sheen** is the OpenPBR spec model — a faithful port of MaterialX's Zeltner et al.
2022 "Practical Multiple-Scattering Sheen Using Linearly Transformed Cosines". The LTC
coefficients and the sheen directional albedo are closed-form analytic fits (no lookup
table), and that directional albedo also drives the physically-correct, view-dependent
darkening of the layers beneath the fuzz.

**Subsurface** (bulk, non-thin-walled) is a **real volumetric random walk**, not a
diffusion or tinted-diffuse approximation: light refracts through the dielectric
interface (Fresnel-gated), takes an exponential free-flight walk with Henyey-Greenstein
phase scattering (`subsurface_scatter_anisotropy` = the phase mean cosine), and exits
through the interface with Fresnel-gated transmission / total internal reflection.
Extinction is **chromatic (per-channel)** — derived from `subsurface_radius` ×
`subsurface_radius_scale`, so the default `(1, 0.5, 0.25)` scale gives the characteristic
red-shifted subsurface glow. The observed `subsurface_color` is converted to the medium's
single-scatter albedo with the Hyperion/Arnold inversion (OpenPBR implementation notes,
equations 48 and 50): `α* = 1 − exp(−11.43 C + 15.38 C² − 13.91 C³)`, followed by
`α = α* / (1 − g(1 − α*))`. A
**hero-wavelength spectral-MIS estimator** samples one channel's mean-free-path per step
and reweights the others, and reduces exactly to the achromatic walk when the extinction
is gray (clear glass behaves exactly as before). The walk runs on its own bounce budget (it does
not starve surface transport). Thin-walled subsurface follows **OpenPBR 1.1.2**: it
degenerates into a diffuse reflection/transmission sheet where `subsurface_color` is
applied **exactly once** to each lobe, `subsurface_radius` / `subsurface_radius_scale`
are **ignored** (the sheet's scattering mean-free path is infinitesimal), and the sheet
splits by the phase anisotropy — reflection ½(1−g), transmission ½(1+g) — both lobes
shaped by `base_diffuse_roughness`.

**Transmission scattering** reuses the same volumetric walk: when `transmission_scatter`
is set, the smooth dielectric interior becomes a genuine scattering medium (milky/cloudy
liquids) rather than a fixed tint, while `transmission_color` / `transmission_depth`
provide the Beer–Lambert absorption. Transmission color follows the MaterialX tint rule:
the surface transmission is tinted by `transmission_color` at `transmission_depth` 0 and
is white for a deeper medium, where the walk realizes the color over the distance
traveled (extinction = −ln(color) / depth).

**Diffuse** is the Fujii model. Specular and coat reflection lobes are sampled with bounded VNDF
sampling (Eto and Tokuyoshi 2023), with `GGX_VNDF_PDF` gated to exact stretched-cap support
`o_z > -b`. Solid rough refraction is sampled with standard unbounded VNDF (Heitz 2018,
`sampleGGX_VNDF_Unbounded` with matching `ggxVndfPdfUnbounded` via `transmissionPdf`,
matching Cycles `microfacet_ggx_sample_vndf`) paired with
`transmissionPdf`: the bounded half-vector cap excludes microfacet normals that refract into
valid transmitted directions (0.1–3% of BTDF energy), whereas outside-cap reflected energy is
identically zero. Thin-film dielectric interfaces pair the same Airy reflectance `F` on
reflection with `1 − F` on transmission (`openpbrDielectricThinFilmFresnelRGB`).

`specular_weight` scales the dielectric reflectance. For the dielectric base it moves
the index of refraction toward 1 (`openpbrModulatedEta`, which applies the spec's limit
on the specular reflectance), so a weight of 0 removes the reflection at every angle
and weights above 1 are allowed. For the metal base it is the weight of the metal BSDF.

**Opacity.** `geometry_opacity` is the presence weight of the surface. In the shared
integrator, a ray passes through the surface with probability 1 − opacity and continues
without an interaction that counts as a bounce. Shadow rays return the product of
(1 − opacity) over all crossings, so a partially transparent surface casts a lighter
shadow.

**Bump and shadow terminator (Cycles fd544).** Bump/normal-map and smooth-normal shadow
terminator handling follows Cycles fd544's per-closure model inside `evalBSDF` and `sampleBSDF`:
`bumpShadowTerm` (Cycles `bump_shadowing_term`) gives the per-lobe multiplier `M_c` and
`maybeEnsureValidSpecularReflection` rotates specular microfacet normals `Nb` (and coat `cNb`)
toward the geometric normal `Ng` when needed (helpers in `shaders/bsdf_shared.slang`). Harmonia
forms one symmetric effective BSDF `f_eff` shared identically by evaluation (`evalBSDF`, used at
every NEE site too) and by continuation weights (`sampleBSDF` weight `f_eff·cos / pdf`), while
`pdfBSDF` stays the exact continuous proposal density in the matching valid microfacet frames.
So balance-heuristic MIS pairs the same integrand on both techniques, and no outer scalar factor
(the former Chiang 2019 `shadowTerminatorFactor`) multiplies throughput after MIS. Callers pass
the unperturbed smooth mesh normal `meshNormal` (`sd->N`) and raw outward `geoNormal` (`sd->Ng`)
to `evalBSDF`/`pdfBSDF`/`sampleBSDF`/`evalBSDFPassWeights`; both optional trailing arguments
default to 0, which makes every `M_c` exact 1 and is bit-identical to the legacy BSDF.

**Dielectric sidedness.** A hit carries the geometric normal as it comes from the
winding of the triangle, pointing outward. It is never turned to face the ray. Shading
works on a local copy turned toward the viewer, and the side test
`dot(view, geometric normal) < 0` selects the exiting branch of the BSDF: the relative
index of refraction is inverted, so Fresnel, Snell refraction and total internal
reflection are correct for a ray leaving the medium. `geometry_thin_walled` is exempt: a
thin-walled sheet has no interior, so its crossings do not depend on the side and never undergo
total internal reflection.

**Pure absorbers.** A medium whose single-scatter albedo is 0 (for example OpenPBR
transmission with `transmission_scatter = 0` and `transmission_depth > 0`) is not
walked. Its transmittance is the exact Beer–Lambert factor applied at the boundary,
with no sampling and no variance. Scattering media use the chromatic hero-wavelength
estimator.

The acceptance hierarchy is explicit: the [OpenPBR 1.1.2 specification](https://github.com/AcademySoftwareFoundation/OpenPBR/blob/v1.1.2/index.html)
and its [official OpenPBR reference implementation](https://github.com/AcademySoftwareFoundation/OpenPBR/blob/v1.1.2/reference/open_pbr_surface.mtlx)
are normative. [MaterialX](https://github.com/AcademySoftwareFoundation/MaterialX) is checked
separately for graph interpretation and shader generation; its separately maintained
own copy of the OpenPBR surface node definition is not conflated with the official graph. Adobe
`openpbr-bsdf` identifies its parameter set as OpenPBR 1.1.1 and is used only for implementation
comparisons and explicitly named differential diagnostics. Parameter names follow OpenPBR and
`mx_*` names are retained where MaterialX supplies the relevant implementation technique.

## Shared shaders

Every module of `shaders/`, grouped by what it serves. Each file has a header comment
that states its part.

| Group | Module | Role |
|-------|--------|------|
| GPU types and math | `gpu_types.slang` | GPU struct layouts shared by both renderers (`GpuVertex`, `GpuMaterial`, `GpuEmissiveTriangle`, `GpuTextureMeta`, `textureCoordinates`, constants) |
| | `common.slang` | Re-exports the GPU types. Each renderer shadows it with its own copy that adds renderer bindings |
| | `math.slang` | Sampling, GGX and micrograin helpers, tangent frames, VNDF sampling |
| | `rng.slang` | Owen-scrambled Sobol' sampler |
| | `aces.slang` | The full ACES 1.0 SDR Video transform (RRT 1.0.3 and the RGB-monitor ODT 1.0.3), not the fitted curve |
| Material model | `bsdf_shared.slang` | OpenPBR layer primitives: lobe weights, Fresnel, thin film, sheen, microfacet energy compensation, unbounded Heitz VNDF pdf helper, and Cycles fd544 bump/terminator helpers (`bumpShadowTerm`, `maybeEnsureValidSpecularReflection`) |
| | `bsdf.slang` | Layer assembly: `evalBSDF`, `pdfBSDF`, `sampleBSDF` |
| | `surface.slang` | Builds the OpenPBR surface frame at a hit (texture maps with their UV transforms and projections, tangent frame, back-face logic) |
| Light transport | `path_integrator.slang` | The shared surface estimator: stochastic opacity gate (one `presenceRoll` per point and sample; pass-through consumes no bounce and evaluates nothing else), matte-holdout check, guarded emission, next-event estimation for emissive triangles/spheres, analytic point/spot/directional/rect lights (`evalAnalyticLightNEE`) and environment, MIS, BSDF continuation with per-lobe `M_c`, and Russian roulette from `kRRMinDepth` (3). Emission never terminates the path: `evalEmissionGuarded` adds it on camera rays (`depth == 0`), after delta/specular bounces, when no emissive triangles are sampled, or for textured emitters at every depth; untextured NEE-sampled emitters leave other direct hits to NEE. Parallel light-path AOV tagging runs behind `aovEnabled` without touching radiance, throughput, seed or sampling |
| | `aov_types.slang` | The light-path AOV decomposition (`AovBuckets`), at the bottom of the layer graph so the renderer payloads and the shared estimator share one struct |
| | `env_sample.slang` | Environment-map importance sampling through a separable CDF; pure functions, no global state and no imports |
| | `env.slang` | Hyperion's wrapper that samples the environment map for a direction through its CDF buffers; Theia calls `env_sample.slang` directly |
| | `medium_state.slang` | The renderer-neutral two-level participating-medium state: the current medium and the one enclosing it |
| | `medium_walk.slang` | Per-event math of the volumetric random walk; each renderer drives its own walk loop |
| | `haze.slang` | Distance haze between the camera and the scene: optical depth, composite, transmittance. Pure math, called by both renderers on the radiance of a camera ray |
| | `photon_types.slang` | The 64-byte photon record, importable without renderer globals |
| | `photon_map.slang` | Sorted spatial-hash photon storage with the shared Henyey-Greenstein evaluation |
| | `photon_source.slang` | Photon source sampling: the infinite environment, area and cosine emitters, and the analytic lights, each with its selection density |
| Presentation | `accumulation.slang` | Running average of the HDR image |
| | `denoiser.slang` | The A-SVGF denoiser |
| | `glare.slang` | The lens glare: the prefilter into level 0, the downsample of a level, the upsample of a level |
| | `tonemap.slang`, `tonemap_vert.slang` | The fullscreen pass of the tone mapper: the fragment and the vertex shader |
| | `nrd_contract.slang` | The validation of the physical inputs that the NRD packing and the composition share |
| | `nrd_pack.slang` | The NRD guide packing entry; no non-finite input is sanitized into a valid signal |
| | `nrd_compose.slang` | The scene-linear ReLAX composition entry; it reads and writes no raw HDR or reference image |
| Animation | `deform.comp.slang` | Morph targets followed by skinning, one dispatch per deformed sub-mesh |
| Specular manifold sampling | `sms.slang` | Reciprocal-probability accounting for one fixed root (Zeltner et al. 2020, Algorithm 2) |
| | `sms_geometry.slang` | Manifold differential geometry, independent of the renderer data layouts |
| | `sms_solver.slang` | The bounded manifold solve for a fixed specular chain |
| | `sms_partition.slang` | Trust regions in primary space (Hong et al. 2025, section 3) |
| | `sms_prior.slang` | Priors as frozen tile unions (Hong et al. 2025, section 4) |
| | `sms_transport.slang` | The supported transport domain, shared by the SMS proposal and the path-tracing ownership |
| | `sms_path.slang` | The partition of a path between SMS and ordinary path tracing by its actual events |
| | `sms_types.slang` | The work record (`SmsWorkRecord`) and its constants, importable without renderer globals |
| | `sms_work.slang` | The frozen receiver, light and root ABI used by the ray-tracing preparation, the compute trial site and the resolve |
| | `sms_queue.slang` | The GPU queue ABI (pending, ready, failed states); no renderer globals |
| | `sms_queue_control.slang` | The compute entry that operates the queue; the operation comes from the push constant |
| | `sms_queue_validate.slang` | The compute entry that checks that the queue exhausted without dropping a live record |
| | `sms_compute.slang` | The common compute source, specialized by each renderer's scene, hit and texture types |
| | `sms_volume_compute.slang` | Hyperion's opt-in volume-receiver branch, included by `sms_compute.slang` |
| Tests and probes | `subgroup_bench_atomic.comp.slang`, `subgroup_bench_scan.comp.slang` | The two arms of the compaction micro-benchmark: a per-thread atomic counter against a subgroup prefix sum |
| | `pipeline_binary_probe.comp.slang` | The kernel of the pipeline binary probe, dispatched from a pipeline created from a captured binary |
| | `perf4_probe.rgen.slang`, `perf4_probe.rchit.slang`, `perf4_probe.rmiss.slang` | The ray reorder probe: a raygen, a closest-hit and a miss shader that record the hit distance and the primitive id of every ray |

The entries of the last group are compiled with the other entry shaders
(`HARMONIA_ENTRY_SHADERS`) and used only by `tests/component/test_subgroup_bench.cpp`,
`tests/component/test_pipeline_binary_probe.cpp` and
`tests/component/test_perf4_reorder_probe.cpp`.

All shaders in this directory are compiled from Slang to SPIR-V at build time by the
`compile_slang_shaders` CMake function (`cmake/CompileShaders.cmake`) with
`-matrix-layout-row-major`. The binaries land in the build directory's `shaders` folder
and are loaded through the absolute path in `HARMONIA_SHADER_DIR`, never relative to the
working directory. Entry shaders are listed in `HARMONIA_ENTRY_SHADERS` in
`CMakeLists.txt`. The renderers import the shared modules by adding Harmonia's
`shaders/` directory to their include path.

### Specular manifold sampling

Specular manifold sampling (SMS) finds paths through one or two perfectly specular
events (a mirror, a thin pane of glass) by solving for the positions on the specular
surfaces, and estimates them with the reciprocal-probability method of Zeltner et al.
(2020). Hong et al. (2025) added the trust regions and priors that are implemented in
`sms_partition.slang` and `sms_prior.slang`. The renderers own the scene queries and
supply them through the compute source `sms_compute.slang`; `sms_path.slang` decides
which paths SMS owns and which stay with ordinary path tracing.

Rules that the implementation follows and that a change must keep:

- A path belongs to SMS because of its events (a specular prefix and a first opaque
  receiver), never because a solve happened to succeed. Everything else stays with
  path tracing.
- The trials that estimate the reciprocal probability are not capped. Work that is not
  finished is paused and resumed through `SmsPass` and the frame-completion adapter;
  an image accumulates only completed work.
- The initial and the repeated trials use the same solver and seed rule, and every
  root that contributes has a non-zero chance of being found.
- The reservoir (`SmsReservoir` in `sms_types.slang`) stores its weight and its sample
  count as float bit patterns in integer fields (`asuint` and `asfloat`). A converted
  float value written there instead multiplies the pooled energy by about 2270.

Scattering media, dispersion and chains longer than two specular events are not
handled by SMS; they stay with ordinary path tracing.

## Presentation stages and the two-tier output contract

The scene pipeline includes a shared **A-SVGF** denoiser stage before tone mapping (when
`stages.denoiser` is enabled): an à-trous wavelet edge-stopping filter with temporal
accumulation and an adaptive per-pixel gradient that reprojects history via motion vectors
(so camera motion does not reset the temporal history). It filters accumulated HDR with
guide buffers (`gNormal`/`gDepth`) and blends history in fixed-view mode.

Before the à-trous chain, an order-statistic prefilter rejects only an isolated bright impulse
whose luminance exceeds 32 times that of its brightest valid 3×3 neighbor. It substitutes the
actual median-luminance neighbor, preserving local chroma and the pixel's sample metadata. Any
bright supporting neighbor makes the center ineligible, so coherent highlights, pairs and lines
survive. A separate dispatch publishes these replacements before spatial filtering reads the
image. This processing affects only the denoised presentation image, never the raw HDR input.

**Two-tier output contract (presentation vs reference).** The à-trous kernel has a **fixed
pixel radius**, so the structure it destroys scales with render resolution and does **not**
vanish as samples increase — a denoised image is therefore **not** a converging image. By
default the denoiser is forced off for offscreen capture (`--output`) and with `--no-postfx`,
in **both** renderers (`RenderSession.cpp`), so those captures are the raw scene-referred estimator
result that parity is measured against. Convergence to the reference comes from accumulation
alone, not from the filter.

For visual previews, `--denoise-capture` deliberately enables the same denoiser in the
headless path. The tone-mapped PNG and an additional `<stem>_denoised.exr` are exported
from the same denoised scene-linear image; the PNG is not an intermediate for the EXR.
The primary EXR is exported separately from `m_hdrImage` and remains the raw estimator
result. This opt-in does not change parity or reference-capture defaults. `--no-postfx`
takes precedence and disables it. Theia applies
the same raw-reference rule to its remaining presentation aids: firefly clamps and
secondary-bounce roughness regularization switch off for `--output`, and camera jitter is
forced on so the capture integrates the same pixel footprint as Hyperion's per-sample jitter.

A scene or render preset that enables the denoiser stage explicitly
(`enable_denoiser_stage`, or `stages.denoiser` in a `[render]` table) still cannot be used
for a raw-only capture: the scene load stops with an error instead of writing a filtered
image. The explicit `--denoise-capture` mode is the supported exception because its raw EXR
is preserved independently.

The runtime flags are listed under [Denoiser](#denoiser).

The pass also contains a converging blend (Denisova et al., I3D 2024) that approaches the
unfiltered image as the sample count grows. It is reached only through the pass setting
`convergingMode`; no command-line flag enables it and neither application turns it on.

The lens glare is the other presentation stage of the host. Unlike the denoiser it does
not filter the frame, so it is allowed in a capture: in the PNG, never in the EXR. It is
described next.

## Lens glare

The lens glare is the light a lens scatters from the bright parts of the frame. It is a
stage of the host (`pipeline::GlarePass`, `shaders/glare.slang`) that runs after the
accumulation and the denoiser, on the image the tone mapper reads. The tone mapper adds
the glare to the frame before its tone curve, so the glare is tone-mapped like the light
of the scene. It is on with `--glare` above zero, in the interactive window and in a
capture ([Glare flags](#glare)).

**Algorithm.** The frame is downsampled into a chain of levels, each half the size of
the one before, with the 13-tap filter of Jimenez (SIGGRAPH 2014). Level 0, at half the
resolution of the frame, takes only what lies above the threshold: of a texel with the
luminance L, the part above the threshold contributes, through a soft knee of half the
width of the threshold below it. The chain is then upsampled from the coarsest level: each
level is the downsampled level of its size plus 0.8 times the level below it under a tent
filter two texels wide. So the glare of a small bright object spreads over widths that
double from level to level, with a weight that falls by 0.8 each time, and the glare of a
frame that lies below the threshold everywhere is exactly zero.

Three compute entries of `glare.slang` form the stage: the prefilter into level 0, the
downsample of a level, the upsample of a level. There are at most six levels; a level
exists while both of its dimensions are at least 2, and a frame too small for one has no
glare. The levels and the result are 32-bit float, the format of the frame, so that they
carry the whole range of the frame. The result lies at half the resolution of the frame
and the tone mapper reads it under bilinear filtering; a 32-bit float image is not
guaranteed to support linear filtering, so the draw interpolates it itself.

**What the threshold means.** It is a luminance of the exposed frame, in scene-linear
units: 1.0 is reference white. A sky at 2 to 8 units lies above 1.0 almost everywhere,
and the glare of the sky is then a veil over everything in front of it. The threshold is
raised to the light sources of the scene: with the sky at 0.3 units and the sun at 30 to
130 units, 6 scatters the sun and the brightest glints and nothing else.

**Tests.** `tests/component/test_glare_pass.cpp` compares the GPU with the reference in
`tests/fixtures/GlareReference.hpp`, which is written in double precision from this
description: mixed frames of two sizes, a constant, a frame below the threshold, the
levels for several extents and the configurations the pass refuses. The measured error
of the GPU is within 1.1 percent of the bound derived from float32 rounding.
`tests/integration/test_capture_glare.cpp` writes known frames through a capture and
compares the PNG with the reference of the whole display path for the ACES and the
Reinhard curve: the PNG is within one step of 255, the EXR is the frame, a frame below the
threshold gives the same PNG with and without glare, and `--no-postfx` gives the PNG
without glare. On a local stress-test scene (not part of the repository) at 1280 by 720 the PNGs of both
renderers are
within one step of 255 of the prediction from their own EXR, with and without glare, and
Theia agrees with Hyperion on the glare around the sun within 2 percent.

The stage writes its result through the tone mapper with the selected output color space,
so the HDR10, HLG, scRGB and Display P3 outputs carry the glare as well.

## Device layer

**Principle: GPU-driven.** All draw and dispatch parameters are written on the GPU. The
CPU records commands and never reads counts or parameters back to decide what to
dispatch. The one exception is the completion status of a frame, described above.

The device is created in `src/harmonia/vulkan_init/Context.cpp` and
`src/harmonia/vulkan_init/Capabilities.cpp`. Among the devices that pass the checks
below, the one with the highest score is chosen (a discrete GPU before an integrated one,
then the largest supported 2D image size). A dedicated compute queue family is used
for asynchronous compute when the device has one.

### Required Vulkan features and extensions

A device that lacks any of these is not selected. There is no fallback path.

| Feature or extension | What it is used for |
|----------------------|---------------------|
| Vulkan 1.2: `bufferDeviceAddress`, `descriptorIndexing`, `runtimeDescriptorArray`, `descriptorBindingPartiallyBound`, the storage-buffer, sampled-image and storage-image `descriptorBinding*UpdateAfterBind` features, `timelineSemaphore` | Bindless textures; one synchronization primitive (timeline semaphores) for every wait |
| Vulkan 1.3: `synchronization2`, `dynamicRendering`, `maintenance4` | Synchronization 2 barriers; rendering without render passes |
| Vulkan 1.3: `shaderDemoteToHelperInvocation` | The `geometry_opacity` cutout uses `discard`, whose SPIR-V requires this feature |
| Vulkan 1.4: `pushDescriptor`, `maintenance5`, `hostImageCopy` | Push descriptors; 64-bit buffer usage flags; textures are uploaded from host memory straight into an optimally tiled image (no staging buffer) |
| Core: `fragmentStoresAndAtomics`, `independentBlend` | Image stores from fragment shaders; a separate blend state per color attachment |
| `VK_KHR_acceleration_structure` (`accelerationStructure`, `descriptorBindingAccelerationStructureUpdateAfterBind`) | Acceleration structures |
| `VK_KHR_ray_tracing_pipeline` (`rayTracingPipeline`) | Ray-tracing pipeline (Hyperion) |
| `VK_KHR_ray_query` (`rayQuery`) | Ray queries in compute shaders (Theia) |
| `VK_KHR_ray_tracing_maintenance1` (`rayTracingMaintenance1`, `rayTracingPipelineTraceRaysIndirect2`) | Ray dispatch with GPU-written parameters |
| `VK_KHR_device_address_commands` (`deviceAddressCommands`) | Acceleration structures are created from a device address only (`vkCreateAccelerationStructure2KHR`) |
| `VK_KHR_robustness2` (`nullDescriptor`) | An absent optional resource is bound as a null descriptor instead of a dummy image. `robustBufferAccess2` and `robustImageAccess2` are deliberately not enabled |
| `VK_EXT_descriptor_buffer` (`descriptorBuffer`) | Descriptors are written into GPU buffers. The library has no descriptor pools or descriptor sets |
| `VK_KHR_swapchain`, `VK_KHR_deferred_host_operations` | Presentation; asynchronous acceleration-structure driver operations |

Every advertised `VK_KHR_maintenance<N>` extension is enabled as well.

At instance level, `VK_KHR_get_surface_capabilities2` is always requested;
`VK_EXT_swapchain_colorspace` (HDR and wide-gamut swapchains) and `VK_EXT_debug_utils`
(object names, validation messages) are requested when the loader advertises them.

### Optional extensions

Each optional extension is probed and enabled only when the device advertises it and,
where the row says so, the feature bit is supported. The memory-priority pair is additionally
opt-in (`Context::Config::memoryPriority = true`, through `RenderSession::Desc::memoryPriority`,
or `HARMONIA_MEMORY_PRIORITY=1`, which the window host reads into it). The flag is a member of
`DeviceContext` (`src/harmonia/DeviceContext.hpp`).

| Extension | Flag | Used for |
|-----------|------|----------|
| `VK_EXT_ray_tracing_invocation_reorder` | `serSupported` | Shader execution reordering in the renderers' ray-tracing passes |
| `VK_KHR_ray_tracing_position_fetch` | `positionFetchSupported` | Vertex positions of a hit triangle in object space |
| `VK_EXT_mesh_shader` | none | Mesh and task shaders. Theia's rasterizer needs them; the result of the probe is internal to `vulkan_init` |
| `VK_EXT_device_generated_commands` | `dgcSupported` | GPU-generated draw commands (Theia) |
| `VK_KHR_opacity_micromap` | `opacityMicromapSupported` | Per-microtriangle opacity for cutouts. A scene that uses micromaps does not load without it |
| `VK_EXT_pageable_device_local_memory` with `VK_EXT_memory_priority` | `pageableMemorySupported` | Opt-in only (`Context::Config::memoryPriority` / `HARMONIA_MEMORY_PRIORITY=1`; off by default). Passes allocator priorities so the driver may page device-local memory under pressure; allocator priorities default to the neutral spec value `0.5`. Off by default keeps device-local allocations untagged |
| `VK_KHR_calibrated_timestamps` | `calibratedTimestampsSupported` | Correlates the GPU clock with the host clock; logged once at start-up |
| `VK_KHR_present_id` with `VK_KHR_present_id2` | `presentIdSupported` | Each present is tagged with a monotonically increasing ID |
| `VK_KHR_present_wait` with `VK_KHR_present_wait2` | `presentWaitSupported` | Wait until a given present is on screen (`Swapchain::waitForPresent`) |
| `VK_KHR_present_mode_fifo_latest_ready` | `fifoLatestReadySupported` | V-synced presentation of the latest completed image (lower latency) |
| `VK_KHR_device_fault` | `deviceFaultSupported` | After a device loss: logs every fault report (flags, description, fault and instruction addresses, vendor entry) and writes the vendor blob as `device_fault_<timestamp>.bin` |
| `VK_EXT_device_address_binding_report` | `addressBindingReportSupported` | Logs every buffer and image binding address so that the addresses in a fault report can be matched to resources |
| `VK_KHR_swapchain_maintenance1` | `swapchainMaintenance1Supported` | Present fences and image release on resize, so the old swapchain is retired without waiting for the whole device. Without it the resize path waits for the device to become idle |
| `VK_EXT_memory_budget` | `memoryBudgetSupported` | OS budget/usage reporting: drives VMA budget-aware block sizing (`VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT`, refreshed per frame via `vmaSetCurrentFrameIndex` and throttled during scene-load texture uploads), the pre-capture swap advisories (at >80 % of budget or <1.5 GiB headroom, with the existing heap-budget warning text and the own/foreign split of the usage), the opt-in `HARMONIA_FAIL_OVER_BUDGET` / `HARMONIA_MAX_DEVICE_MEMORY_MIB` non-crash budget guards where `HARMONIA_BUDGET_GUARD_SCOPE` places them, and the `memory pressure:` foreign-pressure warning ([Memory guards](#memory-guards)) |
| `VK_EXT_present_timing` | `presentTimingSupported` | Past-presentation timing, logged with `HARMONIA_PRESENT_TIMING=1`. Telemetry only |
| `VK_KHR_shader_subgroup_rotate` | `subgroupRotateSupported` | Subgroup rotate operations (enabled through the Vulkan 1.4 feature structure) |
| `VK_KHR_shader_maximal_reconvergence` | `shaderMaximalReconvergenceSupported` | A shader may rely on its subgroup reconverging after divergent branches |
| `VK_KHR_shader_subgroup_uniform_control_flow` | `shaderSubgroupUniformControlFlowSupported` | A shader may declare that its control flow is uniform across the subgroup |
| `VK_KHR_shader_quad_control` | `shaderQuadControlSupported` | Quad operations in compute and ray-tracing shader stages |
| `VK_KHR_pipeline_binary` | `pipelineBinarySupported` | The pipeline binary cache below |

Of the four subgroup/quad extensions at the end of the table above
(`VK_KHR_shader_subgroup_rotate`, `VK_KHR_shader_maximal_reconvergence`,
`VK_KHR_shader_subgroup_uniform_control_flow`, `VK_KHR_shader_quad_control`), none is used by
renderer shaders today (`subgroup_bench_scan` uses core `WavePrefixSum`, not these extensions);
they are enabled only when advertised. The current shader toolchain is Slang 2026.23.1
(Vulkan SDK 1.4.370.0), not the older 2026.17 build.

The NRD configuration additionally has one proven core requirement, not a vendor extension:
`shaderStorageImageWriteWithoutFormat` is probed and enabled when advertised, with
`DeviceContext::shaderStorageImageWriteWithoutFormatSupported` recording the result. The isolated
`NrdVulkanAdapter` rejects its absence and verifies sampled/storage support for every external
and internal-pool format, including `VK_FORMAT_A2B10G10R10_UNORM_PACK32`, the Vulkan spelling of
NRD's R10 normal/roughness guide, and RGBA16 2.5D screen motion. Its native pipeline/dispatch
tests and the separate `NrdGuidePipeline` packing/composition tests do not make either facility
a production rendering backend.

The memory allocator (VMA) is created with
`VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT` and
`VMA_ALLOCATOR_CREATE_KHR_MAINTENANCE5_BIT`; with pageable memory
`VMA_ALLOCATOR_CREATE_EXT_MEMORY_PRIORITY_BIT` is added.

### Pipeline binary cache

`core::PipelineBinaryCache` (`src/harmonia/core/PipelineBinaryCache.cpp`) saves the
driver's compiled pipeline binaries to disk and creates pipelines from them in later
runs, so a pipeline is not compiled again after the first run. A measured cold compile
of one small compute pipeline took 90.7 ms; creating it from its saved binary took about
0.1 ms.

- The cache is on by default. Its directory is `pipeline-cache` next to the executable;
  `HARMONIA_PIPELINE_BINARY_CACHE` selects another directory, and the value `off` or
  `0` disables the cache. When `VK_KHR_pipeline_binary` is not available, cache
  creation fails, an error is logged and every pipeline is created normally.
- It is used by every pipeline the library creates at run time: the accumulation pass,
  the denoiser (`SceneOutputCopyPass`), the glare pass, the step pipeline of the SMS
  pass, the deformation pass, the tone mapper, the NRD guide pipeline and the NRD
  Vulkan adapter of the component tests, and the ray-tracing pipeline in
  `renderer::Pipeline`. Theia routes its own pipelines through the same helper.
- Each pipeline has an entry named after the driver's pipeline key (in hexadecimal) and
  a hash of the pipeline's debug name: `<key>-<hash>.pbinc`. The driver key alone is a
  comparison key: two pipelines with different state can share it while the driver still
  rejects the other's binary. The debug name keeps the entries apart.
- A `globalkey` file holds the driver's global key. When the driver, an enabled layer
  or a feature changes, the global key changes and every entry is deleted; all
  pipelines are captured again on that first run.
- When the driver returns no usable key for a pipeline type (observed with
  ray-tracing pipelines on driver 621.14), that pipeline is created normally. An entry
  that does not parse is deleted and captured again. A driver failure on an entry that
  parses (`vkCreatePipelineBinariesKHR`, or a creation from the binary that does not
  succeed) proves nothing about the entry: the same entry is tried once more, and only a
  second failure deletes it (`EntryRetry`), so one transient driver failure never costs
  the cached blob and the minutes of driver JIT behind it. A creation that times out or
  was poisoned keeps the entry and fails as before.
- A cache file is written completely or not at all: the bytes go to
  `<file>.<pid>.<serial>.tmp` in the cache directory and that file is renamed over the
  target (`core::writeFileAtomically`), so two agents that share an executable directory
  never read a torn entry. The temporary files of interrupted writers are removed with
  their entries when the global key changes.

### Acceleration structures

- All bottom-level and top-level acceleration structures are built on the device with
  `vkCmdBuildAccelerationStructuresKHR`. The host-side build function is deprecated by
  Khronos and is not used.
- Acceleration structures are created with `vkCreateAccelerationStructure2KHR` from a
  device address. The legacy creation function is not used.
- A skinned or morphed mesh builds its BLAS so that it can be refit in place
  (`SceneBase::refitDynamicBlases`).
- Static BLASes (`allowUpdate = false`) are compacted immediately after their build
  (`compactAccelerationStructure`, device-side `COMPACT` copy to the exact queried compacted
  size) and the larger build allocation is retired before the next mesh builds. Position-fetch
  and traversal results are unchanged; update-capable BLASes are never compacted so they can
  still refit in place. If a driver compaction fails, the valid uncompacted BLAS is kept and a
  warning is logged.
- `TriangleMesh::releaseStaticHostData()` releases static CPU vertex/index arrays (caching the
  exact `objectAabb` in `m_data.bounds` first) for callers that no longer sample host triangles
  after build; it is a no-op on dynamic meshes. Theia calls it in `Scene::finishBuild` by default
  (`THEIA_STATIC_HOST_MESH_DATA=0` or `keep` retains host arrays). Hyperion never calls it
  because photon medium-containment checks sample host triangle arrays at runtime.
- The TLAS update policy for animated scenes is shared (`updateTlas` in
  `src/harmonia/scene_rt`): the TLAS is refit while it was built for update and a full
  rebuild is done on every 128th update by default; a rebuild changes the device
  address and the renderers rebind it.
- Vertex positions fetched with `VK_KHR_ray_tracing_position_fetch` are in object
  space and must be transformed by the instance matrix before use.

## Parity methodology

Theia must converge to Hyperion. Every change that can alter the rendered image is
checked by comparing captures of both renderers.

### Contract

- The reference is a Hyperion EXR and the candidate is a Theia EXR, both written with
  `--output` (scene-referred linear values; the denoiser is off in a capture). A PNG is
  never compared.
- Both renders use the same resolution and the same working color space (the same
  `[render]` preset).
- The Hyperion reference needs enough samples. At the manifest budget it is rendered
  with `--spp 256`; a reference with few samples is noisy and inflates every difference.

### Budget and limits

The comparison runs at 320 × 240 pixels with 256 samples per pixel (Hyperion)
against 256 accumulated frames (Theia), over the 15 manifest scenes. All four limits
must hold for every scene (a strict AND):

| Metric | Catches | Computed on | Limit |
|--------|---------|------------|-------|
| `mean_diff` | Overall absolute error | Scene-referred luminance, in 1/255 units | ≤ 120 |
| Rel-MSE | HDR error that bright pixels do not dominate | Scene-referred luminance | ≤ 250 |
| SSIM | Structural and contrast differences that a mean misses | Tone-mapped sRGB | ≥ 0.6 |
| Luminance-histogram correlation | A global shift of brightness | Scene-referred luminance | ≥ 0.8 |

The definitions of the metrics and the tools that compute them are in
[tools/README.md](tools/README.md). The limits were measured for this budget: each sits
between the spread of two clean renders of the same scene and the values of renders that
are completely different. They catch a wrong rendering, not Monte-Carlo noise, and they
must be measured again when the budget changes. The measured values and the method are
in [PLAN.md](PLAN.md), section 7.

Known limitation: every compared metric is based on luminance. A swapped color channel that
keeps the luminance is not detected.

### Beyond the limits

- **Bias or noise.** `tools/check_consistency.py` compares Theia with itself at growing
  frame counts and with a converged Hyperion reference. A difference that shrinks with
  more samples is variance; what remains at convergence is bias and is fixed in the
  code that causes it, never tuned away.
- **Where and how it differs.** `tools/compare_renders.py --signed` prints the signed
  difference and writes a diverging heatmap (blue: candidate darker, red: brighter).
- **Looking at the images.** The PNG pairs of the two renderers are also reviewed by
  eye. A scene that meets every limit but looks different is a finding.

### Tools

| Step | Tool |
|------|------|
| Render the manifest scenes with both renderers and compare | `tools/render_and_validate.py` |
| Compare directories of renders that already exist | `tools/validate_renders.py` |
| Compare two images | `tools/compare_renders.py` |
| Compare two animated sequences | `tools/compare_sequences.py` |
| Check that runs produce no validation message and no app warning/error (default gate: 60 runs = 15 manifest scenes × 2 renderers × plain and `--glare`, validation on; 60/60 clean on v1.3.0-pre-alpha) | `tools/check_vulkan_validation.py` |
| Check that a capture never contains denoised pixels | `tools/test_denoiser_contract.py` |

The scene set and the limits are in `tools/validation_manifest.toml`.

## Testing

```text
ctest --test-dir build --output-on-failure      # all tests
ctest --test-dir build -LE analysis            # without the analysis tests
```

The four binaries are registered in `tests/CMakeLists.txt`. The counts are the cases of
the gtest discovery files in `build/tests/` of 2027-01-01; the script tests are counted
as registered.

| Suite | Executable | Cases | Content |
|-------|------------|-------|---------|
| Unit | `harmonia_unit_tests` | 293 | CPU only, no Vulkan: color spaces, transfer functions, the ACES transforms and the tone mappers, command-line parsing, camera assembly, scene lights, animation evaluation and the sequence clock, the evaluated camera pose of a scene, the reader port against Aether's own parsers, validators and evaluation (one receipt per method, the error texts included) and the routing of a scene's evaluations through an injected evaluation, math, RNG, environment and emissive sampling, procedural geometry, device-fault file names, pipeline-creation feedback labels, the DDS parser, block counts and mip chains, host image upload, denoising resources, the NRD adapter, texture metadata, the environment bounds, the quiesce backoff and the drain deadline, the host-commit and device-memory guards, the error latch, the machine profile resolver and the thread cap with its OpenImageIO read-back, the warm-entry retry of the pipeline cache and its atomic file write |
| Component | `harmonia_component_tests` | 215 | Vulkan objects, shaders and passes on one shared device context: buffers, images, command pools, accumulation, the denoiser and its DN3 blends, SMS kernels and queue, deformation (morphs, LBS and DQS), the glare pass, the pipeline binary cache and the pipeline binary probe, the subgroup compaction benchmark, the ray reorder probe, the one-shot timeout, host image upload of decoded and DDS textures, TLAS refit, the frame-completion contract, skinning at run time, the photon map, the sampler cache and the texture metadata table, the ACES transform on the GPU, the texture coordinates against the Python oracle, the surface frame and the input maps, the BSDF measurement, thin-wall and parity-batch suites, and the real-shader GPU OpenPBR/AOV/bump-terminator conformance suites (`OpenPbrConf_*`, `BsdfSamplerConsistency_*`, `AovLightPass_*`, `BumpTerminatorFixture.*`, `RectLightMisFixture`, `ThinSmoothSampleFixture` in `tests/component/test_openpbr_conformance.cpp`, `tests/component/test_bsdf_sampler_consistency.cpp`, `tests/component/test_aov_light_pass.cpp`, `tests/component/test_bump_terminator.cpp`, `tests/component/test_rect_light_mis.cpp`, `tests/component/test_thin_smooth_sample.cpp`) |
| NRD | `harmonia_nrd_component_tests` | 19 | A focused binary with the NRD and denoiser cases of the component suite (`NrdVulkanAdapterFixture`, `NrdGuidePipelineFixture` and five `SceneOutputCopyPass_*` cases), so the stage can be built and tested on its own; its 19 cases are registered twice |
| Integration | `harmonia_integration_tests` | 53 | Full context creation: context (with a window), scene loading (asset paths, presets and stage toggles, reader-resolved references and refusals, `post_tonemap` from the description, the working color space and the full ACES view, matte, skins and morphs), IBL encoding, frame completion in a capture, capture failures, shutter captures, capture glare, the tone curves of a capture, and the headless render session (a window-less `RenderSession` writes the capture of the window host byte for byte; frames driven directly with the timeline read back) |
| Analysis (ctest label `analysis`) | scripts | 11 | `test_tidy`, `test_arch`, `test_docs_refs`, `test_seams`, `test_check_seams`, `test_check_dead`, `test_mermaid`, `test_dead`, `test_compare_metrics`, `test_compare_sequences`, `test_texture_coordinates_oracle` |

The component and integration suites skip their tests when no Vulkan device is
available; a skipped test is not a pass. Every test is registered with `RUN_SERIAL`, so
`ctest -j` does not run tests in parallel. That covers one `ctest` call only: run one
repository's suite at a time, and never together with a render. Validation layers
(`VK_LAYER_KHRONOS_validation`) are on by default in context creation and test fixtures.
Test discovery (`gtest_discover_tests`) has `DISCOVERY_TIMEOUT 60` in `tests/CMakeLists.txt`
(CMake's 5 s default failed on a loaded machine), and every suite an explicit `TIMEOUT
3600`, a scheduling bound far above its workloads.

The last measured full run is of 2027-01-01, taken when 580 tests were registered with
`-LE analysis`: **579 pass and 1 skips intentionally** (CTest prints
`100% tests passed out of 580`, exit 0). The one skip is
`SceneOutputCopyPass_DN3M4ProductionSceneConvergence` in
`tests/component/test_scene_output_copy_pass_dn3m4.cpp`: it calls `GTEST_SKIP` by design unless
`HARMONIA_DN3M4_DIR` names a prepared ladder directory, so default `ctest` stays green without
receipt inputs. Numeric ladder acceptance is not in `ctest` alone — it runs through
`tools/dn3m4_receipt.py --dir <dir>` (see [tools/README.md](tools/README.md)).

**Discipline.**

- Tests, renders and parity comparisons all use the GPU. Run one, wait for it to finish,
  then start the next. Two concurrent jobs take several times longer and interleave their
  logs.
- The test fixtures create the device with validation on. A validation message is a
  defect: it is fixed before other work continues.
- A change is done when the build is free of warnings, the test suites of the changed
  repositories pass, and a representative headless render produces no validation
  message. A release additionally requires `verify-full`, the parity comparison over
  the manifest scenes and the validation run over both renderers' complete galleries;
  see [PLAN.md](PLAN.md), section 8.
- Defects are fixed in the code that owns them. A tolerance is never loosened to make a
  test pass.
- New tests that need a Vulkan device derive from `VulkanFixture` or `RtFixture` in
  `tests/fixtures/VulkanTestFixture.hpp`.

## Building

**Requirements.** Windows or Linux, the Vulkan SDK 1.4 (it provides the headers, SDL3,
VMA, volk and the Slang compiler `slangc`; NRD's SPIR-V build uses its `dxc`), CMake 3.28
or newer, Ninja, clang-cl with the MSVC or Visual Studio build tools (on Linux: GCC), vcpkg (it builds tomlplusplus and
OpenImageIO), and Python 3 for the analysis tools. The `VULKAN_SDK` environment variable
must point at the SDK.

### Windows

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release `
      -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl `
      -DCMAKE_TOOLCHAIN_FILE="<vcpkg-root>/scripts/buildsystems/vcpkg.cmake"
cmake --build build
ctest --test-dir build --output-on-failure
```

The preset `win` in `CMakePresets.json` sets the same values (Ninja, Release, clang-cl)
and takes the toolchain from `VCPKG_ROOT`:

```text
cmake --preset win
cmake --build --preset win
ctest --preset win
```

The preset `win-shared` is `win` with a Ninja job pool: at most 8 compile jobs (`clang-cl`
and `slangc`) and 2 link jobs, the family's CPU headroom cap
([`HARMONIA_CPU_THREADS`](#environment-variables)), for a machine other people or agents
build on. It configures the same `build` tree, so nothing is built twice:

```text
cmake --preset win-shared
cmake --build --preset win-shared
```

The pools stay in the cache of the tree; `cmake --preset win -U CMAKE_JOB_POOLS
-U CMAKE_JOB_POOL_COMPILE` returns the tree to Ninja's default parallelism. The same preset
exists in the other four repositories of the family.

### Linux

The Vulkan SDK for Linux does not contain SDL3; the distribution package is linked
into the SDK directory. Ubuntu 26.04 is the tested distribution.

```bash
# Download the SDK from https://sdk.lunarg.com/sdk/download/latest/linux/vulkan_sdk.tar.xz
# and set VULKAN_SDK to <extract>/<version>/x86_64 (the directory with include, lib, bin).
sudo apt-get install -y libsdl3-dev
# The build expects these two entries inside the SDK directory:
ln -s /usr/include/SDL3 "$VULKAN_SDK/include/SDL3"
ln -s /usr/lib/x86_64-linux-gnu/libSDL3.so "$VULKAN_SDK/lib/libSDL3.so"

cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ \
      -DCMAKE_TOOLCHAIN_FILE="$VCPKG_INSTALLATION_ROOT/scripts/buildsystems/vcpkg.cmake"
cmake --build build
ctest --test-dir build --output-on-failure
```

On CI the vcpkg root is `VCPKG_INSTALLATION_ROOT`; locally it is the vcpkg
installation directory.

### Dependencies and working copies

Aether and slang-math are fetched with CMake `FetchContent` at the release tags pinned
in `CMakeLists.txt`. To build against working copies instead, configure with
`-DFETCHCONTENT_SOURCE_DIR_AETHER=<path>` and
`-DFETCHCONTENT_SOURCE_DIR_SLANG_MATH=<path>`. The renderers read their assets from
their own fetched copy of Aether, so editing an asset in a working tree has no effect
until the renderer is configured this way too.

NRD v4.18.0 is fetched as an immutable archive at commit
`8f12a22fc90e6a3c7f5da4c9c3103633c842963a`; MathLib is locked to
`f8a21ea27028f34864f725f65b260a9384d75acb`, and NRD's ShaderMake dependency is locked to
`3f01623a76b092ac127d2debd79a672f55d77665`. The native build is static, SPIR-V-only and excludes
NRI, DXBC/DXIL and quad intrinsics. Its custom license and dependency notices are listed in
`THIRD-PARTY-NOTICES.md`; NRD is not relicensed under Harmonia's MIT license.

The first configure builds OpenImageIO from source, which takes several minutes; later
configures use the vcpkg binary cache.

### Build targets and options

| Target or option | Effect |
|------------------|--------|
| `verify` | Build, then run all tests |
| `verify-full` | `verify`, the clang-format check, clang-tidy and cppcheck |
| `format`, `format-check` | Apply or check the formatting of all first-party sources |
| `HARMONIA_SANITIZER=address`, `undefined` or `thread` | Build with a sanitizer (Clang or GCC only) |
| `HARMONIA_COVERAGE=ON` | Build with coverage instrumentation; see [tools/README.md](tools/README.md) |

Compilers run with warnings as errors: `/W4 /WX /permissive- /fp:strict` with clang-cl
and `-Wall -Wextra -Werror -Wpedantic` with Clang or GCC. Floating point on the host is
deterministic (`/fp:strict`, `-ffp-contract=off -fno-fast-math`).

### Static analysis and lint

- `python tools/check_tidy.py` runs clang-tidy over the build's compile database. The
  configuration is `.clang-tidy`.
- `python tools/check_dead.py --repo . --family ..` finds unused files.
- `python tools/check_arch.py --repo . --doc ARCHITECTURE.md` checks the layering.
- The continuous integration workflow (`.github/workflows/build.yml`) runs a lint job
  and a build job. The lint job checks the formatting with clang-format 22.1.3 (a
  different version formats differently and fails), runs cppcheck over the sources
  (an `error` severity fails), ruff and bandit over `tools/`, the vcpkg advisory gate
  (`tools/check_vcpkg_advisories.py`), the architecture and documentation gates
  (`tools/check_arch.py`, `tools/check_docs_refs.py --strict`), the Mermaid gate
  (`tools/mermaid/check_mermaid.mjs`), and actionlint and yamllint
  over the workflow file. Run the same commands locally before pushing a change that
  affects them:

```text
ruff check tools/ --output-format=concise
bandit -r tools/ -q --skip B101,B314,B404,B405,B603,B607
clang-format --dry-run --Werror --style=file <source files>
python tools/check_vcpkg_advisories.py
python tools/check_arch.py --repo . --doc ARCHITECTURE.md
python tools/check_docs_refs.py . --strict
```

The Mermaid gate needs the pinned install of `tools/mermaid` (`npm ci` there); its
command is in [tools/README.md](tools/README.md#check_mermaidmjs).

### Continuous integration

The workflow runs for pushes to `main`, for pull requests that target `main` and on
manual request. It builds on `windows-latest` and `ubuntu-26.04` with the sibling
checkouts as dependency overrides. The build is a build only: the test suites need a
GPU and run locally.

### Troubleshooting

The test discovery of every suite runs each freshly linked test executable once and has
`DISCOVERY_TIMEOUT 60` in `tests/CMakeLists.txt`: the 5 s default of CMake failed on a
loaded machine (a cold DLL load or a virus scan on the first start of the executable).
When a build still fails in the test-discovery step, run `cmake --build build` again.
Every suite also carries an explicit `TIMEOUT 3600` in the same file, a scheduling bound far
above its workloads (the slowest tests measure about 10 s), not a test oracle.

## Consuming Harmonia

Hyperion and Theia fetch Harmonia with CMake `FetchContent` and link the
`harmonia::harmonia` target. It is an alias of the application layer and brings every
lower layer with it. A target that needs only a lower layer can link its alias
instead: `harmonia::vocab`, `harmonia::utils`, `harmonia::core`, `harmonia::low_level`,
`harmonia::rt`, `harmonia::scene`, `harmonia::scene_rt` or `harmonia::passes`.

An application derives from `harmonia::app::App` and implements these hooks:

| Hook | Called |
|------|--------|
| `renderer()` | Every frame; returns the `IRenderer` that records into the HDR image |
| `sceneBuilder()` | During every scene load; returns the `ISceneBuilder` that receives meshes, materials, textures and instances |
| `onInitialize()` | Once after the host is set up; creates pipelines and passes |
| `onSceneLoaded(sceneConfig)` | After the geometry was streamed into the scene builder; builds renderer-side scene state |
| `onSceneUnload()` | Before a scene is reloaded; after the device is idle |
| `offscreenFrameCount()` | By the capture; the number of frames accumulated per output image (default: `--offscreen-frames`) |
| `sceneFrameCompletion()` | Every frame when the renderer needs continuations; defaults to the renderer's adapter |
| `onBeforeSceneStages(cmd)` | After `renderer().record()`; may split the frame onto an asynchronous compute queue |
| `onSceneFrameReady(cmd)` | After the producer work is complete and before the scene stages; records renderer-owned post passes |
| `onUpdate(dt)` | Every interactive frame |
| `onEvent(event)` | For window input; return true when the event was consumed |
| `onResized(extent)` | After a resize was handled |

The renderer implements `harmonia::app::IRenderer`: `record()` writes a scene-referred
linear image into the HDR target, `onResize()` recreates its resources, and the optional
`gNormalView()`, `gDepthView()` and `motionVectorView()` expose guide buffers to the
shared denoiser. Harmonia's own `GreenScreenRenderer` is the smallest example.

`App` is the window host of a `RenderSession` (`src/harmonia/app/RenderSession.hpp`), the
frame orchestration without a window. The nine render-related hooks above - all but
`onUpdate()`, `onEvent()` and `onResized()` - are the `ISessionClient` interface
(`src/harmonia/app/ISessionClient.hpp`) through which the session the host drives calls the
renderer; `AppConfig` extends the session's `Config` with the window's settings. A host
without a window implements `ISessionClient` itself, creates a session with
`RenderSession::create(Desc, Config, client)` and a `Desc::window` of `nullptr` - no SDL call
anywhere on that path - and drives it: `initializeRenderer()`, `loadScene()`, then
`captureOffscreen()` or `renderSceneReferred()` frame by frame with `saveExr()` for a
read-back, and `shutdown()` at the end. The client's resources are released after the device
rested and before the session ends. `tests/integration/test_render_session_headless.cpp`
is the worked example: the same client writes the same capture through the window host and
through the window-less session.

Shader binaries are found through the `HARMONIA_SHADER_DIR` compile definition; the
variable `HARMONIA_SHADER_SOURCE_DIR` holds the path of the shared Slang sources for the
consumer's include path.

## Conventions

- **Shared or renderer-specific.** Code that both renderers use in the same form lives
  here. Code that differs between them stays in the renderer.
- **No hacks.** A defect is fixed in the code that owns it. A failure is never covered
  by a looser tolerance, a special case, a clamp or scene-specific behavior.
- **Parameter driven.** Behavior is selected through parameters: feature and ownership
  bits, light and material parameters, configuration structures, the `HARMONIA_*`
  environment variables and the command-line flags. A fix extends these surfaces
  instead of hard-coding a path, and every parameter is documented where it lives.
- **Vulkan.** The latest stable Vulkan, with core features and KHR or EXT extensions
  only. No vendor extension (`VK_NV_*`, `VK_AMD_*`, `VK_INTEL_*`): the library must run
  on any vendor. A newer API replaces the older one; the old path is deleted, not kept
  as a fallback. A required feature that is missing stops at device selection. An
  optional capability may only be enabled when its absence gives the same image.
- **Logging.** `Logger` prefixes each line with an application tag. An application sets
  it once at start-up with `Logger::setTag` (Hyperion: `HYPERION`, Theia: `THEIA`);
  without it the tag is `HARMONIA`. A line has the form `[TAG][LEVEL] message`, with
  the levels `INFO`, `WARNING` and `ERROR`. Tags are uppercase to match the level.
- **Color.** The working color space is scene-referred linear (for example
  `lin_rec2020_scene`). Assets are converted into it when they are loaded.
- **Shaders.** Matrices are multiplied on the left of column vectors (`mul(M, v)`), which
  is why every shader is compiled with `-matrix-layout-row-major`. A new entry shader is
  added to `HARMONIA_ENTRY_SHADERS`; every `*.slang` in the shader root and in the extra
  include directories is already a dependency of every entry (`compile_slang_shaders` globs
  them), so a change to a shared module recompiles every entry. `COMPILE_SLANG_EXTRA_DEPENDS`
  is only for files outside those directories.
- **Layers.** Each directory under `src/harmonia/` is a module with its own namespace
  (`harmonia::core`, `harmonia::scene`, ...). An include points only to a lower layer
  along a declared dependency; headers open the namespace of their module. Nothing in
  Harmonia includes a renderer. The ray-tracing modules stay separable: `scene` does not
  depend on `rt`, so a rasterizer can use a scene without ray tracing.
- **Commits.** Commit in each repository separately. Push, and create release tags, only
  when asked for.

## Where to read more

| Document | Content |
|----------|---------|
| [AGENTS.md](AGENTS.md) | Short orientation for coding tools |
| [ARCHITECTURE.md](ARCHITECTURE.md) | The architecture of the whole engine, top-down: system architecture, software architecture and Harmonia's detailed design, each with a static and a dynamic view (Mermaid v13, grid layout); then Harmonia's layer contract and how it is checked |
| [PLAN.md](PLAN.md) | Outstanding work, the common roadmap of the family, measured baselines, governance, release history |
| [tools/README.md](tools/README.md) | Reference of every tool |
| [RELEASE_NOTES.md](RELEASE_NOTES.md) | Notes of the latest releases |
| [papers/README.md](papers/README.md) | Papers and specifications behind the implemented techniques |
| [tests/assets/sms/README.md](tests/assets/sms/README.md) | The SMS test scenes |

This README is the reference of Harmonia's own part. The file format of scenes, materials and
presets is documented in [Aether](https://github.com/McNopper/Aether/blob/main/README.md); the
renderers are documented in [Hyperion](https://github.com/McNopper/Hyperion/blob/main/README.md)
and [Theia](https://github.com/McNopper/Theia/blob/main/README.md), and the header-only math
library in [slang-math](https://github.com/McNopper/slang-math/blob/main/README.md). The detailed design of
each of them is in its `ARCHITECTURE.md`; how all five compose is in
[ARCHITECTURE.md](ARCHITECTURE.md#how-to-read-this-document).

## Dependencies

| Library | Purpose |
|---------|---------|
| [Aether](https://github.com/McNopper/Aether) | Scene, material and preset file formats (TOML, OBJ) and the CPU-side asset loaders; GPU-independent data |
| [slang-math](https://github.com/McNopper/slang-math) | Vector, quaternion and matrix types and math functions; header-only |
| [Vulkan SDK](https://vulkan.lunarg.com/) | Vulkan 1.4 headers and loader, Slang compiler (`slangc`), DXC (`dxc`) for NRD's SPIR-V, SDL3, volk, VMA |
| [NRD](https://github.com/NVIDIA-RTX/NRD/tree/8f12a22fc90e6a3c7f5da4c9c3103633c842963a) | Native ReLAX host planning plus isolated synchronous Vulkan execution, physical-guide packing and scene-linear composition at the pinned v4.18.0 commit; no NRI or production renderer backend |
| vcpkg | [tomlplusplus](https://github.com/marzer/tomlplusplus) for TOML files; [OpenImageIO](https://openimageio.readthedocs.io/) for PNG, JPEG and EXR input and output (with EXR chromaticities) |
| [Google Test](https://github.com/google/googletest) | The test framework; taken from vcpkg when installed, otherwise fetched |
| [Slang](https://shader-slang.com/) | The shader language of the shared modules (compiled to SPIR-V) |
The `version` in `vcpkg.json` is the manifest's own version, not the project version; it is not kept in
step with `project(... VERSION)`.


## References

The specifications, standards, and papers the shared `bsdf_shared.slang`, `path_integrator.slang`,
color management, and tone mapping stages are based on:

### Material model — OpenPBR Surface

| Resource | Relevance |
|----------|-----------|
| [OpenPBR Surface Specification v1.1.2](https://github.com/AcademySoftwareFoundation/OpenPBR/blob/v1.1.2/index.html) and [official reference graph](https://github.com/AcademySoftwareFoundation/OpenPBR/blob/v1.1.2/reference/open_pbr_surface.mtlx) | Normative layer stack, parameter names, and closure algebra — the acceptance contract for `bsdf_shared.slang` |
| [MaterialX](https://github.com/AcademySoftwareFoundation/MaterialX) | Independent implementation techniques and shader-generation checks; its graph copy is not the official OpenPBR reference. `mx_*` names are used without aliasing |
| [Adobe `openpbr-bsdf` @ `c91aad1d1ce1693e803f039d7c92c2965c4eb013`](https://github.com/adobe/openpbr-bsdf/tree/c91aad1d1ce1693e803f039d7c92c2965c4eb013) | Independent OpenPBR-1.1.1 production implementation used for implementation comparisons and explicitly named differential diagnostics, not normative acceptance |

### Surface BSDF closures

| Resource | Relevance |
|----------|-----------|
| [Walter, Marschner, Li & Torrance — "Microfacet Models for Refraction through Rough Surfaces" (EGSR 2007)](https://www.cs.cornell.edu/~srm/publications/EGSR07-btdf.pdf) | GGX (Trowbridge-Reitz) NDF and Smith G; foundation of the specular/coat/transmission microfacet lobes |
| [Heitz — "Understanding the Masking-Shadowing Function in Microfacet-Based BRDFs" (JCGT 2014)](https://jcgt.org/published/0003/02/03/) | Height-correlated Smith G2 masking-shadowing used in the GGX lobes |
| [Heitz — "Sampling the GGX Distribution of Visible Normals" (JCGT 2018)](https://jcgt.org/published/0007/04/01/) | Unbounded VNDF importance sampling for solid rough refraction (`sampleGGX_VNDF_Unbounded` / `ggxVndfPdfUnbounded`, matching Cycles) |
| [Eto & Tokuyoshi — "Bounded VNDF Sampling for Smith–GGX Reflections" (SIGGRAPH Asia 2023)](https://doi.org/10.1145/3610543.3626163) | Bounded visible-normal sampling used for the GGX reflection lobes (specular/coat); `GGX_VNDF_PDF` gates the exact bounded cap support; not used for solid refraction |
| [Kulla & Conty — "Revisiting Physically Based Shading at Imageworks" (SIGGRAPH 2017)](https://blog.selfshadow.com/publications/s2017-shading-course/imageworks/s2017_pbs_imageworks_slides.pdf) | Multiple-scattering energy compensation and directional-albedo layering |
| [Turquin — "Practical Multiple Scattering Compensation for Microfacet Models" (2019)](https://blog.selfshadow.com/publications/turquin/ms_comp_final.pdf) | GGX multiple-scattering (Turquin/Kulla-Conty) compensation term |
| [Lucas, Ribardière, Pacanowski — "A Reflectance Model for Anisotropic Micrograin BSDF" (SIGGRAPH Asia 2024)](https://doi.org/10.1145/3658224) | Anisotropic micrograin normal distribution used by the OpenPBR flake lobe |
| [Gulbrandsen — "Artist Friendly Metallic Fresnel" (JCGT 2014)](https://jcgt.org/published/0003/04/03/) | Recovering complex IOR `(n,k)` from `base_color` + `specular_color` for the F82 / thin-film conductor phase |
| [Belcour & Barla — "A Practical Extension to Microfacet Theory for the Modeling of Varying Iridescence" (SIGGRAPH 2017)](https://belcour.github.io/blog/research/publication/2017/05/01/brdf-thin-film.html) | Airy-summation thin-film iridescence (`mx_fresnel_airy`) |
| [Zeltner, Burley & Chiang — "Practical Multiple-Scattering Sheen Using Linearly Transformed Cosines" (SIGGRAPH 2022)](https://tizianzeltner.com/projects/Zeltner2022Practical/) | Analytic LTC fuzz/sheen and its directional-albedo layer darkening |
| [Heitz, Dupuy, Hill & Neubelt — "Real-Time Polygonal-Light Shading with Linearly Transformed Cosines" (SIGGRAPH 2016)](https://eheitzresearch.wordpress.com/415-2/) | Linearly Transformed Cosines foundation for the sheen closure |

### Volumetric & spectral transport

| Resource | Relevance |
|----------|-----------|
| [Henyey & Greenstein — "Diffuse Radiation in the Galaxy" (1941)](https://articles.adsabs.harvard.edu/pdf/1941ApJ....93...70H) | Henyey-Greenstein phase function for the subsurface / transmission random walk |
| [Wilkie, Nawaz, Droske, Weidlich & Hanika — "Hero Wavelength Spectral Sampling" (EGSR 2014)](https://cgg.mff.cuni.cz/publications/hero-wavelength-spectral-sampling/) | Hero-wavelength spectral-MIS estimator used for chromatic (per-channel) subsurface / transmission media |
| [Novák, Georgiev, Hanika & Jarosz — "Monte Carlo Methods for Volumetric Light Transport Simulation" (Eurographics STAR 2018)](https://cs.dartmouth.edu/~wjarosz/publications/novak18monte.html) | Free-flight distance sampling, collision estimators, and transmittance for the medium walk |

### Light transport

| Resource | Relevance |
|----------|-----------|
| [Physically Based Rendering: From Theory To Implementation, 4th ed.](https://www.pbrt.org/) (Pharr, Jakob, Humphreys) | Path-integrator estimator, BSDF sampling, MIS, area-light NEE, environment importance sampling |
| [Veach — "Robust Monte Carlo Methods for Light Transport Simulation" (1997)](http://graphics.stanford.edu/papers/veach_thesis/) | Multiple Importance Sampling (balance heuristic) used in `path_integrator.slang` |
| [Hanika — "Hacking the Shadow Terminator" (Ray Tracing Gems II, Ch. 4, 2021)](https://jo.dreggn.org/2021_terminator.pdf) | Position-lift terminator fix — evaluated; not adopted (a lift needs a per-object offset to avoid over-lifting flat surfaces); per-lobe bump/terminator handling runs inside shared `shaders/bsdf.slang` (`evalBSDF`/`sampleBSDF`) |
| Conty Estevez, Lecocq & Stein — "A Microfacet-Based Shadowing Function to Solve the Bump Terminator Problem" + Blender Cycles fd544 kernel/closure/bsdf.h (`bump_shadowing_term`), kernel/closure/bsdf_util.h (`ensure_valid_specular_reflection`) | Per-closure `M_c` (GGX `G` softening + `<0` wedge for diffuse class; `<0` wedge for microfacet) and microfacet normal lift toward `Ng`, applied symmetrically inside `evalBSDF`/`sampleBSDF` (unbiased effective BSDF, MIS-consistent, parameterized by unperturbed `meshNormal` and `geoNormal`); ported in `shaders/bsdf_shared.slang`, supersedes the former outer Chiang 2019 scalar |

### Sampling

| Resource | Relevance |
|----------|-----------|
| [Zeltner, Georgiev & Jakob — "Specular Manifold Sampling for Rendering High-Frequency Caustics and Glints" (SIGGRAPH 2020)](https://doi.org/10.1145/3386569.3392408) | Specular manifold sampling: the Newton solve and the reciprocal-probability estimator in `shaders/sms.slang` and `shaders/sms_geometry.slang` |
| [Hong et al. — "Sample Space Partitioning and Spatiotemporal Resampling for Specular Manifold Sampling" (SIGGRAPH Asia 2025)](https://doi.org/10.1145/3757377.3763927) | Trust regions, conditional weights and priors in `shaders/sms_partition.slang` and `shaders/sms_prior.slang` |
| [Burley — "Practical Hash-Based Owen Scrambling" (JCGT 2020)](https://jcgt.org/published/0009/04/01/) | The Owen-scrambled Sobol' sampler in `shaders/rng.slang` |

### Denoising

| Resource | Relevance |
|----------|-----------|
| [Schied et al. — "Spatiotemporal Variance-Guided Filtering" (HPG 2017)](https://doi.org/10.1145/3105762.3105770) | À-trous wavelet edge-stopping filter + temporal accumulation (shared `denoiser.slang`) |
| [Denisova, Manetti, Bocchi & Iadanza — "Converging Algorithm-Agnostic Denoising for Monte Carlo Rendering" (I3D 2024)](https://doi.org/10.1145/3675384) | The converging blend in the denoiser pass |

### Color science & display standards

| Resource | Relevance |
|----------|-----------|
| [ITU-R BT.2020](https://www.itu.int/rec/R-REC-BT.2020/) | Linear Rec.2020 primaries — default scene-referred working color space |
| [ITU-R BT.709](https://www.itu.int/rec/R-REC-BT.709/) | Linear Rec.709 primaries — alternative working color space |
| [ITU-R BT.2100](https://www.itu.int/rec/R-REC-BT.2100/) | PQ/ST2084 (and HLG) transfer functions for HDR10 / HDR display output |
| [IEC 61966-2-1 (sRGB)](https://www.color.org/srgb.xalter) | sRGB EOTF for SDR display output |
| [OpenColorIO](https://opencolorio.org/) | Color-space transform and ACES RRT/ODT nomenclature |
| [AgX by Troy Sobotka](https://github.com/sobotka/AgX) | AgX tone mapping matrices and sigmoid (MIT) |
| [Reinhard, Stark, Shirley & Ferwerda — "Photographic Tone Reproduction for Digital Images" (SIGGRAPH 2002)](https://www.cs.utah.edu/docs/techreports/2002/pdf/UUCS-02-001.pdf) | Reinhard luminance tone mapping operator |
| [Hable — "Filmic Tonemapping" / Uncharted 2 (GDC 2010)](http://filmicworlds.com/blog/filmic-tonemapping-operators/) | Hable / Uncharted-2 filmic tone mapping curve |
