# Architecture

This document describes the engine of the rendering family top-down: the **system architecture**
(five repositories and the world around them), the **software architecture** (their layers and
the contracts between them) and the **detailed design** of Harmonia. Each level has a static view
(what exists and how the parts depend on each other) and a dynamic view (how the parts interact
over time). The last sections hold Harmonia's machine-checked module contract, the design rules
and the gates that keep the architecture as written.

Harmonia is the shared Vulkan library of the family; the other four repositories carry the
detailed design of their own part in their `ARCHITECTURE.md`: [Aether][aether-arch] (file
formats), [Theia][theia-arch] (real-time renderer), [Hyperion][hyperion-arch] (offline path
tracer) and [slang-math][slang-arch] (math library). This document never repeats those parts; it
shows how they compose.

The diagrams are written for **Mermaid v13**, one diagram type per kind of view: `architecture`
for the system context, `block` for layer stacks (the generated contract diagrams use it too),
`classDiagram` for inheritance and interface structures, `flowchart` for passes, data and
decisions, `sequenceDiagram` for interactions over time and `stateDiagram` for lifecycles. Every
graph diagram uses the grid layout (`layout: grid` with explicit rows and columns), so a node
always sits in the cell its row and column name; sequence diagrams need no layout because a
lifeline table is already a grid. The `-beta` keywords (`block-beta`, `architecture-beta`) stay
until GitHub renders v13 natively, because the bare keywords are v13-only. Arrows: a dependency
diagram points from the provider to the consumer, like the family diagram in every README; a
flowchart of passes or data follows the frame or the data; time flows down a sequence diagram and
along the transitions of a state diagram; a class diagram follows UML. Each hand-written diagram
in the family was parsed and rendered with Mermaid 13.0.0 before it was committed.

[aether-arch]: https://github.com/McNopper/Aether/blob/main/ARCHITECTURE.md
[theia-arch]: https://github.com/McNopper/Theia/blob/main/ARCHITECTURE.md
[hyperion-arch]: https://github.com/McNopper/Hyperion/blob/main/ARCHITECTURE.md
[slang-arch]: https://github.com/McNopper/slang-math/blob/main/ARCHITECTURE.md

## How to read this document

| Level | Static view | Dynamic view |
|-------|-------------|--------------|
| [System architecture](#system-architecture) | [The five repositories and the outside world](#the-five-repositories-and-the-outside-world), [what lives where](#what-lives-where), [build-time composition](#build-time-composition), [runtime composition](#runtime-composition) | [Development and release pipeline](#development-and-release-pipeline) |
| [Software architecture](#software-architecture) | [The layer stack of the engine](#the-layer-stack-of-the-engine), [the host and its renderers](#the-host-and-its-renderers), [the two major interfaces](#the-two-major-interfaces), [from asset to pixel](#from-asset-to-pixel) | [Start-up](#start-up), [a frame in the window](#a-frame-in-the-window), [offscreen capture](#offscreen-capture), [window lifecycle](#window-lifecycle) |
| [Detailed design](#detailed-design) (Harmonia) | [Module stack](#static-view-of-the-module-stack), [interfaces](#static-view-of-the-interfaces), [GPU resources](#static-view-of-the-gpu-resources), [shader modules](#static-view-of-the-shader-modules) | [Scene build](#dynamic-view-of-the-scene-build), [logical frame completion](#dynamic-view-of-the-logical-frame-completion), [memory and GPU time](#dynamic-view-of-memory-and-gpu-time) |
| Rules and gates | [Design rules](#design-rules), [architecture gates](#architecture-gates-in-the-five-repositories), [the machine contract](#the-machine-contract) | [Changing the contract](#changing-the-contract) |

## System architecture

### Static view

#### The five repositories and the outside world

The engine is five repositories. Each depends only on the repositories below it in the dependency
chain slang-math → Aether → Harmonia → Theia and Hyperion; the two renderers never depend on each
other. Two executables leave the system: `theia.exe` and `hyperion.exe`. Everything else is a
library. An arrow points from a repository or a tool to the one that consumes it; the runtime
platform has no arrow because everything submits to the driver and the GPU.

```mermaid
---
config:
  layout: grid
  grid:
    placements:
      authoring:
        row: 1
        column: 1
      format:
        row: 1
        column: 2
      shared:
        row: 1
        column: 3
      renderers:
        row: 1
        column: 4
      platform:
        row: 1
        column: 5
---
architecture-beta
  group authoring[people and tooling]
  service author(cloud)[Author<br/>Blender, USD, glTF, MaterialX] in authoring
  service tools(server)[Aether authoring tools<br/>export, convert, bake, validate] in authoring
  group format[format and math]
  service assets(database)[Assets in the Aether format<br/>scene, material, mesh, texture, preset] in format
  service aether(database)[Aether<br/>file formats, loaders, CPU evaluation] in format
  service slangmath(database)[slang-math<br/>header-only math] in format
  group shared[shared library]
  service harmonia(server)[Harmonia<br/>shared Vulkan library] in shared
  group renderers[renderers]
  service theia(server)[theia.exe<br/>real-time renderer] in renderers
  service hyperion(server)[hyperion.exe<br/>offline path tracer, the reference] in renderers
  group platform[runtime platform]
  service gpu(disk)[Vulkan 1.4 driver and GPU<br/>validation layer on by default] in platform

  author:B --> T:tools
  tools:R --> L:assets
  assets:B --> T:aether
  slangmath:T --> B:aether
  aether:R --> L:harmonia
  harmonia:R --> L:theia
  harmonia:B --> T:hyperion
```

Three kinds of neighbors surround the repositories:

- **People and tooling.** An author produces assets with DCC tools and the authoring tools of
  Aether (`blender_to_aether`, `usd_to_aether`, `gltf_to_aether`, `mtlx_to_aether`,
  `Aether/tools/omm_bake.py`); `aether-validate` checks a scene file before it is rendered. A
  developer builds, tests and compares with the command line, CMake and ctest.
- **External libraries.** Slang (shader compiler), volk, SDL3, VMA, OpenImageIO, NRD, toml++,
  meshoptimizer and GoogleTest. They come from the Vulkan SDK and from vcpkg in manifest mode;
  NRD and its MathLib are fetched by Harmonia's `CMakeLists.txt`.
- **The runtime platform.** A Vulkan 1.4 driver with a hardware-ray-tracing GPU. The validation
  layer is on by default; it fails when it is missing. Windows (clang-cl) and Linux (g++) are
  the supported platforms.

#### What lives where

| Concern | Repository | Boundary |
|---------|------------|----------|
| Vector, matrix and quaternion types for host code, named like the Slang types | slang-math | Header-only, standard library only; includes nothing of the family |
| The scene description model (`aether::types`), its first reader (the Aether text format for scenes, materials, cameras and presets; OBJ and opacity-micromap loaders) and the CPU evaluation of animation, skinning and morph targets | Aether | GPU-agnostic data only; includes no renderer and no Vulkan; a second format is a second reader of the same model |
| Window, device, frame loop, capture, scene upload, shared shaders and passes, tone mapping and presentation, comparison tools | Harmonia | Only code both renderers use identically; includes neither `theia/` nor `hyperion/` |
| Real-time renderer: GPU-driven mesh-shader rasterizer and hardware-ray-traced global illumination; meshlet scene | Theia | Includes no `hyperion/` |
| Offline path tracer and reference renderer; index-buffer scene, photon and manifold-sampling batches | Hyperion | Includes no `theia/` |

The rule behind the table: code that both renderers need in the same form moves down into
Harmonia, a file-format question moves down into Aether, and a host-side math question moves down
into slang-math. Nothing moves up.

#### Build-time composition

Every repository is a CMake project (C++23; slang-math's library contract is C++20) built with
Ninja, clang-cl on Windows and g++ on Linux, with warnings as errors. A downstream repository
fetches its upstream repositories with `FetchContent` at a release tag, so a checkout builds
without its siblings. Configuring with `FETCHCONTENT_SOURCE_DIR_AETHER`,
`FETCHCONTENT_SOURCE_DIR_HARMONIA` or `FETCHCONTENT_SOURCE_DIR_SLANG_MATH` points the fetch at a
local checkout instead.

| Repository | Fetches | Third-party | Library targets | Executable |
|------------|---------|-------------|-----------------|------------|
| slang-math | nothing | nothing | `slang-math` (interface, alias `slang-math::slang-math`) | none |
| Aether | slang-math at `v1.0.0-pre-alpha` | toml++ | `aether` (alias `aether::aether`) | `aether-validate` |
| Harmonia | Aether at `v1.3.0-pre-alpha`, slang-math at `v1.0.0-pre-alpha` | OpenImageIO, NRD, Vulkan SDK (volk, SDL3, Slang) | `harmonia_vocab`, `harmonia_utils`, `harmonia_core`, `harmonia_low_level`, `harmonia_rt`, `harmonia_scene_reader`, `harmonia_scene`, `harmonia_scene_rt`, `harmonia_passes`, `harmonia_app` | none |
| Hyperion | Aether and Harmonia at `v1.3.0-pre-alpha`, GoogleTest at `v1.15.2` | as Harmonia | `hyperion_vocab`, `hyperion_scene`, `hyperion_renderer`, `hyperion_demo` | `hyperion` |
| Theia | as Hyperion | as Harmonia, plus meshoptimizer | `theia_scene`, `theia_camera`, `theia_renderer_core`, `theia_depth`, `theia_cull`, `theia_renderer`, `theia_gi`, `theia_postfx`, `theia_demo` | `theia` |

The Harmonia targets are exposed as `harmonia::vocab`, `harmonia::utils`, `harmonia::core`,
`harmonia::low_level`, `harmonia::rt`, `harmonia::scene_reader`, `harmonia::scene`, `harmonia::scene_rt`,
`harmonia::passes` and `harmonia::harmonia` (the application layer, also
`harmonia::app_layer`); linking `harmonia::harmonia` brings every lower layer. In every
repository the CMake targets mirror the module contract, so a symbol used across an undeclared
dependency also fails to link. The renderers compile their entry shaders with Harmonia's
`compile_slang_shaders()` rule against the shared Slang sources
(`HARMONIA_SHADER_SOURCE_DIR`); a change to a shared module recompiles every entry.

The release order follows the same direction: slang-math, Aether, Harmonia, then Hyperion and
Theia. Each downstream repository raises the `GIT_TAG` pins of its upstream repositories in its
own release commit.

#### Runtime composition

A running renderer is one process: `theia.exe` or `hyperion.exe`. The executable is `main.cpp`
plus the `demo` library, the renderer libraries and Harmonia. At run time the process owns:

- one SDL window (hidden when `--output` selects a capture); a headless host that drives a
  `RenderSession` without a window owns none and makes no SDL call;
- one Vulkan 1.4 instance and device with the validation layers, one VMA allocator, one timeline
  semaphore and two frame slots - the session's, the same for a window host and a headless one;
- the assets, found through the assets directory that CMake baked in from the fetched copy of
  Aether (`AETHER_ASSETS_DIR` becomes `THEIA_ASSETS_DIR` or `HYPERION_ASSETS_DIR`);
- the shader binaries, found through `HARMONIA_SHADER_DIR` and `THEIA_SHADER_DIR` or
  `HYPERION_SHADER_DIR`, never through the working directory;
- the pipeline binary cache in `pipeline-cache` next to the executable.

One GPU job runs at a time. Tests are registered with `RUN_SERIAL`, an offscreen capture lowers
its own CPU priority, and the courteous GPU profile lowers the queue priority. Two GPU jobs
overlap on purpose nowhere in the family.

### Dynamic view

#### Development and release pipeline

A change travels the same road in every repository. The gates are the same scripts; only the
parity comparison is specific to a change that can alter the image.

```mermaid
---
config:
  layout: grid
---
flowchart TB
  classDef change fill:#fff8e1,stroke:#f9a825,stroke-width:1px,color:#5d4037
  classDef gate fill:#e8eaf6,stroke:#3f51b5,stroke-width:1px,color:#1a237e
  classDef proof fill:#e6f4ea,stroke:#2e7d32,stroke-width:1px,color:#1b5e20
  classDef rel fill:#fce4ec,stroke:#c2185b,stroke-width:2px,color:#880e4f
  classDef hdr fill:none,stroke:none,color:#616161,font-weight:bold

  HG["source gates"]@{ row: 1, column: 1 }
  HSG["static gate"]@{ row: 1, column: 2 }
  HDG["documentation gate"]@{ row: 1, column: 3 }

  EDIT["A change<br/>code, shader, asset or documentation"]@{ row: 2, column: 2 }
  LINT["clang-format, cppcheck,<br/>ruff, bandit, actionlint, yamllint"]@{ row: 3, column: 1 }
  ARCH["tools/check_arch.py<br/>arch block = include graph"]@{ row: 3, column: 2 }
  DOCS["check_docs_refs.py --strict<br/>links and backticked paths resolve"]@{ row: 3, column: 3 }
  BUILD["Build, warnings are errors"]@{ row: 4, column: 2 }
  TEST["ctest, validation layers on<br/>one GPU job at a time"]@{ row: 5, column: 2 }
  RENDER["Representative render<br/>no validation message"]@{ row: 6, column: 2 }
  PARITY["When the image can change:<br/>Hyperion EXR vs Theia EXR over the manifest"]@{ row: 6, column: 3 }
  COMMIT["Commit in the repository that owns the change<br/>push only when asked"]@{ row: 7, column: 2 }
  RELEASE["Release in dependency order<br/>slang-math, Aether, Harmonia, Hyperion and Theia<br/>pin bump, tag, green CI, prerelease"]@{ row: 8, column: 2 }

  EDIT --> LINT
  EDIT --> ARCH
  EDIT --> DOCS
  LINT --> BUILD
  ARCH --> BUILD
  DOCS --> BUILD
  BUILD --> TEST
  TEST --> RENDER
  RENDER --> PARITY
  RENDER --> COMMIT
  PARITY --> COMMIT
  COMMIT --> RELEASE

  class EDIT change
  class LINT,ARCH,DOCS,BUILD,TEST gate
  class RENDER,PARITY proof
  class RELEASE rel
  class HG,HSG,HDG hdr
```

The parity comparison is scene-referred EXR against EXR, never PNG: a Hyperion reference at 256
samples per pixel and 256 Theia frames over the 15 scenes of
`tools/validation_manifest.toml`, within the limits of [README: Parity
methodology](README.md#parity-methodology). The limits are never loosened to pass.

## Software architecture

### Static view

#### The layer stack of the engine

Read from top to bottom, an include may only point downward. The columns are the repositories,
the rows the layers of the engine; the block diagram is the same representation the generated
contract diagrams below use. The declared dependencies are in the module table and the
dependency diagram under [Static view of the module stack](#static-view-of-the-module-stack).

```mermaid
block-beta
    columns 5
    hSM["slang-math"]:1
    hA["Aether"]:1
    hH["Harmonia"]:1
    hT["Theia"]:1
    hHy["Hyperion"]:1
    space:3
    TDEMO["theia/demo"]:1
    HDEMO["hyperion/demo"]:1
    space:2
    APP["harmonia/app (host)"]:1
    space:2
    space:2
    PASSES["harmonia passes"]:1
    TREN["theia renderer layer"]:1
    HREN["hyperion/renderer"]:1
    space:2
    SCENE_RT["harmonia/scene_rt"]:1
    TSCENE["theia/scene"]:1
    HSCENE["hyperion/scene"]:1
    space:2
    SCENE["harmonia/scene"]:1
    space:2
    space:2
    SCENE_READER["harmonia/scene_reader"]:1
    space:2
    space:2
    RT["harmonia/rt"]:1
    space:2
    space:2
    VKI["harmonia/vulkan_init"]:1
    space:2
    space:1
    AFMT["aether/format"]:1
    CORE["harmonia/core, utils"]:1
    space:2
    space:1
    ATYP["aether/types"]:1
    VOC["harmonia (vocabulary)"]:1
    space:2
    SM["slang-math"]:1
    space:4
```

Three facts explain the shape:

- Harmonia's `scene` layer has no ray-tracing code; `scene_rt` joins a scene to the
  acceleration structures of `rt`. A rasterizer can consume a scene without ray-tracing code.
- Each renderer owns its GPU scene layout. Theia builds meshlets and per-instance buffers for
  mesh shaders, Hyperion builds index buffers for a ray-tracing pipeline. Both subclass Harmonia's
  `SceneBase` and let `scene_rt` build the acceleration structures.
- The three `passes` modules of Harmonia (`renderer`, `pipeline`, `presentation`) are siblings:
  the contract declares no dependency between them.

#### The host and its renderers

Harmonia's frame orchestration lives in `harmonia::app::RenderSession`, and it needs no
window: the context, the command pool, the descriptors, the pipeline-binary cache, the HDR and
denoised images, the frame slots, the scene load with its guards, the scene stages, the
completion drain, the capture with its export and the one animation clock are the session's.
`harmonia::app::App` is the window host: it owns the SDL window, the swapchain, the display
tone mapper, the overlay and the present path, creates a session with its window and drives it
through the session's public API. A renderer plugs in three times: with an `Application` that
is an `App` subclass and implements `IRenderer` and `IFrameCompletion`, with a `Scene` that
subclasses `SceneBase` and is returned by the `sceneBuilder()` hook, and - through the hooks of
`App`, which are the `ISessionClient` interface - as the client of the session. A host without
a window implements `ISessionClient` itself and drives the session directly. The diagram is a
UML class diagram: the solid arrow points to the base class, the dashed arrow realizes an
interface, and `*` marks a pure virtual member.

```mermaid
---
config:
  layout: grid
  grid:
    placements:
      TApp:
        row: 1
        column: 1
      App:
        row: 1
        column: 2
      HApp:
        row: 1
        column: 3
      Session:
        row: 2
        column: 2
      ISessionClient:
        row: 3
        column: 2
      IRenderer:
        row: 2
        column: 1
      ISceneBuilder:
        row: 2
        column: 3
      IFrameCompletion:
        row: 3
        column: 1
      SceneBase:
        row: 3
        column: 3
      TScene:
        row: 4
        column: 1
      HScene:
        row: 4
        column: 3
---
classDiagram
  direction TB
  class App["harmonia::app::App"] {
    +renderer() +sceneBuilder()
    +onInitialize() +onSceneLoaded()
    +onBeforeSceneStages() +onSceneFrameReady()
    +offscreenFrameCount() +onUpdate() +onEvent()
  }
  class Session["harmonia::app::RenderSession"] {
    +create(desc, config, client)
    +loadScene(path) +iblProbe()
    +renderSceneReferred()
    +captureOffscreen() +saveExr(path)
    +animationClock(fps) +frameSync()
  }
  class ISessionClient["ISessionClient"] {
    +renderer()* +sceneBuilder()*
    +onInitialize()* +onSceneLoaded()*
    +onBeforeSceneStages() +onSceneFrameReady()
    +offscreenFrameCount()*
  }
  class IRenderer["IRenderer"] {
    +record(cmd, target)*
    +onResize(extent)*
    +name()*
    +frameCompletion() +gNormalView()
    +gDepthView() +motionVectorView()
  }
  class IFrameCompletion["IFrameCompletion"] {
    +ready()*
    +recordContinuation(cmd)*
  }
  class ISceneBuilder["ISceneBuilder"] {
    +addMaterial()* +addTexture()*
    +addMesh()* +addInstance()*
    +addSphereMesh()* +addOpacityMicromap()*
    +addLight() +attachAnimation()
  }
  class SceneBase["harmonia::scene::SceneBase"] {
    +build(ctx, pool)
    +setAnimationTime(t)
    +refitDynamicBlases()
    +buildSceneBuffers()* +createTriangleMesh()*
    +finishBuild()*
  }
  class TApp["theia::Application"]
  class HApp["hyperion::Application"]
  class TScene["theia::Scene<br/>meshlets, GPU buffers, BLAS, TLAS"]
  class HScene["hyperion::Scene<br/>index buffers, BLAS, TLAS"]
  App <|-- TApp
  App <|-- HApp
  ISessionClient <|.. App
  App *-- Session : creates and drives
  Session o--> ISessionClient : client
  SceneBase <|-- TScene
  SceneBase <|-- HScene
  IRenderer <|.. TApp
  IFrameCompletion <|.. TApp
  IRenderer <|.. HApp
  IFrameCompletion <|.. HApp
  ISceneBuilder <|.. SceneBase
```

The division of work is fixed:

| The session does | The window host does | The renderer does |
|------------------|----------------------|-------------------|
| Context, command pool, descriptors, pipeline-binary cache, HDR and denoised image, frame slots and timeline | Window, swapchain, display tone mapper, overlay | Records one frame into the HDR image and leaves it in `VK_IMAGE_LAYOUT_GENERAL` |
| Submits, waits, drains the renderer's continuations, rotates the slots | Acquires, records the display stages, submits and presents the scene output | Decides how many submissions a frame needs (`IFrameCompletion`) |
| Scene load with its guards, working color space, tonemapper, IBL probe; scene stages after the frame is ready: accumulation, denoiser, lens glare | Display stages: the glare, tone map, overlay, present | Renderer-owned stages before them (`onSceneFrameReady`): Theia's motion vectors and TAA |
| Capture: EXR and PNG, sequences, budget guards; the one animation clock | Resize (swapchain first), input, the command line (`run()`) | Applies the clock (`setAnimationTime`, deformation, TLAS update) and rebuilds its resources on resize |
| Reports completion and error status; workgroup counts stay on the GPU | Startup and present telemetry (window age, present timing) | Its own GPU scene (`SceneBase` subclass) |

The hook tables are in [README: Consuming Harmonia](README.md#consuming-harmonia); the interfaces
themselves are listed under [Static view of the interfaces](#static-view-of-the-interfaces).

#### The two major interfaces

The engine is designed around two seams, so that a standard can replace one part without
touching the rest. Neither OpenUSD, glTF, Hydra nor ANARI is added today; the seams keep the
door open.

**Scene description interface (formats to engine).** The engine never consumes a file format; it
consumes a scene description: geometry (meshes, opacity micromaps), OpenPBR materials, instances
and transforms, lights, cameras, animation, skins and morph targets, and the evaluation that turns
a description and a time into the state of that instant. Today the description model is Aether's
`types` layer (`aether::SceneDesc`, `MaterialDesc`, `MeshData`, `OpacityMicromapData`,
`SkinPose`). The seam is real in the code: the module `harmonia/scene_reader` holds the two
ports, `ISceneReader` (scene text, material library, OBJ and opacity-micromap files, the skin and
morph bind-time validations: files to `aether::types`) and `ISceneEvaluation` (evaluation, skin
poses, morph weights, camera pose, dual quaternions: a description and a time to the state of that
instant), and `AetherSceneReader` is the first implementation - a 1:1 forwarding into Aether's
`format` layer (`SceneParser`, `ObjImporter`, `OmmImporter`, `MaterialLibrary`, `SceneAnimator`,
`Skinning`, `Morphing`) whose signatures mirror the Aether functions. `SceneLoader` and
`scene::MaterialLibrary` take an `ISceneReader` and `SceneBase` an `ISceneEvaluation`, each
defaulting to the process-wide Aether reader (`aetherSceneReader()`), so no caller names a format
library. Harmonia's import port stays `SceneLoader`: it walks a description and streams it through
`ISceneBuilder` into the renderer's `Scene`. The seam's rule is that files are read in one place
- the reader module - and how a renderer interprets what was read is the renderer's decision:
`SceneLoader` opens no format file itself, and the settings of `[render]` reach it as
`SceneDesc::renderStages` and `SceneDesc::postTonemapRenderer`, to interpret as it sees fit. OpenUSD or glTF would be another reader: a new module
implementing the two ports against the same model, never an edit of the importer; the engine side
(`ISceneBuilder`, `SceneBase`, the material model) does not change.

| Port | Header | Members (the Aether function each mirrors) |
|------|--------|---------------------------------------------|
| `ISceneReader` | `src/harmonia/scene_reader/ISceneReader.hpp` | pure: `readScene` (`SceneParser::parse`, three forms, including the assets-directory preset search), `readObj` (`ObjImporter::parse`), `readOpacityMicromap` (`OmmImporter::parse`), `readMaterialLibrary` (`MaterialLibrary::load` with `materials()`), `validateSkinVertexCounts`, `validateMorphVertexCounts` (the two bind-time validators) |
| `ISceneEvaluation` | `src/harmonia/scene_reader/ISceneEvaluation.hpp` | pure: `evaluate` (`SceneAnimator::evaluate`, both forms), `evaluateSkins`, `evaluateMorphWeights` (the reusable-output forms), `cameraPoseFromEvaluated`, `skinDualQuaternions` |
| `AetherSceneReader` | `src/harmonia/scene_reader/AetherSceneReader.hpp` | implements both ports over Aether's reader layer; `aetherSceneReader()` returns the process-wide instance |

```mermaid
---
config:
  layout: grid
  grid:
    placements:
      formats:
        row: 1
        column: 1
      sdi:
        row: 1
        column: 2
      engine:
        row: 1
        column: 3
---
architecture-beta
  group formats[formats and standards]
  service aether_text(database)[Aether text format<br/>today, the only reader] in formats
  service usd(cloud)[OpenUSD<br/>future, another reader] in formats
  service gltf(cloud)[glTF<br/>future, another reader] in formats
  group sdi[scene description interface]
  service reader(server)[Reader and CPU evaluation<br/>today: harmonia::scene_reader<br/>AetherSceneReader over SceneParser, SceneAnimator] in sdi
  service model(database)[Scene description model<br/>today: aether::types, OpenPBR materials] in sdi
  service loader(server)[Import port<br/>SceneLoader streams ISceneBuilder] in sdi
  group engine[engine]
  service scene(server)[Scene<br/>SceneBase, scene_rt: BLAS, TLAS] in engine

  aether_text:R --> L:reader
  usd:R --> L:model
  gltf:R --> L:model
  reader:R --> L:model
  model:R --> L:loader
  loader:R --> L:scene
```

The seam is held by a gate, `tools/check_seams.py`, in every repository: a renderer includes no
header of the description library, Harmonia includes Aether's reader layer in its reader module
only (`src/harmonia/scene_reader/`) and never in a header, and Aether's plain-data layer includes
nothing of its reader layer; the renderer contracts list `aether` as a forbidden dependency as
well. The three places the seam was open are all settled:

1. **Closed.** Both renderers called `aether::SceneAnimator::cameraPoseFromEvaluated`. Camera
   evaluation belongs to the engine now (`SceneBase::evaluatedCameraPose`), and the evaluated poses
   (`CameraPose`, `SkinPose`) are plain data of `aether::types`; a renderer includes no format library.
2. **Closed.** `SceneLoader` was bound to the Aether reader by name and by call. The importer and
   the reader are separated behind `ISceneReader` and `ISceneEvaluation` (`harmonia/scene_reader`),
   so a second reader is a new module and not an edit of the importer.
3. `ISceneBuilder` and `SceneBase` show Aether types in their signatures. That is acceptable only
   as long as `aether::types` is the agreed description model, which is the decision recorded
   here: Aether is the scene description library, and the Aether text format is its first reader.

**Render interface (hosts to engine).** Everything the engine can do must be reachable without a
window: create a device, build a scene from a description, render frames for a camera and a time,
read the result back. The orchestration is `harmonia::app::RenderSession`
(`src/harmonia/app/RenderSession.hpp`): created from a `Desc` whose `window` is nullable, it owns
the context, the command pool, the descriptors, the pipeline-binary cache, the HDR and denoised
images, the frame slots, the scene load with its guards, the scene stages, the completion drain,
the capture (`captureOffscreen()`, `saveExr()`) and the one animation clock, and takes the renderer
side through `ISessionClient` (`src/harmonia/app/ISessionClient.hpp`): the render-related hooks
`renderer()`, `sceneBuilder()`, `onInitialize()`, `onSceneLoaded()`, `onSceneUnload()`,
`offscreenFrameCount()`, `sceneFrameCompletion()`, `onBeforeSceneStages()` and
`onSceneFrameReady()`. Two hosts drive it today. `App` is the window host: it creates a session
with its window and is the session's client (its hooks implement `ISessionClient`, so Theia's and
Hyperion's `Application` classes are unchanged), attaches its swapchain and presents the scene
output through its own display tone mapper; the command-line capture runs through it with a
hidden window. A headless host implements `ISessionClient` itself and creates the session with no
window - no SDL call anywhere on the path - and drives `loadScene()`, then `captureOffscreen()`
or `renderSceneReferred()` frame by frame. That second shape is proven by
`tests/integration/test_render_session_headless.cpp`: the same client writes the same capture
through the window host and through the window-less session. A Hydra render delegate or an ANARI
device would be another such host: the delegate maps its prims to `ISceneBuilder` and its frames
to `IRenderer` behind an `ISessionClient`, the device does the same for ANARI objects. The rule
that keeps the seam: frame orchestration goes into the session, never into window code, and `App`
stays a thin host. The seam is held by `tools/check_seams.py`: `render-interface-window` here (no SDL header
outside the window host files and the context) and `render-interface-host` in each renderer
(in each renderer the host header is included by the application class only); `RenderSessionHeadless.*` proves that a
capture with no window is the window host's capture, pixel for pixel.

| Port | Header | Members |
|------|--------|---------|
| `RenderSession` | `src/harmonia/app/RenderSession.hpp` | lifecycle `create(Desc, Config, ISessionClient&)`, `initializeRenderer()`, `attachSwapchain()`, `resize()`, `shutdown()`; scene `loadScene()`, `iblProbe()`; frames `renderSceneReferred()`, `frameSync()`, `sceneOutputImage()`, the reset tokens, `animationClock()`, `sequenceSampleClock()`, `timeSampleOfFrame()`; capture `captureOffscreen()`, `saveExr()`; state `stopRun()`, `running()`, `failed()`, `context()`, `deviceContext()`, `commandPool()`, `descriptors()`, `hdrImage()`, `workingColorSpace()`, `tonemapper()`, `glarePass()` |
| `ISessionClient` | `src/harmonia/app/ISessionClient.hpp` | pure: `renderer`, `sceneBuilder`, `onInitialize`, `onSceneLoaded`, `offscreenFrameCount`. With a default: `onSceneUnload`, `sceneFrameCompletion`, `onBeforeSceneStages`, `onSceneFrameReady` - the window host `App` implements the interface with the hooks of its own name |

```mermaid
---
config:
  layout: grid
  grid:
    placements:
      hosts:
        row: 1
        column: 1
      ri:
        row: 1
        column: 2
      core:
        row: 1
        column: 3
      outputs:
        row: 1
        column: 4
---
architecture-beta
  group hosts[hosts]
  service app(server)[App with a window<br/>today: Theia, Hyperion<br/>the client of the session it drives] in hosts
  service cli(server)[Command-line capture<br/>today, through App with a hidden window] in hosts
  service headless(server)[Headless host<br/>today: the integration test<br/>no window, no SDL] in hosts
  service hydra(cloud)[Hydra render delegate<br/>future] in hosts
  service anari(cloud)[ANARI device<br/>future] in hosts
  group ri[render interface]
  service session(server)[Render session<br/>harmonia::app::RenderSession<br/>frame orchestration without a window] in ri
  service api(database)[The contracts<br/>ISessionClient, IRenderer<br/>IFrameCompletion, ISceneBuilder] in ri
  group core[engine core]
  service scene(server)[Scene<br/>SceneBase, scene_rt] in core
  service renderer(server)[Renderer<br/>Theia or Hyperion] in core
  service passes(server)[Passes and HDR image<br/>accumulation, denoiser, glare] in core
  group outputs[outputs]
  service window(server)[Window and swapchain] in outputs
  service files(disk)[EXR and PNG] in outputs

  app:R --> L:session
  cli:R --> L:app
  headless:R --> L:session
  hydra:R --> L:api
  anari:R --> L:api
  session:R --> L:api
  api:R --> L:renderer
  scene:R --> L:renderer
  renderer:R --> L:passes
  app:R --> L:window
  passes:B --> R:files
```

#### From asset to pixel

The data path crosses the repositories once in each direction: files enter through Aether,
leave through Harmonia's presentation.

```mermaid
---
config:
  layout: grid
---
flowchart TB
  classDef file fill:#fff8e1,stroke:#f9a825,stroke-width:1px,color:#5d4037
  classDef ae fill:#ede7f6,stroke:#5e35b1,stroke-width:1px,color:#311b92
  classDef ho fill:#e8eaf6,stroke:#3f51b5,stroke-width:1px,color:#1a237e
  classDef ren fill:#fce4ec,stroke:#c2185b,stroke-width:1px,color:#880e4f
  classDef out fill:#e6f4ea,stroke:#2e7d32,stroke-width:1px,color:#1b5e20
  classDef hdr fill:none,stroke:none,color:#616161,font-weight:bold

  H1["authored files"]@{ row: 1, column: 1 }
  H2["Aether (CPU)"]@{ row: 1, column: 2 }
  H3["Harmonia scene (host to GPU)"]@{ row: 1, column: 3 }
  H4["renderer (GPU)"]@{ row: 1, column: 4 }
  H5["Harmonia presentation"]@{ row: 1, column: 5 }

  TOML["*.scene.toml, *.materials.toml<br/>camera, render and tonemap presets"]@{ row: 2, column: 1 }
  MESH[".obj meshes<br/>.omm opacity micromaps"]@{ row: 3, column: 1 }
  PARSE["SceneParser, MaterialLibrary<br/>SceneDesc, MaterialDesc"]@{ row: 2, column: 2 }
  IMPORT["ObjImporter, OmmImporter<br/>MeshData, OpacityMicromapData"]@{ row: 3, column: 2 }
  LOADER["SceneLoader through ISceneBuilder<br/>textures (PNG, JPEG, DDS, EXR) via OpenImageIO and the DDS parser<br/>materials, meshes, lights, IBL probe"]@{ row: 3, column: 3 }
  EVAL["SceneAnimator, Skinning, Morphing<br/>evaluated every animation tick"]@{ row: 4, column: 2 }
  DEFORM["DeformPass, TLAS refit or rebuild<br/>one animation clock in RenderSession"]@{ row: 4, column: 3 }
  SCENE["Scene : SceneBase<br/>GPU buffers and images, BLAS per mesh, one TLAS"]@{ row: 4, column: 4 }
  FRAME["the renderer records one frame<br/>into the HDR image (RGBA32F)"]@{ row: 5, column: 4 }
  STAGES["accumulation, denoiser, glare, tone mapper"]@{ row: 5, column: 5 }
  SWAP["swapchain image (window)"]@{ row: 6, column: 5 }
  FILES["EXR and PNG (capture)"]@{ row: 7, column: 5 }

  TOML --> PARSE
  MESH --> IMPORT
  PARSE --> LOADER
  IMPORT --> LOADER
  PARSE --> EVAL
  EVAL --> DEFORM
  DEFORM --> SCENE
  LOADER --> SCENE
  SCENE --> FRAME
  FRAME --> STAGES
  STAGES --> SWAP
  STAGES --> FILES

  class TOML,MESH file
  class PARSE,IMPORT,EVAL ae
  class LOADER,DEFORM,STAGES ho
  class SCENE,FRAME ren
  class SWAP,FILES out
  class H1,H2,H3,H4,H5 hdr
```

Aether parses and evaluates on the CPU and never talks to the GPU: textures are paths, materials
are values recorded verbatim in the color space of their library, lights are validated. Harmonia
turns the descriptors into GPU state through the `ISceneBuilder` callbacks, and each renderer's
`Scene` lays the result out for its own pipeline. The format reference is
[Aether README, File format reference][aether-format]; the loading rules (path resolution, camera
placement, the `[haze]` section) are in [README: Scene loading](README.md#scene-loading).

[aether-format]: https://github.com/McNopper/Aether/blob/main/README.md#file-format-reference

### Dynamic view

#### Start-up

`main.cpp` of a renderer configures the window title, the demo size, the assets directory and the
default scene, then calls `run()`. The window host brings a `RenderSession` up - the session
creates the device - adds its swapchain and display tone mapper, loads the scene through the
session and hands the renderer its two chances to create resources: `onInitialize()` before the
scene exists and `onSceneLoaded()` after it was streamed into the scene builder. A headless host
does the same without the window: `RenderSession::create()` with no window, `initializeRenderer()`,
`loadScene()`.

```mermaid
sequenceDiagram
  autonumber
  participant main as main.cpp (renderer)
  participant App as harmonia::app::App
  participant Session as RenderSession
  participant Ctx as vulkan_init::Context
  participant R as IRenderer (Application)
  participant L as SceneLoader
  participant S as Scene : SceneBase

  main->>App: run(Config)
  App->>App: SDL_Init, create the window (hidden with --output)
  App->>Session: create(Desc with the window, Config, App as the client)
  Session->>Ctx: create(window)
  Ctx->>Ctx: instance 1.4, validation layer, surface
  Ctx->>Ctx: select the device, probe the capabilities
  Ctx->>Ctx: create device and queues, VMA allocator
  Session->>Session: pipeline binary cache, command pool, descriptors
  Session->>Session: HDR image, denoised image, frame slots and timeline
  App->>App: swapchain, attachSwapchain(image count), display tone mapper
  App->>R: onInitialize()
  App->>Session: loadScene(scene path)
  Session->>R: onSceneUnload()
  Session->>L: load(scene path)
  L->>L: Aether parsers: scene, materials, OBJ, OMM
  L->>S: addMaterial, addTexture, addMesh, addInstance, addLight
  Session->>R: onSceneLoaded(sceneConfig)
  R->>S: build()
  S->>S: buildSceneBuffers, one BLAS per mesh
  S->>S: finishBuild: the TLAS (scene_rt)
  R->>R: renderer-side scene state and passes
  Session->>Session: rebuild the scene stages and the glare
  App->>App: display tone mapper, display stages
  alt --output is set
    App->>Session: captureOffscreen()
  else
    App->>App: mainLoop()
  end
```

`onSceneUnload()` is called before every load, so the sequence is also the reload path. A scene
load ends with the session's `rebuildStagePipeline()`, which creates the scene stages for the new
scene's configuration: accumulation, the denoiser when it is enabled and the lens glare; the
window host then rebuilds its display stages over them.

#### A frame in the window

The interactive loop `mainLoop()` of the window host runs two submissions per frame on one
timeline: the render submission (the session's `renderSceneReferred()`: the renderer's frame, the
renderer's post passes and the scene stages) and the display submission (the host's
`presentFrame()`: acquire, display stages, present). Two frame slots let the host record frame
N+1 while frame N is still on the GPU.

```mermaid
sequenceDiagram
  autonumber
  participant App as App (mainLoop, presentFrame)
  participant Session as RenderSession
  participant R as IRenderer
  participant FC as IFrameCompletion
  participant Q as GPU queues
  participant P as scene and display stages

  App->>App: poll events (onEvent), handle a resize
  App->>App: refresh the memory budget, onUpdate(dt)
  App->>Session: renderSceneReferred()
  Session->>Session: wait for the previous use of this frame slot (2 slots)
  Session->>R: record(renderCmd, target): the HDR image
  Session->>R: onBeforeSceneStages(renderCmd): may split onto async compute
  opt a completion adapter exists
    Session->>Q: submit the producer batch, wait on a local timeline
    loop until the adapter reports ready
      Session->>FC: ready()
      Session->>FC: recordContinuation(cmd): one bounded batch
      Session->>Q: submit, wait
    end
  end
  Session->>R: onSceneFrameReady(stagesCmd): renderer post passes
  Session->>P: record the scene stages (accumulation, denoiser)
  Session->>Q: submit, signal the frame timeline
  Session->>Session: mark the slot complete, rotate
  Session-->>App: the timeline value of the frame
  opt every --frames-per-flip rendered frames
    App->>P: presentFrame(): acquire a swapchain image
    App->>P: display stages (glare, tone map, overlay)
    App->>Q: submitDisplay: waits for the timeline and the image
    App->>Q: present, handle a resize
  end
```

The order inside a frame is fixed: renderer, renderer post passes, scene stages, glare, tone map.
`onBeforeSceneStages()` lets Theia submit its global-illumination pass to the asynchronous compute
queue and overlap it with the next frame's raster work; a frame that runs manifold sampling uses
the single-queue path because its work spans several batches. The order of the renderer's own
passes is the renderer's detailed design ([Theia][theia-arch], [Hyperion][hyperion-arch]).

#### Offscreen capture

With `--output` the window stays hidden and `RenderSession::captureOffscreen()` (called by
`App::run()`) replaces the loop; a headless host calls the same method without a window. The
session renders `offscreenFrameCount()` accumulation frames (the client decides what that means:
Hyperion maps `--spp` onto frames, Theia uses `--offscreen-frames`), then writes the files and
the host exits. A sequence capture repeats the batch per output frame.

```mermaid
sequenceDiagram
  autonumber
  participant main as main.cpp
  participant App as App (run)
  participant Session as RenderSession (captureOffscreen)
  participant R as IRenderer
  participant Q as GPU queues
  participant F as files (ImageCapture)

  main->>App: run(Config) with --output
  App->>Session: initializeRenderer(), loadScene()
  App->>Session: captureOffscreen()
  Session->>Session: validate the capture flags, frameCount = offscreenFrameCount()
  Session->>Session: memory budget advisory, guard before the capture
  loop frameIndex below frameCount
    Session->>R: record(cmd), completions drained, onSceneFrameReady(cmd)
    Session->>Q: submit the scene stages, signal the timeline
    Session->>Q: wait for the timeline (the frame is complete)
    Session->>Session: memory guard, then the throttle sleep of the profile
  end
  Session->>Session: tone map the HDR image to a capture image
  Session->>F: saveExr: the raw scene-referred estimator image
  Session->>F: optional denoised EXR, AOV EXR, PNG
  opt --sequence-frames
    Session->>Session: reset the accumulation, advance the animation clock
  end
  Session-->>App: exit code 0, or 1 after a failed frame or an exceeded budget
  App->>App: shutdown
  App-->>main: the exit code
```

The two-tier output contract holds in every path: the EXR is the raw estimator image and never
passes through the denoiser or the lens glare; the PNG is the tone-mapped display image, with the
glare and, only with `--denoise-capture`, the denoiser. A partial image is never exported. The
flags are in [README: Command-line flags](README.md#command-line-flags).

#### Window lifecycle

A resize recreates the swapchain-dependent resources in a fixed order; a minimized window
suspends rendering without destroying anything; a failure brings the device to rest before
anything is destroyed.

```mermaid
---
config:
  layout: grid
  grid:
    placements:
      Running:
        row: 2
        column: 2
      Suspended:
        row: 2
        column: 3
      Recreating:
        row: 3
        column: 3
      Quiescent:
        row: 4
        column: 2
      Down:
        row: 5
        column: 2
---
stateDiagram-v2
  direction TB
  [*] --> Running: start-up complete
  Running --> Suspended: extent 0 x 0, frames are skipped
  Suspended --> Running: window restored
  Running --> Recreating: resize event
  Recreating --> Running: swapchain, images, stages and renderer resources rebuilt
  Running --> Quiescent: quit, or a failed frame
  Recreating --> Quiescent: a failed rebuild
  Quiescent --> Down: resources destroyed in reverse order
  state "shutdown complete, exit code 0 or 1" as Down
```

The rebuild order of `handleResize()`: recreate the swapchain, wait for the device, reset the
frame slots, attach the swapchain's images to the session's frame synchronization, recreate the
HDR and denoised images (`RenderSession::resizeImages()`), the tone mapper, rebuild the stage
pipeline and let the renderer recreate its resources (`onResize()`,
`RenderSession::rebuildForExtent()`), rebuild the display stages over the new glare, and only
then call `onResized()`. Pipelines are created lazily by the driver, so a black window at
start-up and after a resize is normal while they are built.

## Detailed design

This level is Harmonia's own design. The generated diagrams below are the module contract as
`tools/check_arch.py` measures it (the layer stack, the layers' modules and the nested modules
of the vocabulary); they are compared with the contract on every run and never edited by hand.

<!-- check_arch: diagram BEGIN -->
### the layers

```mermaid
block-beta
    columns 12
    host["host"]:10
    space:2
    passes["passes"]:12
    scene_rt["scene_rt"]:5
    space:7
    scene["scene"]:5
    space:7
    scene_reader["scene_reader"]
    space:11
    rt["rt"]:3
    space:9
    low_level["low_level"]:3
    space:9
    core["core"]:3
    space:9
    utils["utils"]:2
    space:10
    vocabulary["vocabulary"]
    space:11
```

### layer vocabulary - the modules

```mermaid
block-beta
    columns 1
    harmonia["harmonia"]
```

### harmonia - the nested modules

```mermaid
block-beta
    columns 19
    harmonia_app["harmonia/app"]:10
    space:9
    harmonia_renderer["harmonia/renderer"]:6
    harmonia_scene_rt["harmonia/scene_rt"]:5
    space:8
    harmonia_pipeline["harmonia/pipeline"]:4
    harmonia_presentation["harmonia/presentation"]:4
    harmonia_rt["harmonia/rt"]:3
    harmonia_scene["harmonia/scene"]:5
    harmonia_vulkan_init["harmonia/vulkan_init"]:3
    harmonia_core["harmonia/core"]:3
    space:16
    harmonia_scene_reader["harmonia/scene_reader"]
    harmonia_utils["harmonia/utils"]:2
    space:16
```
<!-- check_arch: diagram END -->

### Static view of the module stack

The layers from bottom to top. The last column lists the dependencies the contract declares for
each module.

| Layer | Module | Role | Depends on |
|-------|--------|------|------------|
| `vocabulary` | `harmonia` | The shared device state and GPU types (`DeviceContext.hpp`, `GpuTypes.hpp`) | nothing |
| `utils` | `harmonia/utils` | Color spaces, tone mapping, math helpers, RNG | vocabulary |
| `core` | `harmonia/core` | Buffers, images, command pools, barriers, shader modules, descriptor-buffer writer, logger, pipeline binary cache, DDS block-compressed parser | vocabulary, `utils` |
| `low_level` | `harmonia/vulkan_init` | Instance, validation layer, device selection and creation, capability probes | vocabulary, `core` |
| `rt` | `harmonia/rt` | Acceleration structures, TLAS builder, opacity micromaps: the separable ray-tracing capability | vocabulary, `core` |
| `scene_reader` | `harmonia/scene_reader` | The reader port of the scene description interface: `ISceneReader` (files to `aether::types`) and `ISceneEvaluation` (a description and a time to the state of that instant), with `AetherSceneReader` as the implementation over Aether's reader layer | none in the include graph (`harmonia::vocab` supplies the include root and the compile options) |
| `scene` | `harmonia/scene` | Scene loader, materials, textures, meshes, lights, IBL probe, deformation pass | vocabulary, `utils`, `core`, `scene_reader` |
| `scene_rt` | `harmonia/scene_rt` | Ties a scene to ray tracing: triangle meshes with their BLAS, analytic spheres, TLAS build and refit, emissive triangles | `scene`, `rt`, vocabulary, `core` |
| `passes` | `harmonia/renderer` | Camera, camera assembly, shared descriptors, RT pipeline helper | vocabulary, `utils`, `core`, `vulkan_init`, `scene` |
| `passes` | `harmonia/pipeline` | Render-pass interface, accumulation, denoiser and SMS passes | vocabulary, `utils`, `core` |
| `passes` | `harmonia/presentation` | Swapchain, tone mapper, image capture | vocabulary, `utils`, `core` |
| `host` | `harmonia/app` | The window host `App` (window, swapchain, display stages, present path, the command line) and the headless `RenderSession` it drives (context, frame slots, scene load, scene stages, capture, the animation clock), with their contracts `ISessionClient`, `IRenderer` and `IFrameCompletion` | vocabulary, `utils`, `core`, `vulkan_init`, `rt`, `scene`, `renderer`, `pipeline`, `presentation` |

`scene` does not depend on `rt`. Only `scene_rt` joins the two, so a rasterizer can consume a
scene without any ray-tracing code (the rasterizer-base constraint). The three modules of the
`passes` layer are siblings: the contract declares no dependency between them, and an include
between them is a violation. In the build they form one static library, `harmonia_passes`.

The diagram shows the declared dependencies among the upper modules. The edges to `rt` and
`vulkan_init` (from `app` and `renderer`) and every edge to `core`, `utils` and the vocabulary are
in the table.

```mermaid
---
config:
  layout: grid
---
flowchart TB
  classDef host fill:#e8eaf6,stroke:#3f51b5,stroke-width:2px,color:#1a237e
  classDef passes fill:#e0f2f1,stroke:#00897b,stroke-width:1px,color:#004d40
  classDef scene fill:#ede7f6,stroke:#5e35b1,stroke-width:1px,color:#311b92
  classDef low fill:#fafafa,stroke:#616161,stroke-width:1px,color:#212121

  APP["app (host layer)"]@{ row: 1, column: 3 }
  RENDERER["renderer"]@{ row: 2, column: 3 }
  PIPELINE["pipeline"]@{ row: 2, column: 4 }
  PRESENTATION["presentation"]@{ row: 2, column: 5 }
  SCENE_RT["scene_rt"]@{ row: 3, column: 4 }
  SCENE["scene"]@{ row: 4, column: 2 }
  SCENE_READER["scene_reader"]@{ row: 5, column: 2 }
  RT["rt"]@{ row: 4, column: 4 }

  APP --> RENDERER
  APP --> PIPELINE
  APP --> PRESENTATION
  APP --> SCENE
  RENDERER --> SCENE
  SCENE --> SCENE_READER
  SCENE_RT --> SCENE
  SCENE_RT --> RT

  class APP host
  class RENDERER,PIPELINE,PRESENTATION passes
  class SCENE_RT,SCENE,SCENE_READER scene
  class RT low
```

### Static view of the interfaces

Six headers define the seam between a host and the engine and between the host and a
renderer. Everything else in `harmonia::` is a service a host or a renderer may use.

| Interface | Header | Members |
|-----------|--------|---------|
| `RenderSession` | `src/harmonia/app/RenderSession.hpp` | the frame orchestration without a window ([the two major interfaces](#the-two-major-interfaces)); `Desc` (what the host knows: the window or none, the extent, validation, the GPU priorities, the cache directory, the output color space, a progress callback) and `Config` (the render-related settings, the base of `AppConfig`) |
| `ISessionClient` | `src/harmonia/app/ISessionClient.hpp` | pure: `renderer`, `sceneBuilder`, `onInitialize`, `onSceneLoaded`, `offscreenFrameCount`. With a default: `onSceneUnload`, `sceneFrameCompletion`, `onBeforeSceneStages`, `onSceneFrameReady` |
| `IRenderer` | `src/harmonia/app/IRenderer.hpp` | pure: `record`, `onResize`, `name`. Optional: `frameCompletion`, `outputStageMask`, `outputAccessMask`, `gNormalView`, `gDepthView`, `motionVectorView`, `aovBuckets`, `captureDiagnosticError`, `reportCaptureFailure`, `completeCaptureRendererStages`, `endCaptureFrameDiagnostics`, `waitCaptureFrameDiagnostics` |
| `IFrameCompletion` | `src/harmonia/app/IFrameCompletion.hpp` | `ready`, `recordContinuation`; drained by the session's `drainFrameWork()` |
| `ISceneBuilder` | `src/harmonia/scene/ISceneBuilder.hpp` | pure: `addMaterial`, `addTexture`, `addMesh`, `addSphereMesh`, `addOpacityMicromap`, `addInstance`. With a default: `addLight`, `attachAnimation`, `markMeshDynamic`, `bindSkinMesh`, `bindMorphMesh` |
| `SceneBase` | `src/harmonia/scene/SceneBase.hpp` | implements the bookkeeping of `ISceneBuilder`; `build()` orchestrates `buildSceneBuffers()`, one BLAS per mesh and `finishBuild()`; `setAnimationTime`, `refitDynamicBlases`, `addLight` |

The twelve `App` hooks a renderer overrides are listed in
[README: Consuming Harmonia](README.md#consuming-harmonia); the nine render-related ones are the
`ISessionClient` the session the window host drives calls through. Two facts decide most designs:

- **Guide buffers.** The optional views of `IRenderer` (`gNormalView`, `gDepthView`,
  `motionVectorView`) feed the shared denoiser. A renderer without them gets no denoiser input.
- **Completion.** A renderer without `frameCompletion()` keeps the one-submission schedule. With
  it, the session enters the loop of [Dynamic view of the logical frame completion](#dynamic-view-of-the-logical-frame-completion).

### Static view of the GPU resources

Who creates a resource, who may destroy it, and when.

| Resource | Created and owned by | Lifetime |
|----------|----------------------|----------|
| Instance, device, queues, VMA allocator | `vulkan_init::Context`, owned by `RenderSession` (device state in `DeviceContext`) | the session |
| Window | `App` (SDL3) | the process; a headless host has none |
| Surface | the session's `vulkan_init::Context`, created on the window the host passes | the session |
| Swapchain and its images | `presentation::Swapchain`, owned by `App` | recreated on resize |
| HDR image (`RGBA32F`, scene-referred) and denoised image | `RenderSession` | recreated on resize |
| Frame slots: two command buffers per slot, one timeline semaphore, one binary semaphore per swapchain image | `FrameSync` (`src/harmonia/app/FrameSync.hpp`), owned by `RenderSession`; the window host attaches its swapchain's images (`attachSwapchain()`) | the session; reset on resize |
| Command pool | `RenderSession` (`core::CommandPool`); the renderers record into its buffers | the session |
| Pipeline binary cache | `core::PipelineBinaryCache` in `RenderSession`, on by default | the session; entries outlive it on disk |
| Textures and the IBL probe | `harmonia::scene` (`Texture`, `IblProbe`) through `SceneLoader` | the loaded scene |
| Geometry and BLAS per unique mesh, opacity micromaps | `scene_rt::TriangleMesh`, `rt::MicromapBuilder`; created through the scene builder | the loaded scene; N instances share one BLAS |
| TLAS, emissive-triangle inventory and CDF | the renderer's `Scene` through `scene_rt::TlasBuilder`, `EmissiveBuilder` | the loaded scene; refit or rebuild per animation tick |
| Renderer buffers and pipelines | the renderer (`ForwardRenderer` in Theia, `PathTracer` in Hyperion) | the loaded scene and the extent |
| Accumulation history | `pipeline::AccumulationPass`: the only owner of the frame history | the extent and the reset token |

Two policies cut across the table. Static host copies of the geometry are released after the
build when a renderer does not need them: `TriangleMesh::releaseStaticHostData()` is called by
Theia's `Scene::finishBuild()` by default, while Hyperion keeps the arrays because its photon
containment test reads them. And every wait or frame failure calls `waitDeviceQuiescent()` before
anything is destroyed.

### Static view of the shader modules

The shared Slang sources live in `shaders/`; each renderer adds its entry shaders and imports
these modules. The family compiles with `-matrix-layout-row-major`, the layout of slang-math.

| Group | Modules |
|-------|---------|
| Types and math | `gpu_types`, `common`, `math`, `rng` |
| BSDF | `bsdf_shared` (OpenPBR primitives), `bsdf` (eval, pdf, sample, pass weights), `surface` (texture maps, anisotropy frame), `medium_state`, `medium_walk` |
| Estimator | `path_integrator`, `aov_types`, `haze`, `env`, `env_sample`, `photon_types`, `photon_source`, `photon_map` |
| Specular manifold sampling | `sms`, `sms_types`, `sms_geometry`, `sms_solver`, `sms_transport`, `sms_partition`, `sms_prior`, `sms_path`, `sms_work`, `sms_queue`, `sms_compute`, `sms_volume_compute` |
| Host pass entries | `accumulation`, `denoiser`, `tonemap`, `aces`, `glare`, `deform` |
| Denoiser integration | `nrd_contract`, `nrd_pack`, `nrd_compose` |

A new entry shader is listed in `HARMONIA_ENTRY_SHADERS`; a shared module is recompiled into
every entry by the compile rule. What each module computes is in
[README: Shared shaders](README.md#shared-shaders) and
[README: Material model](README.md#material-model--openpbr-surface-v112).

### Dynamic view of the scene build

A scene is built in three phases, each owned by a different module:

1. **Streaming.** `SceneLoader::load()` parses the files through the reader port (Aether's
   parsers behind it) and calls the
   `ISceneBuilder` callbacks of the renderer's `Scene`: materials, textures, meshes, micromaps,
   instances, lights, animation, skins and morphs. `addMesh()` creates the geometry object
   (`createTriangleMesh()`) and uploads it; instances are bookkeeping until the build.
2. **Build.** The renderer's `onSceneLoaded()` calls `SceneBase::build()`: `buildSceneBuffers()`
   (the renderer-specific layout), one BLAS per unique mesh through the mesh's own build, then
   `finishBuild()`, where `scene_rt` builds the TLAS and the `Scene` stores it.
3. **Per tick.** The one animation clock in `RenderSession` drives `setAnimationTime()`: the deformation
   pass writes the skinned or morphed vertices, `refitDynamicBlases()` refits the BLAS of
   dynamic meshes, and the TLAS is refit or rebuilt (`scene_rt::updateTlas`).

A reload runs `onSceneUnload()` first and repeats the three phases. The loader never contains
ray-tracing code; the acceleration structures are created device-side only.

### Dynamic view of the logical frame completion

Some renderer work cannot finish in one GPU submission; specular manifold sampling, for example,
runs trials whose count is not known in advance. For such work the renderer exposes
`IFrameCompletion` from the `app` layer. After the session has submitted and waited for the
initial producer work, it asks the adapter whether the frame is ready. While it is not, the
session records and submits one bounded continuation at a time. Everything that depends on the
frame (the renderer's post passes, accumulation, the denoiser, the sample and frame counters and
the capture export) starts only when the adapter reports that the frame is ready; an error aborts
the frame.

```mermaid
---
config:
  layout: grid
  grid:
    placements:
      Recorded:
        row: 2
        column: 2
      Submitted:
        row: 3
        column: 2
      Checking:
        row: 4
        column: 2
      Continuing:
        row: 3
        column: 4
      Stages:
        row: 5
        column: 2
      Complete:
        row: 6
        column: 2
      Failed:
        row: 5
        column: 4
      Aborted:
        row: 6
        column: 4
---
stateDiagram-v2
  direction TB
  [*] --> Recorded
  Recorded --> Submitted: the session submits the producer work
  Submitted --> Checking: wait on the timeline
  Checking --> Continuing: adapter not ready
  Continuing --> Submitted: recordContinuation(), one bounded batch
  Checking --> Stages: adapter ready
  Stages --> Complete: scene stages, counters, capture export
  Checking --> Failed: error code
  Failed --> Aborted: device brought to rest first
  state "frame complete" as Complete
  state "frame aborted" as Aborted
```

The session reads back only status and error codes. Ray and workgroup counts stay on the GPU. A
renderer without an adapter keeps the one-submission schedule. The completion contract adds no
module: `app` already uses `core::CommandPool`. The shared renderer layout obtains the required
push-constant size from `vulkan_init`, whose low-level owner is declared in the contract.

### Dynamic view of memory and GPU time

A capture is the only path that allocates for a long time without presenting, so the guards sit there by
default (`HARMONIA_BUDGET_GUARD_SCOPE=capture`); the scope `always` adds the same guard and the
memory-pressure warning to the scene load and to the window. The budget comes from `VK_EXT_memory_budget` through VMA's budget mode; the throttle
lowers the process's share of the GPU instead of changing what it renders.

```mermaid
---
config:
  layout: grid
---
flowchart TB
  classDef guard fill:#fff8e1,stroke:#f9a825,stroke-width:1px,color:#5d4037
  classDef act fill:#e8eaf6,stroke:#3f51b5,stroke-width:1px,color:#1a237e
  classDef stop fill:#fce4ec,stroke:#c2185b,stroke-width:2px,color:#880e4f
  classDef ok fill:#e6f4ea,stroke:#2e7d32,stroke-width:1px,color:#1b5e20
  classDef hdr fill:none,stroke:none,color:#616161,font-weight:bold

  H1["the frame loop"]@{ row: 1, column: 1 }
  H2["memory guards and throttle"]@{ row: 1, column: 2 }
  H3["outcome"]@{ row: 1, column: 3 }

  START["RenderSession::captureOffscreen()<br/>frameCount = offscreenFrameCount()"]@{ row: 2, column: 1 }
  ADV["budget advisory<br/>above 80 percent of a heap budget<br/>or under 1.5 GiB headroom"]@{ row: 2, column: 2 }
  GUARD1["guardExceeded(before capture)<br/>HARMONIA_FAIL_OVER_BUDGET<br/>HARMONIA_MAX_DEVICE_MEMORY_MIB"]@{ row: 3, column: 2 }
  REPORT["memory report<br/>HARMONIA_MEMORY_REPORT=1"]@{ row: 4, column: 2 }
  FRAME["one accumulation frame<br/>record, drain, scene stages, submit, wait"]@{ row: 5, column: 1 }
  GUARD2["guardExceeded(during capture)<br/>at the start of every frame"]@{ row: 5, column: 2 }
  STOP["over budget or a failed frame:<br/>quiesce the device, exit 1,<br/>no partial image"]@{ row: 5, column: 3 }
  SLEEP["throttle sleep after the frame<br/>duty cycle of the courteous profile"]@{ row: 6, column: 1 }
  MORE["more frames?"]@{ row: 6, column: 2 }
  SAVE["save EXR and PNG<br/>exit 0"]@{ row: 7, column: 2 }

  START --> ADV
  ADV --> GUARD1
  GUARD1 -->|within budget| REPORT
  GUARD1 -->|over budget| STOP
  REPORT --> GUARD2
  GUARD2 -->|within budget| FRAME
  GUARD2 -->|over budget| STOP
  FRAME --> SLEEP
  SLEEP --> MORE
  MORE -->|yes| GUARD2
  MORE -->|no| SAVE

  class START,FRAME,MORE,SAVE act
  class ADV,GUARD1,GUARD2,SLEEP guard
  class STOP stop
  class REPORT ok
  class H1,H2,H3 hdr
```

| Knob | Default | Effect |
|------|---------|--------|
| `HARMONIA_GPU_THROTTLE_PROFILE` | `full` (alias `server`) | `courteous` (alias `desktop`) lowers the GPU queue priority to low, the WDDM GPU process class to below normal, and sleeps after each completed accumulation frame |
| `HARMONIA_THROTTLE_DUTY_PCT`, `HARMONIA_THROTTLE_MAX_SLEEP_MS` | 80 percent, 100 ms | The duty cycle of the courteous profile (1 to 100; 100 means no sleep); the idle sleep after a frame never exceeds the cap |
| `HARMONIA_GPU_LOW_PRIORITY` | unset | `1` lowers the queue priority even in the full profile; `0` disables the queue-priority part |
| `HARMONIA_FAIL_OVER_BUDGET`, `HARMONIA_MAX_DEVICE_MEMORY_MIB` | off | The guard refuses further submissions when the device-local usage exceeds the OS budget or the cap |
| `HARMONIA_MEMORY_PRIORITY` | off | Opts in `VK_EXT_memory_priority` with neutral priorities; off means no OS eviction-priority tags on VMA allocations |
| `HARMONIA_MEMORY_REPORT` | off | Logs physical heap usage against VMA pool blocks right before a capture |

The sleeps happen only after the frame's timeline completion, so they make no sampling or
dispatch decision and the images stay byte-identical. The interactive window yields between frames and is paced by the present mode; a suspended (minimized)
window sleeps 16 ms per iteration instead of spinning. The complete variable reference, with
the defaults as the code reads them, is in [README: Environment variables](README.md#environment-variables).

## Design rules

The rules that shape the architecture; the full list with its consequences is in
[AGENTS.md](AGENTS.md) and [README: Conventions](README.md#conventions).

- **Dependencies point only downward**, and an include exists only along a declared edge. The
  contract is default deny; [the machine contract](#the-machine-contract) is checked against the
  sources.
- **Each module has its own namespace** and every header opens it: `harmonia/core` is
  `harmonia::core`.
- **Shared or renderer-specific.** Code both renderers use in the same form lives in Harmonia. A
  renderer's GPU scene layout does not. Nothing in Harmonia includes `theia/` or `hyperion/`.
- **Two seams.** Formats feed the scene description interface; hosts drive the render interface
  ([the two major interfaces](#the-two-major-interfaces)). No renderer includes a format library,
  and the frame orchestration lives in `RenderSession`, never in window code.
- **Parameter driven.** Behavior is selected through parameters: feature and ownership bits,
  configuration structures, `HARMONIA_*` environment variables, command-line flags. No
  hard-coded paths, no scene-specific behavior.
- **Estimator and presentation are separate.** The denoiser and the lens glare are presentation
  stages: they do not converge and never touch a capture's EXR. Distance haze is scene transport
  in the estimator. A technique on the converging path must vanish as the sample count grows.
- **GPU-driven.** Counts stay on the GPU; the host reads back completion and error status only.
- **One animation clock.** `RenderSession::animationClock` (reached by a renderer through
  `App::animationClock`) supplies animation time to scene state, deformation, TLAS updates and
  the scripted camera.
- **Vulkan core and `KHR`/`EXT` only.** No vendor extension, no fallback for a required feature;
  an optional capability follows the probe-then-enable pattern and is enabled only when its
  absence gives the same image.
- **Validation stays on.** The validation layers are on by default and a validation message is a
  defect. A compiler warning is a build failure.
- **Errors.** When a wait or a frame fails, the device is brought to rest before resources are
  destroyed; a partial image is never exported.

## Architecture gates in the five repositories

The same gates hold the architecture, the seams and the documentation in every repository. Their
engines are vendored in each repository (`tools/check_arch.py`, `tools/check_docs_refs.py`,
`tools/check_dead.py`, `tools/check_seams.py`, `tools/mermaid/check_mermaid.mjs`), so no gate depends
on a per-user installation beyond Node for the diagram gate.

| Gate | Command | Fails when | Registered as |
|------|---------|------------|---------------|
| Module contract | `python tools/check_arch.py` | an undeclared include, an upward edge, a cycle, an unclassified file, a header outside its namespace (Harmonia), a file of 1000 lines or more, or a diagram that drifted from the contract | ctest `test_arch` (label `analysis`), always; also a step of the CI lint job |
| Documentation references | `python tools/check_docs_refs.py . --strict` | a relative link or a backticked repository path points to a file that is not tracked | ctest `test_docs_refs` (label `analysis`), always; also a step of the CI lint job |
| Dead code | `python tools/check_dead.py --family ..` | a symbol without a consumer; cross-repo consumers are rescued with `--family` | ctest `test_dead` (label `analysis`) where the sibling checkouts exist next to the repository; a checkout without siblings (a CI runner) skips it |
| Seams | `python tools/check_seams.py --repo .` | a file includes a library its contract (`tools/check_seams.toml`) forbids: a renderer the description library, an engine header or a file outside its reader module the reader layer, the plain-data layer the reader layer, the math library any family repository; on seam 2: an SDL header outside the window host files and the context, or the window host header in a renderer file other than its application class | ctest `test_seams` (label `analysis`), always; also a step of the CI lint job |
| Diagrams | `node check_mermaid.mjs ../..` from `tools/mermaid` | a Mermaid block of the tracked Markdown does not parse or render with the pinned Mermaid 13 | ctest `test_mermaid` (label `analysis`) where Node and the pinned install exist; a step of the CI lint job |

The vendored gate engines (`check_arch` 1.5.2, `check_dead` 1.1.3, `check_seams` 1.0.0) are identical
in all five repositories. CI lints (clang-format
22.1.3, cppcheck, ruff, bandit, the architecture and documentation gates, actionlint, yamllint,
the vcpkg advisory check) and builds on `windows-latest` and `ubuntu-26.04`; Aether's CI also runs
its CPU tests there. The GPU test suites run locally, one job at a time.

## The machine contract

```arch
scan: src
extensions: .hpp, .cpp
exclude: build, _deps, .git
unclassified: error
external: NRD, OpenImageIO, SDL3, aether, gtest, slang-math, sys, toml++, vma, volk
forbidden: theia, hyperion
quotes_relative: true
repo_fallback: false
cycles: true
namespace_root: harmonia         # the flat vocabulary opens harmonia; nested
namespace_module: harmonia       # modules map harmonia/<mod> -> harmonia::<mod>
namespace_require: .hpp          # headers must ALWAYS open their namespace
unresolved: info
within_layer: deny              # undeclared same-layer edges: violations
kind: library                   # public API surface: volume judged per file
header_size: error               # the standing bloat rule (hard gate)
smells: report                 # refactoring-catalog proxies: report-only review signals

layer vocabulary
layer utils
layer core
layer low_level
layer rt
layer scene_reader
layer scene
layer scene_rt
layer passes
layer host

module harmonia in vocabulary
module harmonia/utils in utils
module harmonia/core in core
module harmonia/vulkan_init in low_level
module harmonia/rt in rt
module harmonia/scene_reader in scene_reader
module harmonia/scene in scene
module harmonia/scene_rt in scene_rt
module harmonia/renderer in passes
module harmonia/pipeline in passes
module harmonia/presentation in passes
module harmonia/app in host

allow harmonia/utils -> harmonia
allow harmonia/core -> harmonia
allow harmonia/core -> harmonia/utils
allow harmonia/vulkan_init -> harmonia
allow harmonia/vulkan_init -> harmonia/core
allow harmonia/rt -> harmonia
allow harmonia/rt -> harmonia/core

allow harmonia/scene -> harmonia
allow harmonia/scene -> harmonia/utils
allow harmonia/scene -> harmonia/core
allow harmonia/scene -> harmonia/scene_reader
allow harmonia/scene_rt -> harmonia/scene
allow harmonia/scene_rt -> harmonia/rt
allow harmonia/scene_rt -> harmonia/core
allow harmonia/scene_rt -> harmonia
allow harmonia/renderer -> harmonia
allow harmonia/renderer -> harmonia/utils
allow harmonia/renderer -> harmonia/core
allow harmonia/renderer -> harmonia/vulkan_init
allow harmonia/renderer -> harmonia/scene
allow harmonia/pipeline -> harmonia
allow harmonia/pipeline -> harmonia/utils
allow harmonia/pipeline -> harmonia/core
allow harmonia/presentation -> harmonia
allow harmonia/presentation -> harmonia/utils
allow harmonia/presentation -> harmonia/core
allow harmonia/app -> harmonia
allow harmonia/app -> harmonia/utils
allow harmonia/app -> harmonia/core
allow harmonia/app -> harmonia/vulkan_init
allow harmonia/app -> harmonia/rt
allow harmonia/app -> harmonia/scene
allow harmonia/app -> harmonia/renderer
allow harmonia/app -> harmonia/pipeline
allow harmonia/app -> harmonia/presentation
```

The block is parsed line by line and `#` starts a comment. `layer` declares the stack bottom
first, `module <path> in <layer>` assigns a directory under `src` to a layer, and
`allow <consumer> -> <provider>` permits an include between two modules; anything not permitted
is denied. `external` lists the include roots of other projects; they are counted and reported,
never forbidden. `forbidden` names the include roots that are a violation by themselves.

## What the check verifies

`tools/check_arch.py` reads the `arch` block and the sources under `src` (`.hpp` and
`.cpp`) and fails when it finds any of these:

| Rule | Setting in the contract | Meaning |
|------|-------------------------|---------|
| Direction | `allow A -> B` lines | An include from A to B exists only when an edge is declared. Anything else is a violation (default deny) |
| Stack order | `layer` lines | A declared edge that points from a layer to a higher layer is a violation |
| Same layer | `within_layer: deny` | An undeclared include between two modules of one layer is a violation |
| Classification | `unclassified: error` | A file that belongs to no declared module is a violation |
| Cycles | `cycles: true` | No cycle in the include graph, down to single files |
| Namespaces | `namespace_root: harmonia`, `namespace_require: .hpp` | Every header opens the namespace of its module (`harmonia::` for the root files, `harmonia::<module>` otherwise) |
| Renderer isolation | `forbidden: theia, hyperion` | No include of a renderer |
| File size | `header_size: error` | A source file of 1000 lines or more is a violation |
| Diagrams | the marked section | The diagrams must equal the ones generated from the rules |

External includes (`NRD`, `OpenImageIO`, `SDL3`, `aether`, `gtest`, `slang-math`, `sys`,
`toml++`, `vma`, `volk`) are reported, not forbidden. The code-smell indicators
(`smells: report`: hub, pass-through, orphan modules and similar) are written only with
`--report` or `--json` and never fail a run.

```text
python tools/check_arch.py --repo . --doc ARCHITECTURE.md --report
python tools/check_seams.py --repo .   # the seam gate: the include rules of tools/check_seams.toml
```

Exit codes: 0 clean, 1 violations, 2 a contract or usage error, 77 skipped. The check is
also registered as the ctest `test_arch` with the label `analysis`.

## Changing the contract

1. Change the code first, then the `arch` block, or the other way around, and bring
   both into agreement before committing.
2. Add a module with a `module <path> in <layer>` line, a layer with a `layer <name>`
   line (the declaration order is the stack, bottom first) and a dependency with an
   `allow A -> B` line. A line that names an undeclared module is a contract error.
3. Regenerate the diagrams after a rule change:

```text
python tools/check_arch.py --repo . --doc ARCHITECTURE.md --diagram
```

4. Run the check. To draft a contract from the sources as they are (new repository, or
   a large restructuring), use `--derive`; it writes a document with the modules,
   layers and dependencies it measured:

```text
python tools/check_arch.py --repo . --derive --out ARCHITECTURE.draft.md
```

An include such as `harmonia/app/App.hpp` resolves against the scan root (`src`), and a
quoted relative include resolves against the directory of the file that contains it.
There is no fallback to the repository root (`repo_fallback: false`).
