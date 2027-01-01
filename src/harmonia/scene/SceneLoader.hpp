#ifndef HARMONIA_SCENE_SCENELOADER_HPP
#define HARMONIA_SCENE_SCENELOADER_HPP

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <slang-math/slang-math.hpp>
#include <vector>

#include "harmonia/DeviceContext.hpp"
#include "harmonia/core/CommandPool.hpp"
#include "harmonia/scene/ISceneBuilder.hpp"
#include "harmonia/scene/Light.hpp"
#include "harmonia/scene_reader/AetherSceneReader.hpp"
#include "harmonia/scene_reader/ISceneReader.hpp"
#include "harmonia/utils/ColorSpace.hpp"

namespace harmonia::scene {

/// Loads a scene definition file (.scene.toml).
///
/// Parsing is the reader's (`scene_reader::ISceneReader`, Aether's `aether::SceneParser`
/// behind it by default); see Aether's
/// SceneParser.hpp for the full TOML format reference (material_libraries,
/// [render] / [camera] / [tonemap] sections with optional `reference` presets,
/// and the [[mesh]] / [[instance]] instancing model).  SceneLoader resolves the
/// parsed `aether::SceneDesc` against the assets directory: it loads the
/// referenced material libraries and OBJ files, instantiates procedural
/// geometry, and uploads everything through the renderer's ISceneBuilder.
///
/// Each declared mesh is imported / uploaded / accelerated **once** (object
/// space); each [[instance]] then places a mesh with a transform + material.
/// N instances of one mesh share one BLAS (true GPU instancing).
///
/// Renderer-facing semantics:
///   - samples_per_pixel / max_depth        → SceneConfig::spp / maxDepth
///   - environment_map / environment_unit_nits → IBL panorama (EXR, converted to
///                                            the working color space on load)
///   - environment_rotation                    → map-local-to-world direction rotation
///                                            (inverse lookup/PDF; forward sampled direction)
///   - camera translate / rotate (or rotate_x/y/z) / vertical_field_of_view / ev100
///                                          → SceneConfig camera overrides (same TRS
///                                            shape as an instance; forward/up
///                                            are derived from the rotation quaternion)
///   - tonemapper ("aces" | "agx" | "reinhard" | "hable")
///                                          → SceneConfig::tonemapper enum value
///   - SceneDesc::postTonemapRenderer (raw `renderer` of [post_tonemap], e.g. "green_screen")
///                                          → SceneConfig::postTonemapRenderer
///   - SceneDesc::renderStages (RenderStagesDesc::accumulation / denoiser / tonemapper)
///                                          → SceneConfig::accumulationStageEnabled /
///                                            denoiserStageEnabled / tonemapperStageEnabled
///   - working_color_space ("lin_rec2020_scene" | "lin_rec709_scene")
///                                          → SceneConfig::workingColorSpace
///   - meshes (OBJ / box / sphere) + instances with TRS (glTF T × R × S);
///     whether spheres are analytic or tessellated is the renderer's choice.
///   - material per sub-mesh, the most specific binding first: the per-sub-mesh
///     key matching the sub-mesh's `usemtl` name, the per-sub-mesh key matching
///     its `o`/`g` group name, the whole-mesh material, the default. A
///     per-sub-mesh key naming no sub-mesh of its mesh is warned about.
class SceneLoader {
  public:
    struct SceneConfig {
        std::optional<sm::float3> cameraPos;
        std::optional<sm::float3> cameraAt;
        std::optional<sm::float3> cameraUp;
        std::optional<float> cameraVfov;
        std::optional<float> cameraEv100;                  ///< physical camera EV100 override
        std::optional<float> cameraExposureCompensationEv; ///< added global stops, multiplier 2^E
        std::optional<float> cameraLensRadius;             ///< thin-lens aperture radius in metres
        std::optional<float> cameraFocusDistance;          ///< thin-lens focus distance in metres
        /// ANI8 camera-from-node: `[camera] node = "<id>"` - the camera is
        /// re-placed from this node's evaluated world every animation tick
        /// (the static pos/at/up above are the REQUIRED load-time preview every
        /// consumer builds from - SceneLoader::load enforces their presence,
        /// camera-presence contract, owner ruling 2026-11-20).
        std::optional<std::string> cameraNodeId;
        std::optional<std::uint32_t> spp;
        std::optional<std::uint32_t> maxDepth;
        std::optional<float> envUnitNits; ///< cd/m² per unit EXR value (physical unit multiplier)
        std::optional<std::filesystem::path>
            envMapFile; ///< equirect EXR IBL path, resolved (scene directory, then assets directory)
        sm::quaternion environmentRotation{0.0F, 0.0F, 0.0F, 1.0F}; ///< map-local direction to world
        /// Distance haze of the scene (`[haze]`): the extinction per metre at height
        /// zero and the height in metres at which it has fallen to 1/e. Absent = no haze.
        std::optional<float> hazeDensity;
        std::optional<float> hazeHeight;
        std::optional<std::uint32_t> tonemapper;        ///< Tonemapper enum value; std::nullopt → eACES default
        std::optional<std::string> postTonemapRenderer; ///< display-referred renderer token
        std::optional<bool> accumulationStageEnabled;   ///< std::nullopt → app::App default
        std::optional<bool> denoiserStageEnabled;       ///< std::nullopt → app::App default
        std::optional<bool> tonemapperStageEnabled;     ///< std::nullopt → app::App default
        /// Scene-referred working color space all assets were converted into
        /// ([render] working_color_space; default linear Rec.2020). Unknown or
        /// display-referred tokens abort the scene load (H-05 seam guard).
        harmonia::utils::ColorSpace::WorkingColorSpace workingColorSpace =
            harmonia::utils::ColorSpace::WorkingColorSpace::LinRec2020;
    };

    /// Populate @p scene from @p sceneFile.
    /// Relative asset paths (meshes, material libraries, textures, the
    /// environment map) resolve against the scene file's directory first, then
    /// against @p assetsDir.
    /// Returns a SceneConfig with camera / render overrides on success,
    /// or VK_ERROR_INITIALIZATION_FAILED if the reader rejects the scene file
    /// (cannot be opened, invalid TOML, a missing or malformed `reference`
    /// preset in the scene or assets directory), a referenced asset fails to
    /// load, or [render] working_color_space is not a scene-referred linear
    /// token (H-05: unknown / display-referred spaces are rejected, never
    /// silently defaulted).
    /// `materialMipChain` controls whether declared material textures upload their full
    /// mip chain (true) or level 0 only (false — for material-LOD-off consumers such as
    /// estimator-pure captures). Environment/IBL maps keep their own chain.
    /// `reader` is the import port every file of the scene is read through (the scene text,
    /// the material libraries, the OBJ and opacity-micromap files, the skin and morph
    /// bind-time validations); the default is the process-wide Aether reader, so a caller
    /// that names none is unchanged.
    [[nodiscard]] static std::expected<SceneConfig, VkResult>
    load(const std::filesystem::path& sceneFile,
         const std::filesystem::path& assetsDir,
         ISceneBuilder& scene,
         const DeviceContext& ctx,
         const core::CommandPool& pool,
         bool materialMipChain = true,
         const scene_reader::ISceneReader& reader = scene_reader::aetherSceneReader());
};

/// glTF-order TRS placement from an Aether instance (translation/rotation/scale
/// are the same vocabulary in both libraries). Shared by the load path
/// (`placeInstances`) and the animation stamping (`SceneBase::setAnimationTime`)
/// so the desc→scene translation cannot drift between the two.
[[nodiscard]] Transform toTransform(const aether::InstanceDesc& inst);

/// The analytic lights of a parsed scene (`[[light]]`), in declaration order,
/// as the Harmonia light classes the renderers consume through
/// `SceneBase::addLight`. Pure CPU work (no device): the unit tests call it
/// directly.
///
///   type         class            placement
///   point        PointLight       position; `range`; candela or lumen
///   spot         SpotLight        position, direction, `inner_angle` /
///                                 `outer_angle` (degrees, half angles from the
///                                 axis), `range`; candela or lumen
///   rect         RectLight        position, emission normal, `half_extents`
///                                 as the local X / Y half extents; nit
///   directional  DirectionalLight travel direction; lux
///
/// The light's local -Z axis is its emission axis (the camera's forward
/// convention): `direction = rotation * (0, 0, -1)`.
///
/// `color` is converted from its declared linear space (the light's
/// `color_space`) into @p workingSpace on the material colors' path: Rec.709 →
/// Rec.2020 or Rec.2020 → Rec.709 when the two differ, unchanged otherwise.
[[nodiscard]] std::vector<std::unique_ptr<Light>> makeLights(const aether::SceneDesc& desc,
                                                             utils::ColorSpace::WorkingColorSpace workingSpace);

} // namespace harmonia::scene

#endif // HARMONIA_SCENE_SCENELOADER_HPP
