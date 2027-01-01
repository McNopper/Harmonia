#include "harmonia/scene/SceneLoader.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <slang-math/slang-math.hpp>
#include <string>
#include <string_view>
#include <toml++/toml.hpp>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "aether/types/MeshData.hpp"
#include "aether/types/OpacityMicromap.hpp"
#include "harmonia/core/HostMemoryBudget.hpp"
#include "harmonia/core/Logger.hpp"
#include "harmonia/scene/MaterialLibrary.hpp"
#include "harmonia/scene/ProceduralGeometry.hpp"
#include "harmonia/scene/Texture.hpp"
#include "harmonia/scene_reader/ISceneReader.hpp"

namespace harmonia::scene {

namespace {

void applyStageTogglesFromTable(const toml::table& table, SceneLoader::SceneConfig& cfg) {
    if (const auto v = table["enable_accumulation_stage"].value<bool>()) {
        cfg.accumulationStageEnabled = *v;
    }
    if (const auto v = table["enable_denoiser_stage"].value<bool>()) {
        cfg.denoiserStageEnabled = *v;
    }
    if (const auto v = table["enable_tonemapper_stage"].value<bool>()) {
        cfg.tonemapperStageEnabled = *v;
    }

    if (const toml::table* stages = table["stages"].as_table()) {
        if (const auto v = (*stages)["accumulation"].value<bool>()) {
            cfg.accumulationStageEnabled = *v;
        }
        if (const auto v = (*stages)["denoiser"].value<bool>()) {
            cfg.denoiserStageEnabled = *v;
        }
        if (const auto v = (*stages)["tonemapper"].value<bool>()) {
            cfg.tonemapperStageEnabled = *v;
        }
    }
}

void applyPostTonemapOverrideFromTable(const toml::table& table, SceneLoader::SceneConfig& cfg) {
    if (const toml::table* postTonemap = table["post_tonemap"].as_table()) {
        if (const auto renderer = (*postTonemap)["renderer"].value<std::string>()) {
            cfg.postTonemapRenderer = *renderer;
        }
    }
}

void parseRenderStageToggles(const std::filesystem::path& sceneFile, SceneLoader::SceneConfig& cfg) {
    try {
        const toml::table root = toml::parse_file(sceneFile.string());
        const toml::table* render = root["render"].as_table();
        if (render == nullptr) {
            return;
        }

        if (const auto ref = (*render)["reference"].value<std::string>()) {
            try {
                const std::filesystem::path refPath = sceneFile.parent_path() / *ref;
                const toml::table renderPreset = toml::parse_file(refPath.string());
                applyStageTogglesFromTable(renderPreset, cfg);
                applyPostTonemapOverrideFromTable(renderPreset, cfg);
            } catch (const toml::parse_error&) {
                core::Logger::warn("SceneLoader: malformed render preset reference '{}'", *ref);
            }
        }

        applyStageTogglesFromTable(*render, cfg);
        applyPostTonemapOverrideFromTable(*render, cfg);
    } catch (const toml::parse_error&) {
        core::Logger::warn("SceneLoader: failed to parse '{}' for stage toggles", sceneFile.string());
    }
}

// Convert Aether's renderer-agnostic object-space mesh into Harmonia's GpuVertex
// layout. OBJ vertex tangents are zero (mirrors the previous importer; tangents
// are derived per-hit in the shaders).
[[nodiscard]] MeshData toHarmoniaMesh(const aether::MeshData& am) {
    MeshData out;
    out.vertices.reserve(am.vertices.size());
    out.indices = am.indices;
    for (const aether::Vertex& v : am.vertices) {
        out.vertices.push_back(GpuVertex{
            .position = v.position,
            .tangentX = 0.0f,
            .normal = v.normal,
            .tangentY = 0.0f,
            .uv = v.uv,
            .tangentZ = 0.0f,
            .bitangentSign = 1.0f,
        });
    }
    return out;
}

// Convert an authored object-space AABB (Aether → Harmonia). The authored bounds
// applies to the whole OBJ; each sub-mesh carries it as a conservative bounds
// (a superset of the sub-mesh's own vertices — safe for culling/rejection).
[[nodiscard]] std::optional<Aabb> toHarmoniaBounds(const std::optional<aether::Aabb>& b) {
    if (!b) {
        return std::nullopt;
    }
    return Aabb{.min = b->min, .max = b->max};
}

/// One sub-mesh of a declared mesh: its registered mesh index and the two OBJ
/// labels a per-sub-mesh material key may address it by.
struct LoadedSubmesh {
    std::uint32_t meshIndex{};
    std::string groupName;    // the `o` / `g` name (empty: procedural meshes)
    std::string materialName; // the `usemtl` name in effect (empty: none)
    /// ANI4: vertices contributed to the mesh name's TOTAL (summed by the
    /// skin-coverage validation - one declared mesh can split into sub-meshes,
    /// and a [[skin]]'s per-vertex weights span the concatenation in import
    /// order).
    std::size_t vertexCount{};
};

} // namespace

// ── SceneLoader::load ─────────────────────────────────────────────────────────

// ── Scene-load phases ─────────────────────────────────────────────────────────

namespace {

using SceneConfig = SceneLoader::SceneConfig;

/// Where a relative path written in a scene file resolves to.
///
/// The scene file's directory comes first: a scene and the files it names
/// usually live together (a Blender export is one folder holding the scene,
/// its meshes and its material library). The assets directory comes second:
/// it holds the assets scenes share. An absolute path is used as-is. A file
/// found in neither is returned against the assets directory, the canonical
/// location, so the caller's diagnostic names that one.
[[nodiscard]] std::filesystem::path resolveAsset(const std::filesystem::path& sceneDir,
                                                 const std::filesystem::path& assetsDir,
                                                 const std::filesystem::path& rel) {
    if (rel.is_absolute()) {
        return rel;
    }
    std::error_code ec;
    if (const std::filesystem::path local = sceneDir / rel; std::filesystem::exists(local, ec)) {
        return local;
    }
    return assetsDir / rel;
}

/// Everything the scene-load phases share (Extract Class): the resource handles,
/// the material library, the reader every file is read through, and the
/// cross-phase caches.
struct SceneLoadContext {
    const std::filesystem::path& assetsDir = std::filesystem::path{};
    std::filesystem::path sceneDir{};
    const DeviceContext& ctx;
    const core::CommandPool& pool;
    ISceneBuilder& scene;
    SceneConfig& cfg;
    const scene_reader::ISceneReader& reader; ///< the import port (files to aether::types)
    MaterialLibrary lib{};
    std::unordered_map<std::string, std::uint32_t> texCache{}; // resolved path + color space → texture index
    std::unordered_map<std::string, bool> meshAlphaTested{};   // whole-mesh material
    std::unordered_set<std::string> groupAlphaTested{};        // "<mesh>\0<group>"
    std::unordered_set<std::string> unmatchedGroupKeys{};      // "<mesh>\0<key>", diagnosed once
    std::unordered_map<std::string, std::vector<LoadedSubmesh>> meshSubmeshes{};
    /// sceneInstance → descInstance index, recorded by placeInstances (one desc
    /// instance may expand into several scene instances — one per submesh).
    std::vector<std::uint32_t> instanceMapping{};
    bool materialMipChain = true; ///< false = material textures upload level 0 only
};

/// resolveAsset against this load's scene file and assets directory.
[[nodiscard]] std::filesystem::path resolveAsset(const SceneLoadContext& c, const std::filesystem::path& rel) {
    return resolveAsset(c.sceneDir, c.assetsDir, rel);
}

[[nodiscard]] bool materialIsAlphaTested(const MaterialLibrary& lib, const std::string& name) {
    if (name.empty()) {
        return false;
    }
    if (const auto refs = lib.textureRefs(name); refs && !refs->opacity.empty()) {
        return true;
    }
    const auto mat = lib.get(name);
    return mat && mat->gpu().opacityFlagsPad.x < 1.0f;
}

/// The host-commit floor of a scene load (core/HostMemoryBudget, HARMONIA_HOST_COMMIT_FLOOR_MIB):
/// checked before the allocations that hold a whole asset on the host (a decoded texture,
/// an imported OBJ). Under the floor the next one would throw `std::bad_alloc`, so the
/// load stops here with an error instead. True while the commit is above the floor.
[[nodiscard]] bool hostCommitAboveFloor(std::string_view subject) {
    const core::HostCommit commit = core::queryHostCommit();
    const core::HostBudgetPolicy& policy = core::hostBudgetPolicy();
    if (!core::hostCommitUnderFloor(commit, policy)) {
        return true;
    }
    core::Logger::error(
        "SceneLoader: host commit under the floor before loading {} ({:.0f} MiB available of {:.0f} MiB, "
        "floor {:.0f} MiB) - stopping the scene load",
        subject,
        static_cast<double>(commit.availableBytes) / core::env_bounds::kBytesPerMiBF,
        static_cast<double>(commit.limitBytes) / core::env_bounds::kBytesPerMiBF,
        static_cast<double>(policy.floorBytes) / core::env_bounds::kBytesPerMiBF);
    return false;
}

/// H-05 seam guard: resolve the scene's working color space. The working space
/// is always scene-referred linear — an unknown token (typo, or a
/// display-referred space such as srgb_rec709_scene) aborts the load with a
/// precise diagnostic instead of silently defaulting, which would render the
/// scene in a color space the assets were not converted into.
[[nodiscard]] std::expected<void, VkResult>
applyWorkingColorSpace(const aether::SceneDesc& desc, const std::filesystem::path& sceneFile, SceneConfig& cfg) {
    if (desc.workingColorSpace) {
        if (const auto ws = harmonia::utils::ColorSpace::parseWorkingColorSpace(*desc.workingColorSpace)) {
            cfg.workingColorSpace = *ws;
        } else {
            core::Logger::error(
                "SceneLoader: unsupported working_color_space '{}' in '{}' — the working color space must be "
                "scene-referred linear ('lin_rec2020_scene', 'lin_rec709_scene' or 'lin_ap1_scene'); display-referred "
                "and "
                "unknown spaces are rejected",
                *desc.workingColorSpace,
                sceneFile.string());
            return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
        }
    }
    return {};
}

[[nodiscard]] std::expected<void, VkResult> loadMaterialLibraries(const aether::SceneDesc& desc,
                                                                  const std::filesystem::path& sceneDir,
                                                                  const std::filesystem::path& assetsDir,
                                                                  SceneConfig& cfg,
                                                                  MaterialLibrary& lib,
                                                                  const scene_reader::ISceneReader& reader) {
    // Every declared library is part of the scene contract. Continuing with a default material
    // would produce a plausible but incomplete image, so a missing or malformed library aborts
    // before any mesh, instance or capture work is published.
    for (const std::string& mtllib : desc.mtllibs) {
        const std::filesystem::path resolved = resolveAsset(sceneDir, assetsDir, mtllib);
        if (!lib.load(resolved, cfg.workingColorSpace, reader)) {
            core::Logger::error(
                "SceneLoader: cannot open declared material library '{}' (resolved '{}')", mtllib, resolved.string());
            return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
        }
    }
    return {};
}

void applyRenderSettings(const aether::SceneDesc& desc, SceneConfig& cfg) {
    // ── Render settings ───────────────────────────────────────────────────────
    cfg.spp = desc.spp;
    cfg.maxDepth = desc.maxDepth;
    cfg.envUnitNits = desc.envUnitNits;
    if (desc.envMapFile)
        cfg.envMapFile = std::filesystem::path(*desc.envMapFile);
    cfg.environmentRotation = desc.environmentRotation.value_or(sm::quaternion{0.0F, 0.0F, 0.0F, 1.0F});
    cfg.hazeDensity = desc.hazeDensity;
    cfg.hazeHeight = desc.hazeHeight;

    if (desc.tonemapper) {
        const std::string& name = *desc.tonemapper;
        static const std::unordered_map<std::string, std::uint32_t> kTonemappers{
            {"aces", 0u}, {"agx", 1u}, {"reinhard", 2u}, {"hable", 3u}, {"aces_1_0_sdr_video", 4u}};
        if (const auto it = kTonemappers.find(name); it != kTonemappers.end()) {
            cfg.tonemapper = it->second;
        } else {
            core::Logger::warn("SceneLoader: unknown tonemapper '{}' — using default (aces)", name);
        }
    }
}

// ── renderer::Camera ────────────────────────────────────────────────────────────────
// The camera's placement is a plain TRS transform — identical in shape to an
// instance's. Forward/up are derived from the rotation quaternion.
void applyCamera(const aether::CameraDesc& cam, SceneConfig& cfg) {
    if (cam.translation)
        cfg.cameraPos = *cam.translation;
    if (cam.rotation) {
        const sm::float3 pos = cam.translation.value_or(sm::float3{0.0f, 0.0f, 0.0f});
        const sm::quaternion rot = *cam.rotation;
        cfg.cameraAt = pos + (rot * sm::float3{0.0f, 0.0f, -1.0f});
        cfg.cameraUp = rot * sm::float3{0.0f, 1.0f, 0.0f};
    }
    // ANI8 camera-from-node: the id rides along; the applications re-place the
    // camera from the evaluated node world every animation tick.
    if (cam.nodeId)
        cfg.cameraNodeId = *cam.nodeId;
    if (cam.vfov)
        cfg.cameraVfov = *cam.vfov;
    if (cam.ev100)
        cfg.cameraEv100 = *cam.ev100;
    if (cam.exposureCompensationEv)
        cfg.cameraExposureCompensationEv = *cam.exposureCompensationEv;
    if (cam.lensRadius)
        cfg.cameraLensRadius = *cam.lensRadius;
    if (cam.focusDistance)
        cfg.cameraFocusDistance = *cam.focusDistance;
}

// ── Texture loading (idempotent; cached by relative path) ────────
// Must run before the matching addMaterial() so patched bindless indices are
// visible when lib.getOrDefault() is called.
[[nodiscard]] std::expected<void, VkResult> loadMaterialTextures(SceneLoadContext& c, const std::string& matName) {
    if (matName.empty()) {
        return {};
    }
    const auto refs = c.lib.textureRefs(matName);
    if (!refs) {
        return {};
    }

    // One entry per bindless map slot (MaterialLibrary::textureRefSlots, TextureSlot), in slot order;
    // a slot whose map is absent is skipped below.
    const std::span<const MaterialLibrary::TextureRefSlot> slots = MaterialLibrary::textureRefSlots();

    for (const auto& [slot, refMember] : slots) {
        const MaterialLibrary::MaterialTextureRef* ref = &((*refs).*refMember);
        if (ref->empty()) {
            continue;
        }

        const std::string& relPath = ref->path;
        const std::filesystem::path resolved = resolveAsset(c, relPath).lexically_normal();
        // The same resolved image can be declared as color and data, and sampled with different
        // wrap modes or filters (each sampling has its own VkSampler, shared through the scene's
        // cache). Those are different GPU textures; equal relative names in different libraries
        // are different textures as well. The UV transform and the projection are per map slot
        // of a material (the texture-metadata table), so they do not split the texture.
        const std::string cacheKey = resolved.generic_string() +
                                     "#colorspace=" + std::to_string(static_cast<unsigned>(ref->colorSpace)) +
                                     "#address=" + std::to_string(static_cast<unsigned>(ref->sampling.addressU)) + "." +
                                     std::to_string(static_cast<unsigned>(ref->sampling.addressV)) +
                                     "#filter=" + std::to_string(static_cast<unsigned>(ref->sampling.filter));
        if (const auto it = c.texCache.find(cacheKey); it != c.texCache.end()) {
            c.lib.patchTextureIndex(matName, slot, it->second);
            continue;
        }
        if (!hostCommitAboveFloor("texture '" + relPath + "'")) {
            return std::unexpected(VK_ERROR_OUT_OF_HOST_MEMORY);
        }

        auto result = Texture::loadFromFile(c.ctx,
                                            c.pool,
                                            resolved,
                                            ref->colorSpace,
                                            c.cfg.workingColorSpace,
                                            matName,
                                            c.materialMipChain,
                                            ref->sampling,
                                            c.scene.samplerCache());
        if (!result) {
            core::Logger::error("SceneLoader: failed to load declared texture '{}' (resolved '{}') for material '{}'",
                                relPath,
                                resolved.string(),
                                matName);
            return std::unexpected(result.error());
        }

        const std::uint32_t idx = c.scene.addTexture(std::move(*result));
        c.texCache.emplace(cacheKey, idx);
        if (c.texCache.size() % 8U == 0U) {
            // Keep VMA's cached OS budget fresh during bulk texture uploads (budget-mode VMA).
            c.ctx.refreshMemoryBudget(static_cast<std::uint32_t>(c.texCache.size()));
        }
        c.lib.patchTextureIndex(matName, slot, idx);
        core::Logger::info("SceneLoader: loaded texture '{}' (slot {}) → index {}", relPath, slot, idx);
    }
    return {};
}

// ── Cutout participation (must be known BEFORE the BLAS is built) ──────
// A mesh whose material can be less than fully present (`geometry_opacity < 1`
// or a `map_geometry_opacity` mask) must build non-opaque BLAS geometry, otherwise the
// shadow any-hit never runs and the cutout casts a solid shadow. Materials are
// attached by instances, which are processed after the meshes, so walk the
// instance list first and record which (mesh, OBJ group) pairs are affected.
// Erring towards "alpha-tested" only costs traversal speed, never correctness.
void computeAlphaTested(SceneLoadContext& c, const aether::SceneDesc& desc) {
    for (const aether::InstanceDesc& inst : desc.instances) {
        if (materialIsAlphaTested(c.lib, inst.materialName)) {
            c.meshAlphaTested[inst.meshName] = true;
        }
        for (const auto& [groupName, matName] : inst.groupMaterials) {
            if (materialIsAlphaTested(c.lib, matName)) {
                c.groupAlphaTested.insert(inst.meshName + '\0' + groupName);
            }
        }
    }
}

/// A sub-mesh is cutout when its whole-mesh material - or any per-sub-mesh key
/// that can address it (its `usemtl` label or its `o`/`g` name) - names an
/// alpha-tested material. Keys are resolved per instance later; erring towards
/// "alpha-tested" only costs traversal speed, never correctness.
[[nodiscard]] bool isAlphaTested(const SceneLoadContext& c,
                                 const std::string& meshName,
                                 const std::string& groupName,
                                 const std::string& materialName) {
    if (c.meshAlphaTested.contains(meshName)) {
        return true;
    }
    const std::string prefix = meshName + '\0';
    return (!groupName.empty() && c.groupAlphaTested.contains(prefix + groupName)) ||
           (!materialName.empty() && c.groupAlphaTested.contains(prefix + materialName));
}

// Resolve the opacity-micromap references of one mesh: fail fast without
// VK_KHR_opacity_micromap, parse each referenced .micromap.toml once (dedup by
// path) and map OBJ group name -> parsed group. The scene owns the parsed assets.
[[nodiscard]] std::expected<std::unordered_map<std::string, const aether::OpacityMicromapGroup*>, VkResult>
resolveMicromaps(SceneLoadContext& c, const aether::MeshDesc& m) {
    // Opacity-micromap references: a scene that uses an OMM requires
    // VK_KHR_opacity_micromap — there is no opaque fallback (a cutout is not
    // an image-identical absent-branch). Fail fast if the device lacks it.
    if (!m.opacityMicromaps.empty() && !c.ctx.opacityMicromapSupported) {
        core::Logger::error("SceneLoader: mesh '{}' uses opacity_micromaps but the device "
                            "lacks VK_KHR_opacity_micromap",
                            m.name);
        return std::unexpected(VK_ERROR_FEATURE_NOT_PRESENT);
    }
    // Resolve each referenced .micromap.toml once (dedup by path) and map
    // OBJ group name -> parsed group. The scene owns the parsed assets.
    std::unordered_map<std::string, const aether::OpacityMicromapGroup*> ommForGroup;
    std::unordered_map<std::string, const aether::OpacityMicromapData*> parsedOmmFiles;
    for (const auto& [groupName, relPath] : m.opacityMicromaps) {
        const std::filesystem::path ommPath = resolveAsset(c, relPath);
        const std::string key = ommPath.string();
        const aether::OpacityMicromapData* asset = parsedOmmFiles[key];
        if (asset == nullptr) {
            auto parsed = c.reader.readOpacityMicromap(ommPath);
            if (!parsed) {
                core::Logger::error("SceneLoader: cannot parse opacity micromap '{}'", relPath);
                return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
            }
            asset = &c.scene.addOpacityMicromap(std::move(*parsed));
            parsedOmmFiles[key] = asset;
        }
        for (const auto& ag : asset->groups) {
            if (ag.name == groupName) {
                ommForGroup[groupName] = &ag;
                break;
            }
        }
        if (ommForGroup.find(groupName) == ommForGroup.end()) {
            core::Logger::error("SceneLoader: opacity micromap '{}' has no group '{}'", relPath, groupName);
            return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
        }
    }

    return ommForGroup;
}

using MicromapGroups = std::unordered_map<std::string, const aether::OpacityMicromapGroup*>;
using ImportedSubmeshes = std::optional<std::vector<LoadedSubmesh>>;

[[nodiscard]] std::expected<ImportedSubmeshes, VkResult>
importObjectMesh(SceneLoadContext& c, const aether::MeshDesc& m, MicromapGroups& ommForGroup) {
    std::vector<LoadedSubmesh> subs;
    if (m.objPath.empty()) {
        core::Logger::warn("SceneLoader: mesh '{}' has empty path — skipping", m.name);
        return std::nullopt;
    }
    // The import holds every vertex of the OBJ on the host before the upload.
    if (!hostCommitAboveFloor("mesh '" + m.name + "'")) {
        return std::unexpected(VK_ERROR_OUT_OF_HOST_MEMORY);
    }
    auto groups = c.reader.readObj(resolveAsset(c, m.objPath));
    if (!groups) {
        core::Logger::error("SceneLoader: cannot open mesh '{}'", m.objPath);
        return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
    }
    for (const aether::MeshGroup& g : *groups) {
        if (g.mesh.empty()) {
            continue;
        }
        const std::string debugName = m.name + "." + g.name;
        MeshData hmesh = toHarmoniaMesh(g.mesh);
        hmesh.bounds = toHarmoniaBounds(m.bounds);
        const MeshOpacity opacity{
            .alphaTested = isAlphaTested(c, m.name, g.name, g.materialName),
            // Opacity micromaps are addressed by the `o` / `g` name only.
            .micromap = ommForGroup[g.name],
        };
        const std::uint32_t idx = c.scene.addMesh(c.ctx, c.pool, std::move(hmesh), opacity, debugName);
        if (idx == std::numeric_limits<std::uint32_t>::max()) {
            core::Logger::error("SceneLoader: failed to upload mesh '{}'", debugName);
            return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
        }
        subs.push_back({idx, g.name, g.materialName, g.mesh.vertices.size()});
    }
    return subs;
}

[[nodiscard]] std::expected<ImportedSubmeshes, VkResult> importBoxMesh(SceneLoadContext& c, const aether::MeshDesc& m) {
    std::vector<LoadedSubmesh> subs;
    if (m.boxHalf == sm::float3{0.0f, 0.0f, 0.0f}) {
        core::Logger::warn("SceneLoader: box '{}' has zero half-extents — skipping", m.name);
        return std::nullopt;
    }
    MeshData mesh = harmonia::scene::ProceduralGeometry::makeBox(m.boxHalf); // object space, no bake
    const std::size_t vertexCount = mesh.vertices.size();
    const std::uint32_t idx = c.scene.addMesh(
        c.ctx, c.pool, std::move(mesh), MeshOpacity{.alphaTested = isAlphaTested(c, m.name, "", "")}, m.name);
    if (idx == std::numeric_limits<std::uint32_t>::max()) {
        core::Logger::error("SceneLoader: failed to upload box '{}'", m.name);
        return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
    }
    subs.push_back({idx, "", "", vertexCount});
    return subs;
}

[[nodiscard]] std::expected<ImportedSubmeshes, VkResult> importSphereMesh(SceneLoadContext& c,
                                                                          const aether::MeshDesc& m) {
    std::vector<LoadedSubmesh> subs;
    if (m.sphereRadius <= 0.0f) {
        core::Logger::warn("SceneLoader: sphere '{}' has radius ≤ 0 — skipping", m.name);
        return std::nullopt;
    }
    const std::uint32_t idx = c.scene.addSphereMesh(c.ctx, c.pool, m.sphereRadius, m.name);
    if (idx == std::numeric_limits<std::uint32_t>::max()) {
        core::Logger::error("SceneLoader: failed to upload sphere '{}'", m.name);
        return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
    }
    // Procedural tessellation counts are renderer-side (Hyperion: analytic AABB
    // BLAS, Theia: tessellated) - they carry NO coverage entry, so a [[skin]]
    // over a sphere kind is rejected below with an explicit message.
    subs.push_back({idx, "", "", 0});
    return subs;
}

// ── Meshes: import each declared mesh ONCE (object space) ─────────
// Records, per declared mesh name, the registered sub-mesh indices (+ OBJ
// group names for material resolution). Instances reference these.
// nullopt = the import arm warned and skipped the mesh.
[[nodiscard]] std::expected<ImportedSubmeshes, VkResult> importMesh(SceneLoadContext& c, const aether::MeshDesc& m) {
    auto ommForGroup = resolveMicromaps(c, m);
    if (!ommForGroup) {
        return std::unexpected(ommForGroup.error());
    }

    std::expected<ImportedSubmeshes, VkResult> arm;
    switch (m.kind) {
    case aether::MeshDesc::Kind::Object:
        arm = importObjectMesh(c, m, *ommForGroup);
        break;
    case aether::MeshDesc::Kind::Box:
        arm = importBoxMesh(c, m);
        break;
    case aether::MeshDesc::Kind::Sphere:
        arm = importSphereMesh(c, m);
        break;
    }
    if (!arm) {
        return std::unexpected(arm.error());
    }
    if (!*arm) {
        return std::nullopt; // import arm warned and skipped
    }
    std::vector<LoadedSubmesh> subs = std::move(**arm);
    if (subs.empty()) {
        core::Logger::warn("SceneLoader: mesh '{}' produced no geometry — skipping", m.name);
    }
    return subs;
}

// ── Instances: place a mesh with a transform + material ──────────

/// Resolve the material of one sub-mesh of one instance. The most specific
/// binding wins: the sub-mesh's `usemtl` label, then its `o`/`g` name, then the
/// whole-mesh material. (A Blender multi-material export names every sub-mesh
/// after its object - only the `usemtl` label tells them apart.)
[[nodiscard]] std::string resolveSubmeshMaterial(const aether::InstanceDesc& inst, const LoadedSubmesh& sub) {
    if (!sub.materialName.empty()) {
        if (const auto it = inst.groupMaterials.find(sub.materialName); it != inst.groupMaterials.end()) {
            return it->second;
        }
    }
    if (!sub.groupName.empty()) {
        if (const auto it = inst.groupMaterials.find(sub.groupName); it != inst.groupMaterials.end()) {
            return it->second;
        }
    }
    return inst.materialName;
}

/// A per-sub-mesh material key that names no sub-mesh label is silently ignored
/// - the sub-mesh falls back to the whole-mesh material, which is exactly how a
/// broken material split stays invisible. Diagnose it, once per mesh + key.
void warnUnmatchedGroupMaterials(SceneLoadContext& c,
                                 const aether::InstanceDesc& inst,
                                 const std::vector<LoadedSubmesh>& submeshes) {
    for (const auto& [key, matName] : inst.groupMaterials) {
        if (!c.unmatchedGroupKeys.insert(inst.meshName + '\0' + key).second) {
            continue;
        }
        const bool matches = std::any_of(submeshes.begin(), submeshes.end(), [&key](const LoadedSubmesh& sub) {
            return sub.groupName == key || sub.materialName == key;
        });
        if (!matches) {
            core::Logger::warn("SceneLoader: material key '{}' of mesh '{}' names no OBJ group or usemtl - ignored",
                               key,
                               inst.meshName);
        }
    }
}

std::expected<void, VkResult> placeInstances(SceneLoadContext& c, const aether::SceneDesc& desc) {
    // ── Instances: place a mesh with a transform + material ───────────────────
    // The sceneInstance → descInstance mapping is recorded here (one desc
    // instance may expand into several scene instances — one per submesh), so
    // animation evaluation can stamp the right desc TRS onto the right scene
    // instance later (SceneBase::setAnimationTime).
    for (std::size_t descIndex = 0; descIndex < desc.instances.size(); ++descIndex) {
        const aether::InstanceDesc& inst = desc.instances[descIndex];
        auto it = c.meshSubmeshes.find(inst.meshName);
        if (it == c.meshSubmeshes.end()) {
            core::Logger::warn("SceneLoader: instance references unknown mesh '{}' — skipping", inst.meshName);
            continue;
        }
        const Transform transform = toTransform(inst);
        warnUnmatchedGroupMaterials(c, inst, it->second);

        for (const LoadedSubmesh& sub : it->second) {
            const std::string matName = resolveSubmeshMaterial(inst, sub);
            if (inst.matte && materialIsAlphaTested(c.lib, matName)) {
                core::Logger::error("SceneLoader: matte instance '{}' with material '{}' has partial opacity; only "
                                    "opaque holdouts are supported",
                                    inst.meshName,
                                    matName);
                return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
            }

            if (auto textures = loadMaterialTextures(c, matName); !textures) {
                return std::unexpected(textures.error());
            }
            const std::uint32_t matIdx = c.scene.addMaterial(c.lib.getOrDefault(matName));
            if (c.scene.addInstance(sub.meshIndex, transform, matIdx, inst.matte) ==
                std::numeric_limits<std::uint32_t>::max()) {
                core::Logger::error("SceneLoader: failed to place instance of mesh '{}'", inst.meshName);
                return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
            }
            c.instanceMapping.push_back(static_cast<std::uint32_t>(descIndex));
        }
    }

    return {};
}

} // namespace

Transform toTransform(const aether::InstanceDesc& inst) {
    return Transform{.translation = inst.translation, .rotation = inst.rotation, .scale = inst.scale};
}

std::vector<std::unique_ptr<Light>> makeLights(const aether::SceneDesc& desc,
                                               utils::ColorSpace::WorkingColorSpace workingSpace) {
    // The declared linear space of the light color (the parser validated the
    // token) against the working space, on the material colors' path.
    const auto toWorking = [workingSpace](const aether::LightDesc& light) {
        const auto source = utils::ColorSpace::parseWorkingColorSpace(light.colorSpace);
        return utils::ColorSpace::convertLinearRgb(light.color, *source, workingSpace);
    };
    const auto unitOf = [](aether::LightDesc::Unit unit) {
        return unit == aether::LightDesc::Unit::Lumen ? IntensityUnit::Lumen : IntensityUnit::Candela;
    };

    std::vector<std::unique_ptr<Light>> lights;
    lights.reserve(desc.lights.size());
    for (const aether::LightDesc& descLight : desc.lights) {
        std::unique_ptr<Light> light;
        switch (descLight.type) {
        case aether::LightDesc::Type::Point: {
            auto point = std::make_unique<PointLight>();
            point->position = descLight.translation;
            point->intensity = descLight.intensity;
            point->unit = unitOf(descLight.unit);
            point->range = descLight.range;
            light = std::move(point);
            break;
        }
        case aether::LightDesc::Type::Spot: {
            auto spot = std::make_unique<SpotLight>();
            spot->position = descLight.translation;
            spot->direction = descLight.rotation * sm::float3{0.0f, 0.0f, -1.0f};
            spot->intensity = descLight.intensity;
            spot->unit = unitOf(descLight.unit);
            spot->innerAngleDeg = descLight.innerAngle;
            spot->outerAngleDeg = descLight.outerAngle;
            spot->range = descLight.range;
            light = std::move(spot);
            break;
        }
        case aether::LightDesc::Type::Rect: {
            auto rect = std::make_unique<RectLight>();
            rect->position = descLight.translation;
            rect->direction = descLight.rotation * sm::float3{0.0f, 0.0f, -1.0f};
            // In-plane orientation: the light's local X axis is the half-width axis.
            rect->tangent = descLight.rotation * sm::float3{1.0f, 0.0f, 0.0f};
            rect->luminance = descLight.intensity;
            rect->halfWidth = descLight.halfWidth;
            rect->halfHeight = descLight.halfHeight;
            light = std::move(rect);
            break;
        }
        case aether::LightDesc::Type::Directional: {
            auto sun = std::make_unique<DirectionalLight>();
            sun->direction = descLight.rotation * sm::float3{0.0f, 0.0f, -1.0f};
            sun->illuminance = descLight.intensity;
            light = std::move(sun);
            break;
        }
        }
        light->name = descLight.name;
        light->color = toWorking(descLight);
        lights.push_back(std::move(light));
    }
    return lights;
}

std::expected<SceneLoader::SceneConfig, VkResult> SceneLoader::load(const std::filesystem::path& sceneFile,
                                                                    const std::filesystem::path& assetsDir,
                                                                    ISceneBuilder& scene,
                                                                    const DeviceContext& ctx,
                                                                    const core::CommandPool& pool,
                                                                    bool materialMipChain,
                                                                    const scene_reader::ISceneReader& reader) {
    // Parsing is the reader's - SceneLoader only resolves and uploads.
    std::optional<aether::SceneDesc> desc = reader.readScene(sceneFile);
    if (!desc) {
        core::Logger::error("SceneLoader: cannot open '{}'", sceneFile.string());
        return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
    }

    SceneConfig cfg{};
    parseRenderStageToggles(sceneFile, cfg);
    SceneLoadContext c{assetsDir, sceneFile.parent_path(), ctx, pool, scene, cfg, reader};
    c.materialMipChain = materialMipChain;

    if (auto workingSpace = applyWorkingColorSpace(*desc, sceneFile, cfg); !workingSpace) {
        return std::unexpected(workingSpace.error());
    }
    if (auto materials = loadMaterialLibraries(*desc, sceneFile.parent_path(), assetsDir, cfg, c.lib, reader);
        !materials) {
        return std::unexpected(materials.error());
    }
    // The per-map texture metadata (UV transform, projection) of every loaded material: the scene
    // holds the table and uploads it in build(). A builder that cannot hold it refuses a scene
    // that uses it here, before anything is rendered with a table that does not exist.
    if (const std::span<const GpuTextureMeta> rows = c.lib.textureMetadata(); !rows.empty()) {
        std::vector<GpuTextureMeta> ownedRows{rows.begin(), rows.end()};
        if (!scene.attachTextureMetadata(std::move(ownedRows))) {
            core::Logger::error(
                "SceneLoader: scene '{}' uses per-map texture metadata ({} material(s) with a UV "
                "transform or a projection) but the scene builder cannot hold the texture-metadata table",
                sceneFile.string(),
                rows.size() / kMaterialTextureSlots);
            return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
        }
    }
    applyRenderSettings(*desc, cfg);
    applyCamera(desc->camera, cfg);
    // Camera-presence contract (owner ruling 2026-11-20, Theia/PLAN "CAMERA
    // PRESENCE CONTRACT"): a scene without a camera placement is INVALID - it is
    // engine behaviour, decided ONCE here for both renderers, because Hyperion's
    // private Cornell fallback and Theia's keep-internal-defaults path were exactly
    // the class of silent divergence the cross-renderer audit keeps finding. The
    // Aether FORMAT stays permissive (camera-less fixtures remain valid for its
    // parser/tests); the loader refuses to hand a camera-less scene to a renderer.
    // Static pos AND at are required: SceneConfig documents them as the load-time
    // preview every consumer builds from (node cameras re-place on top of it), and
    // both renderers' camera assembly dereferences them. Mirrors the H-05 guard:
    // precise diagnostic, then abort - never a default view.
    if (!(cfg.cameraPos && cfg.cameraAt)) {
        core::Logger::error("SceneLoader: '{}' has no camera placement - [camera] needs translate AND "
                            "rotation (inline, or via a resolvable preset reference)",
                            sceneFile.string());
        return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
    }
    computeAlphaTested(c, *desc);

    // Per-declared-mesh imported vertex totals (ANI4): a [[skin]]'s per-vertex
    // weights span the mesh's sub-mesh concatenation in import order.
    std::unordered_map<std::string, std::size_t> meshVertexCounts;
    meshVertexCounts.reserve(desc->meshes.size());
    for (const aether::MeshDesc& m : desc->meshes) {
        auto subs = importMesh(c, m);
        if (!subs) {
            return std::unexpected(subs.error());
        }
        if (!*subs || (*subs)->empty()) {
            continue; // importMesh already warned
        }
        std::size_t total = 0;
        for (const LoadedSubmesh& sub : **subs) {
            total += sub.vertexCount;
        }
        meshVertexCounts.emplace(m.name, total);
        c.meshSubmeshes.emplace(m.name, std::move(**subs));
    }

    // ANI4: bind skin coverage to what was actually imported - the parser
    // validated everything except the vertex counts, which only the import
    // knows. Procedural sphere meshes carry no stable count (renderer-defined
    // tessellation) and are rejected explicitly.
    if (!desc->skins.empty()) {
        std::unordered_map<std::string, aether::MeshDesc::Kind> kinds;
        kinds.reserve(desc->meshes.size());
        for (const aether::MeshDesc& m : desc->meshes) {
            kinds.emplace(m.name, m.kind);
        }
        for (const aether::SkinDesc& skin : desc->skins) {
            for (const aether::NodeDesc& node : desc->nodes) {
                if (node.id == skin.nodeId && kinds.contains(node.meshName) &&
                    kinds.at(node.meshName) == aether::MeshDesc::Kind::Sphere) {
                    core::Logger::error("SceneLoader: skin '{}' references procedural sphere mesh '{}' - "
                                        "unsupported (skin object/box meshes)",
                                        skin.nodeId,
                                        node.meshName);
                    return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
                }
            }
        }
        std::string skinError;
        if (!reader.validateSkinVertexCounts(*desc, meshVertexCounts, &skinError)) {
            core::Logger::error("SceneLoader: {}", skinError);
            return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
        }
        // Mark the covered meshes dynamic BEFORE build() constructs their BLASes
        // (SceneBase::build runs after load) so they build with ALLOW_UPDATE.
        std::unordered_map<std::string, std::size_t> nodeIndexById;
        nodeIndexById.reserve(desc->nodes.size());
        for (std::size_t i = 0; i < desc->nodes.size(); ++i) {
            nodeIndexById.emplace(desc->nodes[i].id, i);
        }
        for (std::size_t skinIdx = 0; skinIdx < desc->skins.size(); ++skinIdx) {
            const aether::SkinDesc& skin = desc->skins[skinIdx];
            const auto nodeIt = nodeIndexById.find(skin.nodeId);
            if (nodeIt == nodeIndexById.end()) {
                continue; // parser-validated; defensive
            }
            const auto subIt = c.meshSubmeshes.find(desc->nodes[nodeIt->second].meshName);
            if (subIt == c.meshSubmeshes.end()) {
                continue;
            }
            // The skin's rows span the covered sub-meshes in import order -
            // accumulate the within-skin row offset as the binding is recorded.
            std::uint32_t rowOffset = 0;
            for (const LoadedSubmesh& sub : subIt->second) {
                scene.markMeshDynamic(sub.meshIndex);
                scene.bindSkinMesh(sub.meshIndex,
                                   static_cast<std::uint32_t>(skinIdx),
                                   rowOffset,
                                   static_cast<std::uint32_t>(sub.vertexCount));
                rowOffset += static_cast<std::uint32_t>(sub.vertexCount);
            }
        }
    }

    // ANI5: bind morph coverage to what was actually imported - the parser
    // validated everything except the vertex COUNTS, which only the import
    // knows (sphere meshes were already rejected at parse). Covered meshes are
    // marked dynamic BEFORE build() constructs their BLASes (ALLOW_UPDATE).
    if (!desc->morphs.empty()) {
        std::string morphError;
        if (!reader.validateMorphVertexCounts(*desc, meshVertexCounts, &morphError)) {
            core::Logger::error("SceneLoader: {}", morphError);
            return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
        }
        // One pass over the declared meshes that carry morphs (first-appearance
        // order over desc.morphs); SceneBase groups the targets the same way.
        std::unordered_map<std::string, bool> seenMorphMesh;
        seenMorphMesh.reserve(desc->morphs.size());
        for (const aether::MorphTarget& morph : desc->morphs) {
            if (!seenMorphMesh.emplace(morph.meshName, true).second) {
                continue; // already bound this declared mesh
            }
            const auto subIt = c.meshSubmeshes.find(morph.meshName);
            if (subIt == c.meshSubmeshes.end()) {
                continue; // validator failed unimported meshes above
            }
            // The target deltas span the declared mesh's sub-mesh concatenation
            // in import order - accumulate the within-mesh vertex offset.
            std::uint32_t vertexOffset = 0;
            for (const LoadedSubmesh& sub : subIt->second) {
                scene.markMeshDynamic(sub.meshIndex);
                scene.bindMorphMesh(
                    sub.meshIndex, morph.meshName, vertexOffset, static_cast<std::uint32_t>(sub.vertexCount));
                vertexOffset += static_cast<std::uint32_t>(sub.vertexCount);
            }
        }
    }

    if (auto placed = placeInstances(c, *desc); !placed) {
        return std::unexpected(placed.error());
    }

    // Analytic lights (`[[light]]`): world-space, no assets to resolve. A
    // builder without light storage is an error, never a silently dropped
    // light. Light-free scenes make no call here.
    for (std::unique_ptr<Light>& light : makeLights(*desc, cfg.workingColorSpace)) {
        if (scene.addLight(std::move(light)) == std::numeric_limits<std::uint32_t>::max()) {
            core::Logger::error("SceneLoader: scene '{}' declares lights but the scene builder has no light storage",
                                sceneFile.string());
            return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
        }
    }

    // ANI2 seam: animated, skinned OR morphed scenes keep their parsed source
    // in the scene, so the consumer can evaluate tracks per frame
    // (SceneBase::setAnimationTime) and stamp the resolved TRS back onto the
    // scene instances via the recorded sceneInstance -> descInstance mapping;
    // ANI4 adds the skin poses (SceneBase::evaluateSkins) and ANI5 the morph
    // weights (SceneBase::evaluateMorphWeights) - both bindings need the source
    // even without [[animation]] tracks. Animation/skin/morph-free: nothing held.
    if (!desc->animations.empty() || !desc->skins.empty() || !desc->morphs.empty()) {
        scene.attachAnimation(std::move(*desc), c.instanceMapping);
    }

    if (cfg.envMapFile) {
        cfg.envMapFile = resolveAsset(sceneFile.parent_path(), assetsDir, *cfg.envMapFile);
    }

    core::Logger::info("SceneLoader: loaded '{}'", sceneFile.filename().string());
    return cfg;
}

} // namespace harmonia::scene
