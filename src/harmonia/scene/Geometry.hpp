#ifndef HARMONIA_SCENE_GEOMETRY_HPP
#define HARMONIA_SCENE_GEOMETRY_HPP

#include <volk/volk.h>

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <slang-math/slang-math.hpp>
#include <string>
#include <string_view>

#include "aether/types/OpacityMicromap.hpp"
#include "harmonia/DeviceContext.hpp"
#include "harmonia/core/Buffer.hpp"
#include "harmonia/core/CommandPool.hpp"
#include "harmonia/scene/Mesh.hpp"

namespace harmonia::scene {

inline constexpr std::uint32_t kInstanceFlagMatte = 1U; ///< opaque primary-camera-ray holdout

/// Decomposed object→world transform (glTF T × R × S).
///
/// A transform belongs to an *instance*, not a mesh: one mesh can be placed many
/// times with different transforms (true GPU instancing). `toVkTransform()` packs
/// it into the 3×4 matrix a TLAS instance carries.
struct Transform {
    sm::float3 translation = {0.0f, 0.0f, 0.0f};
    sm::quaternion rotation = sm::identity<sm::quaternion>();
    sm::float3 scale = {1.0f, 1.0f, 1.0f};

    [[nodiscard]] sm::float4x4 matrix() const noexcept;
    [[nodiscard]] sm::float4x4 inverseMatrix() const noexcept;
    [[nodiscard]] VkTransformMatrixKHR toVkTransform() const noexcept;
};

/// A placed instance: which unique mesh, with which transform and material.
///
/// Renderers hold one of these per instance; the referenced `Geometry` (the mesh)
/// owns the shared BLAS, so N instances of one mesh share one BLAS.
struct InstanceRecord {
    std::uint32_t meshIndex = 0;
    Transform transform{};
    std::uint32_t materialIndex = 0;
    std::uint32_t flags = 0; ///< kInstanceFlag*; matte is per placement, never per mesh
};

/// A unique piece of geometry living in **object space**, owning one BLAS.
///
/// Transform and material are per-instance (see `InstanceRecord`), not per-mesh.
/// `makeInstance` emits a TLAS instance referencing this mesh's BLAS with a
/// caller-supplied transform, so many instances can reference one shared BLAS.
class Geometry {
  public:
    virtual ~Geometry() = default;

    virtual VkResult buildBlas(const DeviceContext& ctx, const core::CommandPool& pool) = 0;

    /// ANI4: in-place REFIT of a dynamic mesh's BLAS after its vertex buffer was
    /// rewritten (skinning). Requires the BLAS to have been built with
    /// ALLOW_UPDATE (`setDynamic(true)` before `buildBlas`); the handle and
    /// device address stay valid. Default: success no-op (static geometry -
    /// spheres and unmarked meshes never deform).
    [[nodiscard]] virtual VkResult refitBlas(const DeviceContext& ctx, const core::CommandPool& pool) {
        static_cast<void>(ctx);
        static_cast<void>(pool);
        return VK_SUCCESS;
    }

    /// ANI4: mark this geometry as per-frame deformed (skinning). Must be set
    /// BEFORE `buildBlas` so the build carries ALLOW_UPDATE.
    void setDynamic(bool dynamic) noexcept { m_dynamic = dynamic; }
    [[nodiscard]] bool isDynamic() const noexcept { return m_dynamic; }

    /// ANI4: the STORAGE buffer holding this mesh's own `GpuVertex` array (the
    /// BLAS build input the deformation pass copies into after skinning), or
    /// nullptr for geometry without one (analytic spheres - which cannot be
    /// skinned; the loader rejects that combination).
    [[nodiscard]] virtual const core::Buffer* storageVertexBuffer() const noexcept { return nullptr; }

    [[nodiscard]] virtual VkAccelerationStructureInstanceKHR
    makeInstance(std::uint32_t instanceCustomIndex, const Transform& transform) const noexcept = 0;

    /// Object-space axis-aligned bounding box of this geometry. Returned to the
    /// renderers, which derive a per-instance world-space AABB via
    /// `worldAabbFromInstance` for culling / ray-reject tests. For triangle
    /// meshes this is the authored `MeshData::bounds` when present, else a vertex
    /// scan; for analytic shapes it is derived from the shape parameters.
    [[nodiscard]] virtual Aabb objectAabb() const noexcept = 0;

    [[nodiscard]] VkAccelerationStructureKHR blas() const noexcept { return m_blas; }

  protected:
    VkAccelerationStructureKHR m_blas = VK_NULL_HANDLE;
    /// ANI4: per-frame deformed (skinning) - drives ALLOW_UPDATE at build.
    bool m_dynamic = false;
};

/// Transform an object-space AABB to world space under @p transform. Applies the
/// TRS matrix to all 8 corners and re-bounds — correct under non-uniform scale
/// (unlike transforming half-extents). Used per-instance to build the world-AABB
/// SSBO consumed by the renderers' cull / ray-reject phases.
[[nodiscard]] Aabb worldAabbFromInstance(const Aabb& object, const Transform& transform) noexcept;

/// How a mesh's geometry resolves OpenPBR `geometry_opacity` during traversal.
struct MeshOpacity {
    /// Set when a material placed on this mesh can be less than fully present
    /// (`geometry_opacity < 1`, or a `map_geometry_opacity` cutout mask). Such geometry
    /// must NOT carry `VK_GEOMETRY_OPAQUE_BIT_KHR`, because the shadow any-hit
    /// has to run for the cutout to attenuate shadow rays (and RayQuery has to
    /// surface it as a candidate in Theia). Fully-present geometry keeps the
    /// flag and traces exactly as it did before.
    bool alphaTested = false;
    /// Pre-baked opacity micromap for this mesh's BLAS, or nullptr. It only
    /// accelerates the decision `alphaTested` describes: microtriangles the bake
    /// proved uniform are resolved by traversal, the rest reach the shader.
    /// The pointee must outlive `buildBlas`; the built `rt::Micromap` then owns its
    /// device buffers.
    const aether::OpacityMicromapGroup* micromap = nullptr;
};

} // namespace harmonia::scene

#endif // HARMONIA_SCENE_GEOMETRY_HPP
