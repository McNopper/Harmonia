#ifndef HARMONIA_SCENE_ISCENEBUILDER_HPP
#define HARMONIA_SCENE_ISCENEBUILDER_HPP

#include <cstdint>
#include <limits>
#include <memory>
#include <slang-math/slang-math.hpp>
#include <string_view>
#include <vector>

#include "aether/types/OpacityMicromap.hpp"
#include "aether/types/SceneDesc.hpp"
#include "harmonia/DeviceContext.hpp"
#include "harmonia/core/CommandPool.hpp"
#include "harmonia/scene/Geometry.hpp"
#include "harmonia/scene/Light.hpp"
#include "harmonia/scene/Material.hpp"
#include "harmonia/scene/Mesh.hpp"
#include "harmonia/scene/Texture.hpp"

namespace harmonia::scene {

/// Abstract sink used by the scene loader to populate a renderer's Scene without
/// depending on its concrete GPU layout.
///
/// The interface is split into **meshes** (unique geometry, uploaded once, each
/// owning one BLAS) and **instances** (a mesh reference + transform + material):
///
///   addMesh / addSphereMesh  → register a unique mesh, return its index
///   addInstance              → place a mesh with a transform + material
///
/// This lets the loader import each unique mesh a single time and instance it
/// many times (true GPU instancing — N TLAS instances referencing one BLAS).
///
/// Each renderer's Scene implements this interface.  The implementations may
/// diverge where the renderer requires it — e.g. addSphereMesh is an analytic
/// sphere (AABB BLAS) in Hyperion (path tracer) but is tessellated into a
/// triangle mesh in Theia (rasterizer).  The loader stays renderer-agnostic.
class ISceneBuilder {
  public:
    virtual ~ISceneBuilder() = default;

    [[nodiscard]] virtual std::uint32_t addMaterial(Material&& mat) = 0;

    [[nodiscard]] virtual std::uint32_t addTexture(Texture&& texture) = 0;

    /// Register a unique triangle mesh (object space). Returns its mesh index,
    /// or uint32_max on failure. @p opacity declares whether the mesh can be cut
    /// out by OpenPBR `geometry_opacity` (its BLAS geometry then drops the opaque
    /// flag) and optionally attaches a pre-baked opacity micromap to accelerate
    /// that decision.
    [[nodiscard]] virtual std::uint32_t addMesh(const DeviceContext& ctx,
                                                const core::CommandPool& pool,
                                                MeshData&& data,
                                                const MeshOpacity& opacity,
                                                std::string_view name) = 0;

    /// Take ownership of a parsed opacity-micromap asset so it outlives the
    /// per-mesh BLAS builds that read it. Returns a stable reference to the
    /// stored data. (OMM assets live in the scene, not the loader, because
    /// `build()` runs after `load()`.)
    [[nodiscard]] virtual const aether::OpacityMicromapData& addOpacityMicromap(aether::OpacityMicromapData&& data) = 0;

    /// Register a unique sphere mesh of @p radius (object space, centred at the
    /// origin). Returns its mesh index, or uint32_max on failure.
    [[nodiscard]] virtual std::uint32_t
    addSphereMesh(const DeviceContext& ctx, const core::CommandPool& pool, float radius, std::string_view name) = 0;

    /// Place an instance of mesh @p meshIndex with @p transform and @p materialIdx.
    /// Returns the instance index, or uint32_max on failure.
    [[nodiscard]] virtual std::uint32_t
    addInstance(std::uint32_t meshIndex, const Transform& transform, std::uint32_t materialIdx, bool matte = false) = 0;

    /// Appends @p light and returns its index, or uint32_max when the builder
    /// has no light storage (the default: a builder that never declares lights
    /// is handed none). SceneBase stores it - see SceneBase::addLight.
    [[nodiscard]] virtual std::uint32_t addLight(std::unique_ptr<Light> light) {
        static_cast<void>(light);
        return std::numeric_limits<std::uint32_t>::max();
    }

    /// ANI2 seam: attach the parsed animated-scene source plus the resolved
    /// sceneInstance → descInstance mapping (recorded by the loader's placement
    /// pass — one desc instance may expand into several scene instances). The
    /// consumer evaluates the tracks per frame against the attached source
    /// (SceneBase::setAnimationTime) and stamps the resolved TRS back onto the
    /// scene instances. Default no-op: builders that don't support animation
    /// ignore the attachment (the scene then reports hasAnimation() == false).
    virtual void attachAnimation(aether::SceneDesc&&, const std::vector<std::uint32_t>&) {}

    /// ANI4 seam: marks mesh @p meshIndex as per-frame DEFORMED (its vertices
    /// are rewritten by the skinning pass, so its BLAS must be built with
    /// ALLOW_UPDATE and is refit in place each frame - `refitDynamicBlases`).
    /// The loader calls this for every mesh a `[[skin]]` binding covers.
    /// Default no-op: builders that don't track BLASes ignore it.
    virtual void markMeshDynamic(std::uint32_t meshIndex) { static_cast<void>(meshIndex); }

    /// ANI4 seam: binds mesh @p meshIndex to `skins[skinIndex]`'s per-vertex
    /// weight rows. @p weightRowOffset is the row offset WITHIN that skin (one
    /// declared mesh can split into sub-meshes; the skin's rows span the
    /// concatenation in import order) and @p vertexCount is the sub-mesh's
    /// imported vertex total. SceneBase materializes the absolute GPU jobs at
    /// build; the default no-op matches the other defaulted seams.
    virtual void bindSkinMesh(std::uint32_t meshIndex,
                              std::uint32_t skinIndex,
                              std::uint32_t weightRowOffset,
                              std::uint32_t vertexCount) {
        static_cast<void>(meshIndex);
        static_cast<void>(skinIndex);
        static_cast<void>(weightRowOffset);
        static_cast<void>(vertexCount);
    }

    /// ANI5 seam: binds sub-mesh [subVertexOffset, +subVertexCount) of the
    /// declared mesh @p meshName to its morph targets (the name groups the
    /// `[[morph]]` entries; one call per covered sub-mesh, in import order).
    /// SceneBase materializes the absolute delta/weight job fields at build;
    /// the default no-op matches the other defaulted seams.
    virtual void bindMorphMesh(std::uint32_t meshIndex,
                               std::string_view meshName,
                               std::uint32_t subVertexOffset,
                               std::uint32_t subVertexCount) {
        static_cast<void>(meshIndex);
        static_cast<void>(meshName);
        static_cast<void>(subVertexOffset);
        static_cast<void>(subVertexCount);
    }

    /// The scene's sampler cache: one VkSampler per distinct TextureSampling (wrap modes and
    /// filter of a map), lent to the loader's textures. A builder that owns none returns null,
    /// and a texture then creates and owns its sampler.
    [[nodiscard]] virtual SamplerCache* samplerCache() noexcept { return nullptr; }

    /// The scene's texture-metadata table (`textureMeta` of the shaders): rows of
    /// `kMaterialTextureSlots` GpuTextureMeta, one per material whose maps carry a UV transform
    /// or a projection; `GpuMaterial::fuzzRoughPad.y` addresses a material's row. Returns false
    /// when the builder cannot hold the table and @p rows is not empty — the loader then fails the
    /// load instead of handing the renderer materials that address a table which does not exist.
    /// SceneBase stores the rows and uploads them in build().
    virtual bool attachTextureMetadata(std::vector<GpuTextureMeta>&& rows) { return rows.empty(); }
};

} // namespace harmonia::scene

#endif // HARMONIA_SCENE_ISCENEBUILDER_HPP
