#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

// The reader layer on purpose: a test may include it (the seam gate scopes src/ only) to check
// the engine's reader port against the Aether functions it mirrors, one call for one call.
#include "aether/format/MaterialLibrary.hpp"
#include "aether/format/Morphing.hpp"
#include "aether/format/ObjImporter.hpp"
#include "aether/format/OmmImporter.hpp"
#include "aether/format/SceneAnimator.hpp"
#include "aether/format/SceneParser.hpp"
#include "aether/format/Skinning.hpp"
#include "harmonia/scene/SceneBase.hpp"
#include "harmonia/scene_reader/AetherSceneReader.hpp"
#include "harmonia/scene_reader/ISceneEvaluation.hpp"
#include "harmonia/scene_reader/ISceneReader.hpp"

// Differential receipts of the reader port (Harmonia PLAN.md, "Architecture seams", S2): for
// the fixture scenes and materials of the Aether assets, every method of AetherSceneReader
// returns exactly what the direct Aether call returns - one error case per reader method, with
// the identical error text where the function reports one - and a SceneBase built with a
// recording ISceneEvaluation routes every evaluation through it. aether::types has no
// operator== for its aggregates, so the comparisons below walk every member; the member lists
// are the complete member lists of the types of Aether v1.3.0-pre-alpha (an omitted member
// would weaken a receipt).

namespace {

// ── fixtures ────────────────────────────────────────────────────────────────

[[nodiscard]] std::filesystem::path assetsDir() {
    return {AETHER_ASSETS_DIR};
}

/// A scratch directory with hand-written error fixtures, removed when it goes out of scope.
class ScratchDir {
  public:
    ScratchDir() {
        m_dir = std::filesystem::temp_directory_path() / "harmonia_scene_reader_receipts";
        std::error_code ec;
        std::filesystem::remove_all(m_dir, ec);
        std::filesystem::create_directories(m_dir, ec);
    }
    ~ScratchDir() {
        std::error_code ec;
        std::filesystem::remove_all(m_dir, ec);
    }
    ScratchDir(const ScratchDir&) = delete;
    ScratchDir& operator=(const ScratchDir&) = delete;

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return m_dir; }

    /// Writes @p text to @p name under the directory and returns the file's path.
    [[nodiscard]] std::filesystem::path write(std::string_view name, std::string_view text) const {
        const std::filesystem::path file = m_dir / name;
        std::ofstream(file, std::ios::binary) << text;
        return file;
    }

  private:
    std::filesystem::path m_dir;
};

// ── exact comparison of the description types ──────────────────────────────

/// Anything with an operator==: the scalars, the strings, the enums, the slang-math vectors.
template <typename T> [[nodiscard]] bool same(const T& a, const T& b) {
    return a == b;
}

// The aggregates of aether::types, declared before the container overloads and the member-wise
// walker below so that every dependent call sees every overload.
[[nodiscard]] bool same(const aether::TextureRef& a, const aether::TextureRef& b);
[[nodiscard]] bool same(const aether::MaterialDesc& a, const aether::MaterialDesc& b);
[[nodiscard]] bool same(const aether::Vertex& a, const aether::Vertex& b);
[[nodiscard]] bool same(const aether::MeshData& a, const aether::MeshData& b);
[[nodiscard]] bool same(const aether::MeshGroup& a, const aether::MeshGroup& b);
[[nodiscard]] bool same(const aether::OpacityMicromapUsage& a, const aether::OpacityMicromapUsage& b);
[[nodiscard]] bool same(const aether::OpacityMicromapTriangle& a, const aether::OpacityMicromapTriangle& b);
[[nodiscard]] bool same(const aether::OpacityMicromapGroup& a, const aether::OpacityMicromapGroup& b);
[[nodiscard]] bool same(const aether::OpacityMicromapData& a, const aether::OpacityMicromapData& b);
[[nodiscard]] bool same(const aether::Aabb& a, const aether::Aabb& b);
[[nodiscard]] bool same(const aether::CameraDesc& a, const aether::CameraDesc& b);
[[nodiscard]] bool same(const aether::MeshDesc& a, const aether::MeshDesc& b);
[[nodiscard]] bool same(const aether::InstanceDesc& a, const aether::InstanceDesc& b);
[[nodiscard]] bool same(const aether::NodeDesc& a, const aether::NodeDesc& b);
[[nodiscard]] bool same(const aether::SkinDesc& a, const aether::SkinDesc& b);
[[nodiscard]] bool same(const aether::MorphTarget& a, const aether::MorphTarget& b);
[[nodiscard]] bool same(const aether::AnimationTrack& a, const aether::AnimationTrack& b);
[[nodiscard]] bool same(const aether::LinkBounds& a, const aether::LinkBounds& b);
[[nodiscard]] bool same(const aether::LinkMeta& a, const aether::LinkMeta& b);
[[nodiscard]] bool same(const aether::SceneMeta& a, const aether::SceneMeta& b);
[[nodiscard]] bool same(const aether::LightDesc& a, const aether::LightDesc& b);
[[nodiscard]] bool same(const aether::RenderStagesDesc& a, const aether::RenderStagesDesc& b);
[[nodiscard]] bool same(const aether::SceneDesc& a, const aether::SceneDesc& b);
[[nodiscard]] bool same(const aether::SkinPose& a, const aether::SkinPose& b);

template <typename T> [[nodiscard]] bool same(const std::vector<T>& a, const std::vector<T>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!same(a[i], b[i])) {
            return false;
        }
    }
    return true;
}

template <typename K, typename V> [[nodiscard]] bool same(const std::map<K, V>& a, const std::map<K, V>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (const auto& [key, value] : a) {
        const auto it = b.find(key);
        if (it == b.end() || !same(value, it->second)) {
            return false;
        }
    }
    return true;
}

template <typename K, typename V>
[[nodiscard]] bool same(const std::unordered_map<K, V>& a, const std::unordered_map<K, V>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (const auto& [key, value] : a) {
        const auto it = b.find(key);
        if (it == b.end() || !same(value, it->second)) {
            return false;
        }
    }
    return true;
}

template <typename T> [[nodiscard]] bool same(const std::optional<T>& a, const std::optional<T>& b) {
    return a.has_value() == b.has_value() && (!a.has_value() || same(*a, *b));
}

/// Every member of two aggregates, compared pairwise; true when none differs.
template <typename S, typename... Members> [[nodiscard]] bool sameMembers(const S& a, const S& b, Members... members) {
    const auto member = [&](const auto& x, const auto& y) { return same(x, y); };
    return (member(a.*members, b.*members) && ...);
}

bool same(const aether::TextureRef& a, const aether::TextureRef& b) {
    return sameMembers(a,
                       b,
                       &aether::TextureRef::path,
                       &aether::TextureRef::colorSpace,
                       &aether::TextureRef::uvScale,
                       &aether::TextureRef::uvRotation,
                       &aether::TextureRef::uvTranslation,
                       &aether::TextureRef::wrapU,
                       &aether::TextureRef::wrapV,
                       &aether::TextureRef::filter,
                       &aether::TextureRef::projection);
}

bool same(const aether::MaterialDesc& a, const aether::MaterialDesc& b) {
    return sameMembers(a,
                       b,
                       &aether::MaterialDesc::base_color,
                       &aether::MaterialDesc::base_weight,
                       &aether::MaterialDesc::base_metalness,
                       &aether::MaterialDesc::base_diffuse_roughness,
                       &aether::MaterialDesc::specular_color,
                       &aether::MaterialDesc::specular_weight,
                       &aether::MaterialDesc::specular_roughness,
                       &aether::MaterialDesc::specular_roughness_anisotropy,
                       &aether::MaterialDesc::specular_ior,
                       &aether::MaterialDesc::transmission_weight,
                       &aether::MaterialDesc::transmission_color,
                       &aether::MaterialDesc::transmission_depth,
                       &aether::MaterialDesc::transmission_scatter,
                       &aether::MaterialDesc::transmission_scatter_anisotropy,
                       &aether::MaterialDesc::transmission_dispersion_scale,
                       &aether::MaterialDesc::transmission_dispersion_abbe_number,
                       &aether::MaterialDesc::coat_weight,
                       &aether::MaterialDesc::coat_color,
                       &aether::MaterialDesc::coat_roughness,
                       &aether::MaterialDesc::coat_roughness_anisotropy,
                       &aether::MaterialDesc::coat_ior,
                       &aether::MaterialDesc::coat_darkening,
                       &aether::MaterialDesc::fuzz_weight,
                       &aether::MaterialDesc::fuzz_color,
                       &aether::MaterialDesc::fuzz_roughness,
                       &aether::MaterialDesc::thin_film_weight,
                       &aether::MaterialDesc::thin_film_thickness,
                       &aether::MaterialDesc::thin_film_ior,
                       &aether::MaterialDesc::emission_color,
                       &aether::MaterialDesc::emission_luminance,
                       &aether::MaterialDesc::subsurface_weight,
                       &aether::MaterialDesc::subsurface_color,
                       &aether::MaterialDesc::subsurface_radius,
                       &aether::MaterialDesc::subsurface_radius_scale,
                       &aether::MaterialDesc::subsurface_scatter_anisotropy,
                       &aether::MaterialDesc::geometry_opacity,
                       &aether::MaterialDesc::geometry_thin_walled,
                       &aether::MaterialDesc::geometry_normal,
                       &aether::MaterialDesc::geometry_tangent,
                       &aether::MaterialDesc::geometry_coat_normal,
                       &aether::MaterialDesc::geometry_coat_tangent,
                       &aether::MaterialDesc::model,
                       &aether::MaterialDesc::description,
                       &aether::MaterialDesc::tags,
                       &aether::MaterialDesc::inputColorSpace,
                       &aether::MaterialDesc::map_base_color,
                       &aether::MaterialDesc::map_geometry_normal,
                       &aether::MaterialDesc::map_orm,
                       &aether::MaterialDesc::map_specular_roughness,
                       &aether::MaterialDesc::map_base_metalness,
                       &aether::MaterialDesc::map_emission_color,
                       &aether::MaterialDesc::map_geometry_coat_normal,
                       &aether::MaterialDesc::map_geometry_tangent,
                       &aether::MaterialDesc::map_geometry_coat_tangent,
                       &aether::MaterialDesc::map_geometry_opacity,
                       &aether::MaterialDesc::map_coat_weight,
                       &aether::MaterialDesc::map_transmission_weight,
                       &aether::MaterialDesc::map_subsurface_color,
                       &aether::MaterialDesc::map_subsurface_weight,
                       &aether::MaterialDesc::map_transmission_color,
                       &aether::MaterialDesc::map_transmission_scatter,
                       &aether::MaterialDesc::map_emission_luminance,
                       &aether::MaterialDesc::map_fuzz_weight,
                       &aether::MaterialDesc::map_base_weight,
                       &aether::MaterialDesc::map_base_diffuse_roughness,
                       &aether::MaterialDesc::map_specular_weight,
                       &aether::MaterialDesc::map_specular_color,
                       &aether::MaterialDesc::map_specular_roughness_anisotropy,
                       &aether::MaterialDesc::map_specular_ior,
                       &aether::MaterialDesc::map_transmission_depth,
                       &aether::MaterialDesc::map_transmission_scatter_anisotropy,
                       &aether::MaterialDesc::map_transmission_dispersion_scale,
                       &aether::MaterialDesc::map_transmission_dispersion_abbe_number,
                       &aether::MaterialDesc::map_subsurface_radius,
                       &aether::MaterialDesc::map_subsurface_radius_scale,
                       &aether::MaterialDesc::map_subsurface_scatter_anisotropy,
                       &aether::MaterialDesc::map_coat_color,
                       &aether::MaterialDesc::map_coat_roughness,
                       &aether::MaterialDesc::map_coat_roughness_anisotropy,
                       &aether::MaterialDesc::map_coat_ior,
                       &aether::MaterialDesc::map_coat_darkening,
                       &aether::MaterialDesc::map_fuzz_color,
                       &aether::MaterialDesc::map_fuzz_roughness,
                       &aether::MaterialDesc::map_thin_film_weight,
                       &aether::MaterialDesc::map_thin_film_thickness,
                       &aether::MaterialDesc::map_thin_film_ior);
}

bool same(const aether::Vertex& a, const aether::Vertex& b) {
    return sameMembers(a, b, &aether::Vertex::position, &aether::Vertex::normal, &aether::Vertex::uv);
}

bool same(const aether::MeshData& a, const aether::MeshData& b) {
    return sameMembers(a, b, &aether::MeshData::vertices, &aether::MeshData::indices);
}

bool same(const aether::MeshGroup& a, const aether::MeshGroup& b) {
    return sameMembers(a, b, &aether::MeshGroup::name, &aether::MeshGroup::materialName, &aether::MeshGroup::mesh);
}

bool same(const aether::OpacityMicromapUsage& a, const aether::OpacityMicromapUsage& b) {
    return sameMembers(a,
                       b,
                       &aether::OpacityMicromapUsage::count,
                       &aether::OpacityMicromapUsage::subdivisionLevel,
                       &aether::OpacityMicromapUsage::format);
}

bool same(const aether::OpacityMicromapTriangle& a, const aether::OpacityMicromapTriangle& b) {
    return sameMembers(a,
                       b,
                       &aether::OpacityMicromapTriangle::dataOffset,
                       &aether::OpacityMicromapTriangle::subdivisionLevel,
                       &aether::OpacityMicromapTriangle::format);
}

bool same(const aether::OpacityMicromapGroup& a, const aether::OpacityMicromapGroup& b) {
    return sameMembers(a,
                       b,
                       &aether::OpacityMicromapGroup::name,
                       &aether::OpacityMicromapGroup::sourceMaterial,
                       &aether::OpacityMicromapGroup::triangleCount,
                       &aether::OpacityMicromapGroup::dataBits,
                       &aether::OpacityMicromapGroup::usage,
                       &aether::OpacityMicromapGroup::triangles,
                       &aether::OpacityMicromapGroup::micromapIndices);
}

bool same(const aether::OpacityMicromapData& a, const aether::OpacityMicromapData& b) {
    return sameMembers(a,
                       b,
                       &aether::OpacityMicromapData::groups,
                       &aether::OpacityMicromapData::defaultSubdivisionLevel,
                       &aether::OpacityMicromapData::defaultFormat);
}

bool same(const aether::Aabb& a, const aether::Aabb& b) {
    return sameMembers(a, b, &aether::Aabb::min, &aether::Aabb::max);
}

bool same(const aether::CameraDesc& a, const aether::CameraDesc& b) {
    return sameMembers(a,
                       b,
                       &aether::CameraDesc::translation,
                       &aether::CameraDesc::rotation,
                       &aether::CameraDesc::scale,
                       &aether::CameraDesc::vfov,
                       &aether::CameraDesc::ev100,
                       &aether::CameraDesc::exposureCompensationEv,
                       &aether::CameraDesc::lensRadius,
                       &aether::CameraDesc::focusDistance,
                       &aether::CameraDesc::nodeId);
}

bool same(const aether::MeshDesc& a, const aether::MeshDesc& b) {
    return sameMembers(a,
                       b,
                       &aether::MeshDesc::kind,
                       &aether::MeshDesc::name,
                       &aether::MeshDesc::objPath,
                       &aether::MeshDesc::sphereRadius,
                       &aether::MeshDesc::boxHalf,
                       &aether::MeshDesc::bounds,
                       &aether::MeshDesc::opacityMicromaps);
}

bool same(const aether::InstanceDesc& a, const aether::InstanceDesc& b) {
    return sameMembers(a,
                       b,
                       &aether::InstanceDesc::meshName,
                       &aether::InstanceDesc::translation,
                       &aether::InstanceDesc::rotation,
                       &aether::InstanceDesc::scale,
                       &aether::InstanceDesc::materialName,
                       &aether::InstanceDesc::groupMaterials,
                       &aether::InstanceDesc::matte);
}

bool same(const aether::NodeDesc& a, const aether::NodeDesc& b) {
    return sameMembers(a,
                       b,
                       &aether::NodeDesc::id,
                       &aether::NodeDesc::parent,
                       &aether::NodeDesc::translation,
                       &aether::NodeDesc::rotation,
                       &aether::NodeDesc::scale,
                       &aether::NodeDesc::meshName,
                       &aether::NodeDesc::materialName,
                       &aether::NodeDesc::groupMaterials,
                       &aether::NodeDesc::matte,
                       &aether::NodeDesc::description,
                       &aether::NodeDesc::tags);
}

bool same(const aether::SkinDesc& a, const aether::SkinDesc& b) {
    return sameMembers(a,
                       b,
                       &aether::SkinDesc::nodeId,
                       &aether::SkinDesc::joints,
                       &aether::SkinDesc::inverseBind,
                       &aether::SkinDesc::boneIndices,
                       &aether::SkinDesc::boneWeights,
                       &aether::SkinDesc::blend);
}

bool same(const aether::MorphTarget& a, const aether::MorphTarget& b) {
    return sameMembers(a, b, &aether::MorphTarget::meshName, &aether::MorphTarget::name, &aether::MorphTarget::deltas);
}

bool same(const aether::AnimationTrack& a, const aether::AnimationTrack& b) {
    return sameMembers(a,
                       b,
                       &aether::AnimationTrack::extrapolation,
                       &aether::AnimationTrack::target,
                       &aether::AnimationTrack::nodeIndex,
                       &aether::AnimationTrack::parameter,
                       &aether::AnimationTrack::componentIndex,
                       &aether::AnimationTrack::interpolation,
                       &aether::AnimationTrack::times,
                       &aether::AnimationTrack::values);
}

bool same(const aether::LinkBounds& a, const aether::LinkBounds& b) {
    return sameMembers(a,
                       b,
                       &aether::LinkBounds::min,
                       &aether::LinkBounds::max,
                       &aether::LinkBounds::frame,
                       &aether::LinkBounds::orientation);
}

bool same(const aether::LinkMeta& a, const aether::LinkMeta& b) {
    return sameMembers(a,
                       b,
                       &aether::LinkMeta::kind,
                       &aether::LinkMeta::description,
                       &aether::LinkMeta::bounds,
                       &aether::LinkMeta::triangles,
                       &aether::LinkMeta::groups,
                       &aether::LinkMeta::materials,
                       &aether::LinkMeta::materialDescriptions);
}

bool same(const aether::SceneMeta& a, const aether::SceneMeta& b) {
    return sameMembers(a,
                       b,
                       &aether::SceneMeta::schema,
                       &aether::SceneMeta::version,
                       &aether::SceneMeta::model,
                       &aether::SceneMeta::title,
                       &aether::SceneMeta::description,
                       &aether::SceneMeta::units,
                       &aether::SceneMeta::generator,
                       &aether::SceneMeta::assembly,
                       &aether::SceneMeta::links);
}

bool same(const aether::LightDesc& a, const aether::LightDesc& b) {
    return sameMembers(a,
                       b,
                       &aether::LightDesc::type,
                       &aether::LightDesc::name,
                       &aether::LightDesc::translation,
                       &aether::LightDesc::rotation,
                       &aether::LightDesc::color,
                       &aether::LightDesc::intensity,
                       &aether::LightDesc::unit,
                       &aether::LightDesc::colorSpace,
                       &aether::LightDesc::range,
                       &aether::LightDesc::halfWidth,
                       &aether::LightDesc::halfHeight,
                       &aether::LightDesc::innerAngle,
                       &aether::LightDesc::outerAngle);
}

bool same(const aether::SceneDesc& a, const aether::SceneDesc& b) {
    return sameMembers(a,
                       b,
                       &aether::SceneDesc::camera,
                       &aether::SceneDesc::spp,
                       &aether::SceneDesc::maxDepth,
                       &aether::SceneDesc::envUnitNits,
                       &aether::SceneDesc::envMapFile,
                       &aether::SceneDesc::environmentRotation,
                       &aether::SceneDesc::tonemapper,
                       &aether::SceneDesc::postTonemapRenderer,
                       &aether::SceneDesc::workingColorSpace,
                       &aether::SceneDesc::renderStages,
                       &aether::SceneDesc::hazeDensity,
                       &aether::SceneDesc::hazeHeight,
                       &aether::SceneDesc::meta,
                       &aether::SceneDesc::links,
                       &aether::SceneDesc::mtllibs,
                       &aether::SceneDesc::meshes,
                       &aether::SceneDesc::nodes,
                       &aether::SceneDesc::nodeWorlds,
                       &aether::SceneDesc::animations,
                       &aether::SceneDesc::animationFps,
                       &aether::SceneDesc::instances,
                       &aether::SceneDesc::lights,
                       &aether::SceneDesc::skins,
                       &aether::SceneDesc::morphs,
                       &aether::SceneDesc::morphWeights);
}

bool same(const aether::RenderStagesDesc& a, const aether::RenderStagesDesc& b) {
    return sameMembers(a,
                       b,
                       &aether::RenderStagesDesc::accumulation,
                       &aether::RenderStagesDesc::denoiser,
                       &aether::RenderStagesDesc::tonemapper);
}

bool same(const aether::SkinPose& a, const aether::SkinPose& b) {
    return sameMembers(a, b, &aether::SkinPose::nodeId, &aether::SkinPose::skinMatrices);
}

/// The port's library against the directly loaded one: the same materials, each by name and
/// value, in the loader's own iteration order - the order the engine's material rows follow. The
/// order is checked against the loaded library itself, never against a copy of its map: a copy
/// of a hash map keeps its iteration order on libstdc++ but not on MSVC's STL (its copy
/// constructor re-inserts every element), which is why the port hands the materials over as a
/// sequence.
void expectSameLibrary(const std::vector<std::pair<std::string, aether::MaterialDesc>>& port,
                       const aether::MaterialLibrary& direct) {
    ASSERT_EQ(port.size(), direct.size());
    std::size_t index = 0;
    for (const auto& [name, desc] : direct.materials()) {
        SCOPED_TRACE(name);
        ASSERT_LT(index, port.size());
        EXPECT_EQ(port[index].first, name) << "material #" << index << " in the loader's order";
        EXPECT_TRUE(same(port[index].second, desc)) << "material '" << name << "'";
        ++index;
    }
}

/// A parsed fixture, read through the port and read directly; both must agree before a test
/// builds on it (the readScene receipt).
[[nodiscard]] aether::SceneDesc parsedBoth(const char* sceneFile) {
    const auto port = harmonia::scene_reader::aetherSceneReader().readScene(assetsDir() / sceneFile);
    const auto direct = aether::SceneParser::parse(assetsDir() / sceneFile);
    EXPECT_TRUE(port.has_value()) << sceneFile << " must parse through the port";
    EXPECT_TRUE(direct.has_value()) << sceneFile << " must parse directly";
    if (!port.has_value() || !direct.has_value()) {
        return aether::SceneDesc{};
    }
    EXPECT_TRUE(same(*port, *direct)) << sceneFile;
    return *direct;
}

// ── ISceneReader: files to aether::types ───────────────────────────────────

TEST(SceneReaderPort, ReadSceneIsTheParser) {
    const harmonia::scene_reader::ISceneReader& reader = harmonia::scene_reader::aetherSceneReader();
    for (const char* scene : {"cornell_classic.scene.toml",
                              "camera_orbit.scene.toml",
                              "skinned_orbit.scene.toml",
                              "skinned_dqs.scene.toml",
                              "analytic_lights.scene.toml",
                              "haze.scene.toml",
                              "feature_matrix.scene.toml"}) {
        SCOPED_TRACE(scene);
        const std::filesystem::path file = assetsDir() / scene;
        const auto port = reader.readScene(file);
        const auto direct = aether::SceneParser::parse(file);
        ASSERT_TRUE(port.has_value() && direct.has_value());
        EXPECT_TRUE(same(*port, *direct));

        // The reporting form: the same description, the same (empty) error text.
        std::string portError = "untouched";
        std::string directError = "untouched";
        const auto portReported = reader.readScene(file, &portError);
        const auto directReported = aether::SceneParser::parse(file, &directError);
        ASSERT_TRUE(portReported.has_value() && directReported.has_value());
        EXPECT_TRUE(same(*portReported, *directReported));
        EXPECT_EQ(portError, directError);
        EXPECT_EQ(portError, "untouched") << "a successful parse leaves the error text alone";

        // The assets-directory form on an in-assets scene finds the same description.
        portError = "untouched";
        directError = "untouched";
        const auto portAssets = reader.readScene(file, assetsDir(), &portError);
        const auto directAssets = aether::SceneParser::parse(file, assetsDir(), &directError);
        ASSERT_TRUE(portAssets.has_value() && directAssets.has_value());
        EXPECT_TRUE(same(*portAssets, *directAssets));
        EXPECT_TRUE(same(*portAssets, *port));
        EXPECT_EQ(portError, directError);
        EXPECT_EQ(portError, "untouched");
    }
}

TEST(SceneReaderPort, ReadSceneErrorsAreTheParserErrors) {
    const harmonia::scene_reader::ISceneReader& reader = harmonia::scene_reader::aetherSceneReader();
    ScratchDir scratch;

    // A file that does not exist: no description through either, the same reported reason (the
    // parser's text for it, whatever it is - here the TOML reader's "could not be opened").
    const std::filesystem::path missing = scratch.path() / "missing.scene.toml";
    EXPECT_FALSE(reader.readScene(missing).has_value());
    EXPECT_FALSE(aether::SceneParser::parse(missing).has_value());
    std::string portError = "untouched";
    std::string directError = "untouched";
    EXPECT_FALSE(reader.readScene(missing, &portError).has_value());
    EXPECT_FALSE(aether::SceneParser::parse(missing, &directError).has_value());
    ASSERT_EQ(portError, directError);
    EXPECT_NE(portError, "untouched") << "the parser reports a file it cannot open";
    EXPECT_FALSE(portError.empty());

    // A TOML syntax error and a structural rejection: the parser's reason, verbatim.
    const std::filesystem::path syntax = scratch.write("syntax.scene.toml", "[camera\ntranslate = [0, 0, 0]\n");
    const std::filesystem::path cycle = scratch.write("cycle.scene.toml",
                                                      "[[node]]\nid = \"a\"\nparent = \"b\"\n\n"
                                                      "[[node]]\nid = \"b\"\nparent = \"a\"\n");
    for (const std::filesystem::path& file : {syntax, cycle}) {
        SCOPED_TRACE(file.filename().string());
        EXPECT_FALSE(reader.readScene(file).has_value());
        EXPECT_FALSE(aether::SceneParser::parse(file).has_value());
        portError = "untouched";
        directError = "untouched";
        EXPECT_FALSE(reader.readScene(file, &portError).has_value());
        EXPECT_FALSE(aether::SceneParser::parse(file, &directError).has_value());
        ASSERT_EQ(portError, directError);
        EXPECT_NE(portError, "untouched") << "the parser names the reason";
        EXPECT_FALSE(portError.empty());
    }
    // The syntax error's text is the parser's reason, with its position.
    portError = "untouched";
    directError = "untouched";
    EXPECT_FALSE(reader.readScene(syntax, &portError).has_value());
    EXPECT_FALSE(aether::SceneParser::parse(syntax, &directError).has_value());
    ASSERT_EQ(portError, directError);
    EXPECT_TRUE(portError.starts_with("TOML syntax error: ")) << portError;
}

TEST(SceneReaderPort, ReadSceneWithAssetsDirIsTheParser) {
    const harmonia::scene_reader::ISceneReader& reader = harmonia::scene_reader::aetherSceneReader();
    ScratchDir scratch;
    const std::filesystem::path sceneDir = scratch.path() / "scene";
    const std::filesystem::path assets = scratch.path() / "assets";
    std::filesystem::create_directories(sceneDir / "presets");
    std::filesystem::create_directories(assets / "presets");

    auto writeFile = [](const std::filesystem::path& p, std::string_view text) {
        std::filesystem::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << text;
    };

    // 1. Preset lives only in the assets directory; scene carries inline toggles on top.
    writeFile(assets / "presets" / "stages.render.toml",
              "samples_per_pixel = 64\n"
              "max_depth = 8\n"
              "enable_denoiser_stage = false\n"
              "stages.tonemapper = true\n");
    const std::filesystem::path stageScene = sceneDir / "stages.scene.toml";
    writeFile(stageScene,
              "[render]\n"
              "reference = \"presets/stages.render.toml\"\n"
              "enable_tonemapper_stage = false\n"
              "[post_tonemap]\n"
              "renderer = \"green_screen\"\n");

    std::string portError = "untouched";
    std::string directError = "untouched";
    const auto portAssets = reader.readScene(stageScene, assets, &portError);
    const auto directAssets = aether::SceneParser::parse(stageScene, assets, &directError);
    ASSERT_TRUE(portAssets.has_value() && directAssets.has_value());
    EXPECT_TRUE(same(*portAssets, *directAssets));
    EXPECT_EQ(portError, directError);
    ASSERT_TRUE(portAssets->spp.has_value() && *portAssets->spp == 64U);
    ASSERT_TRUE(portAssets->maxDepth.has_value() && *portAssets->maxDepth == 8U);
    EXPECT_EQ(portAssets->renderStages.accumulation, std::nullopt);
    EXPECT_EQ(portAssets->renderStages.denoiser, std::optional<bool>{false});
    EXPECT_EQ(portAssets->renderStages.tonemapper, std::optional<bool>{false}); // inline flat beats preset stages
    EXPECT_EQ(portAssets->postTonemapRenderer, std::optional<std::string>{"green_screen"});

    // Non-vacuity control: `same` catches a difference in renderStages alone.
    aether::SceneDesc mutated = *portAssets;
    mutated.renderStages.accumulation = true;
    EXPECT_FALSE(same(*portAssets, mutated));

    // Empty assetsDir in the three-argument form is exactly the two-argument overload.
    std::string twoArgPortErr = "untouched";
    std::string twoArgDirectErr = "untouched";
    portError = "untouched";
    directError = "untouched";
    EXPECT_FALSE(reader.readScene(stageScene, std::filesystem::path{}, &portError).has_value());
    EXPECT_FALSE(aether::SceneParser::parse(stageScene, std::filesystem::path{}, &directError).has_value());
    ASSERT_EQ(portError, directError);
    EXPECT_NE(portError.find("presets/stages.render.toml"), std::string::npos) << portError;
    EXPECT_FALSE(reader.readScene(stageScene, &twoArgPortErr).has_value());
    EXPECT_FALSE(aether::SceneParser::parse(stageScene, &twoArgDirectErr).has_value());
    EXPECT_EQ(portError, twoArgPortErr);
    EXPECT_EQ(twoArgPortErr, twoArgDirectErr);

    // 2. Missing reference: port returns nullopt with the parser's exact error text.
    const std::filesystem::path missingScene = sceneDir / "missing.scene.toml";
    writeFile(missingScene, "[render]\nreference = \"presets/absent.render.toml\"\n");
    portError = "untouched";
    directError = "untouched";
    EXPECT_FALSE(reader.readScene(missingScene, assets, &portError).has_value());
    EXPECT_FALSE(aether::SceneParser::parse(missingScene, assets, &directError).has_value());
    ASSERT_EQ(portError, directError);
    EXPECT_NE(portError.find("[render] reference 'presets/absent.render.toml'"), std::string::npos) << portError;
    EXPECT_NE(portError.find(sceneDir.string()), std::string::npos) << portError;
    EXPECT_NE(portError.find(assets.string()), std::string::npos) << portError;

    // 3. Malformed reference: port returns nullopt with the parser's exact error text.
    writeFile(assets / "presets" / "broken.render.toml", "samples_per_pixel = [\n");
    const std::filesystem::path badRefScene = sceneDir / "broken.scene.toml";
    writeFile(badRefScene, "[render]\nreference = \"presets/broken.render.toml\"\n");
    portError = "untouched";
    directError = "untouched";
    EXPECT_FALSE(reader.readScene(badRefScene, assets, &portError).has_value());
    EXPECT_FALSE(aether::SceneParser::parse(badRefScene, assets, &directError).has_value());
    ASSERT_EQ(portError, directError);
    EXPECT_NE(portError.find("is not valid TOML: "), std::string::npos) << portError;
    EXPECT_NE(portError.find("[render] reference 'presets/broken.render.toml'"), std::string::npos) << portError;

    // 4. Reference found in the scene directory without naming assetsDir.
    writeFile(sceneDir / "presets" / "local.render.toml", "samples_per_pixel = 12\nmax_depth = 3\n");
    const std::filesystem::path localScene = sceneDir / "local.scene.toml";
    writeFile(localScene, "[render]\nreference = \"presets/local.render.toml\"\n");
    portError = "untouched";
    directError = "untouched";
    const auto portLocal = reader.readScene(localScene, &portError);
    const auto directLocal = aether::SceneParser::parse(localScene, &directError);
    ASSERT_TRUE(portLocal.has_value() && directLocal.has_value());
    EXPECT_TRUE(same(*portLocal, *directLocal));
    EXPECT_EQ(portError, directError);
    ASSERT_TRUE(portLocal->spp.has_value() && *portLocal->spp == 12U);
    ASSERT_TRUE(portLocal->maxDepth.has_value() && *portLocal->maxDepth == 3U);
}

TEST(SceneReaderPort, ReadObjIsTheImporter) {
    const harmonia::scene_reader::ISceneReader& reader = harmonia::scene_reader::aetherSceneReader();
    for (const char* obj : {"cornell.obj", "SkinnedQuad.obj", "shader_ball.obj", "FeatureCube.obj"}) {
        SCOPED_TRACE(obj);
        const std::filesystem::path file = assetsDir() / obj;
        const auto port = reader.readObj(file);
        const auto direct = aether::ObjImporter::parse(file);
        ASSERT_TRUE(port.has_value() && direct.has_value());
        ASSERT_FALSE(port->empty());
        EXPECT_TRUE(same(*port, *direct));
    }
}

TEST(SceneReaderPort, ReadObjErrorsAreTheImporterErrors) {
    const harmonia::scene_reader::ISceneReader& reader = harmonia::scene_reader::aetherSceneReader();
    ScratchDir scratch;
    // A file that does not open, and a face that references a vertex index the file lacks.
    const std::filesystem::path missing = scratch.path() / "missing.obj";
    EXPECT_FALSE(reader.readObj(missing).has_value());
    EXPECT_FALSE(aether::ObjImporter::parse(missing).has_value());
    const std::filesystem::path badIndex = scratch.write("bad.obj",
                                                         "v 0 0 0\nv 1 0 0\nv 0 1 0\nvn 0 0 1\n"
                                                         "f 1//1 2//1 99//1\n");
    EXPECT_FALSE(reader.readObj(badIndex).has_value());
    EXPECT_FALSE(aether::ObjImporter::parse(badIndex).has_value());
    // Control: the same quad with a valid index reads through both.
    const std::filesystem::path good = scratch.write("good.obj",
                                                     "v 0 0 0\nv 1 0 0\nv 0 1 0\nvn 0 0 1\n"
                                                     "f 1//1 2//1 3//1\n");
    const auto port = reader.readObj(good);
    const auto direct = aether::ObjImporter::parse(good);
    ASSERT_TRUE(port.has_value() && direct.has_value());
    EXPECT_TRUE(same(*port, *direct));
}

TEST(SceneReaderPort, ReadOpacityMicromapIsTheImporter) {
    const harmonia::scene_reader::ISceneReader& reader = harmonia::scene_reader::aetherSceneReader();
    const std::filesystem::path file = assetsDir() / "shaderball_checker_omm.micromap.toml";
    const auto port = reader.readOpacityMicromap(file);
    const auto direct = aether::OmmImporter::parse(file);
    ASSERT_TRUE(port.has_value() && direct.has_value());
    ASSERT_EQ(port->groups.size(), 2U);
    EXPECT_FALSE(port->groups[0].dataBits.empty());
    EXPECT_TRUE(same(*port, *direct));
}

TEST(SceneReaderPort, ReadOpacityMicromapErrorsAreTheImporterErrors) {
    const harmonia::scene_reader::ISceneReader& reader = harmonia::scene_reader::aetherSceneReader();
    ScratchDir scratch;
    const std::filesystem::path asset = assetsDir() / "shaderball_checker_omm.micromap.toml";
    std::string descriptor;
    {
        std::ifstream in(asset, std::ios::binary);
        descriptor.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    ASSERT_FALSE(descriptor.empty());
    // The asset's sidecar next to the scratch descriptors.
    std::error_code ec;
    std::filesystem::copy_file(asset.parent_path() / "shaderball_checker_omm.omm",
                               scratch.path() / "shaderball_checker_omm.omm",
                               std::filesystem::copy_options::overwrite_existing,
                               ec);
    ASSERT_FALSE(ec) << ec.message();

    // A descriptor that does not open.
    const std::filesystem::path missing = scratch.path() / "missing.micromap.toml";
    EXPECT_FALSE(reader.readOpacityMicromap(missing).has_value());
    EXPECT_FALSE(aether::OmmImporter::parse(missing).has_value());
    // A descriptor whose sidecar is missing.
    const std::filesystem::path noSidecar =
        scratch.write("no_sidecar.micromap.toml", "format = \"omm-text/v1\"\n\n[data]\nfile = \"nowhere.omm\"\n");
    EXPECT_FALSE(reader.readOpacityMicromap(noSidecar).has_value());
    EXPECT_FALSE(aether::OmmImporter::parse(noSidecar).has_value());
    // The asset's descriptor naming a group the sidecar lacks (the importer's consistency check).
    constexpr std::string_view kGroupName = "name = \"BaseFoot\"";
    const std::size_t groupName = descriptor.find(kGroupName);
    ASSERT_NE(groupName, std::string::npos);
    std::string driftedText = descriptor;
    driftedText.replace(groupName, kGroupName.size(), "name = \"NoFoot\"");
    const std::filesystem::path drifted = scratch.write("drifted.micromap.toml", driftedText);
    EXPECT_FALSE(reader.readOpacityMicromap(drifted).has_value());
    EXPECT_FALSE(aether::OmmImporter::parse(drifted).has_value());
    // Control: the unmodified descriptor next to the copied sidecar reads through both.
    const std::filesystem::path control = scratch.write("control.micromap.toml", descriptor);
    const auto port = reader.readOpacityMicromap(control);
    const auto direct = aether::OmmImporter::parse(control);
    ASSERT_TRUE(port.has_value() && direct.has_value());
    EXPECT_TRUE(same(*port, *direct));
}

TEST(SceneReaderPort, ReadMaterialLibraryIsTheLoader) {
    const harmonia::scene_reader::ISceneReader& reader = harmonia::scene_reader::aetherSceneReader();
    for (const char* library : {"cornell.materials.toml",
                                "openpbr_advanced.materials.toml",
                                "openpbr_thinfilm.materials.toml",
                                "shaderball_checker.materials.toml",
                                "probe.materials.toml"}) {
        SCOPED_TRACE(library);
        const std::filesystem::path file = assetsDir() / library;
        const auto port = reader.readMaterialLibrary(file);
        ASSERT_TRUE(port.has_value()) << library;
        aether::MaterialLibrary direct;
        ASSERT_TRUE(direct.load(file)) << library;
        ASSERT_FALSE(direct.empty());
        expectSameLibrary(*port, direct);
    }
    // The order really is the loader's: the fixture's first two materials are named in the
    // loader's order, which differs from a plain copy's on a standard library that re-inserts.
    const auto cornell = reader.readMaterialLibrary(assetsDir() / "cornell.materials.toml");
    aether::MaterialLibrary direct;
    ASSERT_TRUE(cornell.has_value());
    ASSERT_TRUE(direct.load(assetsDir() / "cornell.materials.toml"));
    ASSERT_GE(cornell->size(), 2U);
    EXPECT_EQ(cornell->at(0).first, direct.materials().begin()->first);
    EXPECT_EQ(cornell->at(1).first, std::next(direct.materials().begin())->first);
}

TEST(SceneReaderPort, ReadMaterialLibraryErrorsAreTheLoaderErrors) {
    const harmonia::scene_reader::ISceneReader& reader = harmonia::scene_reader::aetherSceneReader();
    ScratchDir scratch;
    for (const std::filesystem::path& file :
         {scratch.path() / "missing.materials.toml",
          scratch.write("malformed.materials.toml", "[White\nbase_color = [1, 1, 1]\n")}) {
        SCOPED_TRACE(file.filename().string());
        EXPECT_FALSE(reader.readMaterialLibrary(file).has_value());
        aether::MaterialLibrary direct;
        EXPECT_FALSE(direct.load(file));
        EXPECT_TRUE(direct.empty());
    }
    // Control: a minimal library reads through both.
    const std::filesystem::path good =
        scratch.write("good.materials.toml", "[White]\nbase_color = [0.9, 0.9, 0.9]\nspecular_roughness = 1.0\n");
    const auto port = reader.readMaterialLibrary(good);
    aether::MaterialLibrary direct;
    ASSERT_TRUE(direct.load(good));
    ASSERT_TRUE(port.has_value());
    expectSameLibrary(*port, direct);
}

TEST(SceneReaderPort, ValidateVertexCountsAreTheValidators) {
    const harmonia::scene_reader::ISceneReader& reader = harmonia::scene_reader::aetherSceneReader();
    const aether::SceneDesc orbit = parsedBoth("skinned_orbit.scene.toml");
    ASSERT_EQ(orbit.skins.size(), 1U);
    ASSERT_EQ(orbit.morphs.size(), 1U);

    // The imported counts of the fixture: one quad, four vertices.
    const std::unordered_map<std::string, std::size_t> imported{{"SkinnedQuad", 4U}};
    const std::unordered_map<std::string, std::size_t> shortByOne{{"SkinnedQuad", 3U}};
    const std::unordered_map<std::string, std::size_t> none;

    std::string portError;
    std::string directError;
    for (const auto& counts : {imported, shortByOne, none}) {
        SCOPED_TRACE(counts.empty() ? "not imported" : std::to_string(counts.begin()->second));
        portError = "untouched";
        directError = "untouched";
        EXPECT_EQ(reader.validateSkinVertexCounts(orbit, counts, &portError),
                  aether::validateSkinVertexCounts(orbit, counts, &directError));
        EXPECT_EQ(portError, directError);
        portError = "untouched";
        directError = "untouched";
        EXPECT_EQ(reader.validateMorphVertexCounts(orbit, counts, &portError),
                  aether::validateMorphVertexCounts(orbit, counts, &directError));
        EXPECT_EQ(portError, directError);
    }
    // The error cases really are errors, naming the skin and the morph as the validators do.
    portError.clear();
    directError.clear();
    EXPECT_FALSE(reader.validateSkinVertexCounts(orbit, shortByOne, &portError));
    EXPECT_FALSE(aether::validateSkinVertexCounts(orbit, shortByOne, &directError));
    EXPECT_EQ(portError, directError);
    EXPECT_NE(portError.find("skin 'SkinnedQuad' covers 4 vertices but mesh 'SkinnedQuad' has 3"), std::string::npos)
        << portError;
    portError.clear();
    directError.clear();
    EXPECT_FALSE(reader.validateMorphVertexCounts(orbit, shortByOne, &portError));
    EXPECT_FALSE(aether::validateMorphVertexCounts(orbit, shortByOne, &directError));
    EXPECT_EQ(portError, directError);
    EXPECT_NE(portError.find("morph 'SkinnedQuad/Smile' covers 4 vertices but mesh 'SkinnedQuad' has 3"),
              std::string::npos)
        << portError;
    portError.clear();
    directError.clear();
    EXPECT_TRUE(reader.validateSkinVertexCounts(orbit, imported, &portError));
    EXPECT_TRUE(aether::validateSkinVertexCounts(orbit, imported, &directError));
    EXPECT_EQ(portError, directError);
    EXPECT_TRUE(reader.validateMorphVertexCounts(orbit, imported, nullptr));
    // A morph-free scene validates vacuously through the port as it does directly.
    const aether::SceneDesc cornell = parsedBoth("cornell_classic.scene.toml");
    EXPECT_TRUE(reader.validateMorphVertexCounts(cornell, none, nullptr));
    EXPECT_TRUE(aether::validateMorphVertexCounts(cornell, none, nullptr));
}

// ── ISceneEvaluation: a description and a time to the state of that instant ──

TEST(SceneEvaluationPort, EvaluateIsTheAnimator) {
    const harmonia::scene_reader::ISceneEvaluation& evaluation = harmonia::scene_reader::aetherSceneReader();
    for (const char* sceneFile :
         {"skinned_orbit.scene.toml", "camera_orbit.scene.toml", "cornell_classic.scene.toml"}) {
        SCOPED_TRACE(sceneFile);
        const aether::SceneDesc source = parsedBoth(sceneFile);
        for (const float seconds : {0.0F, 0.5F, 1.0F, 2.0F, 5.0F}) {
            SCOPED_TRACE(seconds);
            // The returned copy.
            EXPECT_TRUE(same(evaluation.evaluate(source, seconds), aether::SceneAnimator::evaluate(source, seconds)));
            // The reusable output, handed back holding another scene's evaluation.
            aether::SceneDesc portOut = aether::SceneAnimator::evaluate(source, seconds + 0.25F);
            aether::SceneDesc directOut = aether::SceneAnimator::evaluate(source, seconds + 0.25F);
            evaluation.evaluate(source, seconds, portOut);
            aether::SceneAnimator::evaluate(source, seconds, directOut);
            EXPECT_TRUE(same(portOut, directOut));
            EXPECT_TRUE(same(portOut, aether::SceneAnimator::evaluate(source, seconds)))
                << "the reusable-output form equals the returned copy";
        }
        // The input is never modified by either form.
        // A copy, not a reference: comparing `source` with a view of `source` could never catch an in-place edit.
        // NOLINTNEXTLINE(performance-unnecessary-copy-initialization) - the copy IS the oracle.
        const aether::SceneDesc before = source;
        aether::SceneDesc out;
        evaluation.evaluate(source, 1.0F, out);
        aether::SceneAnimator::evaluate(source, 1.0F, out);
        EXPECT_TRUE(same(source, before));
    }
}

TEST(SceneEvaluationPort, EvaluateSkinsIsTheAnimator) {
    const harmonia::scene_reader::ISceneEvaluation& evaluation = harmonia::scene_reader::aetherSceneReader();
    for (const char* sceneFile :
         {"skinned_orbit.scene.toml", "skinned_dqs.scene.toml", "skinned.scene.toml", "skinned_pose.scene.toml"}) {
        SCOPED_TRACE(sceneFile);
        const aether::SceneDesc source = parsedBoth(sceneFile);
        for (const float seconds : {0.0F, 0.5F, 1.0F, 2.0F}) {
            SCOPED_TRACE(seconds);
            aether::SceneDesc portOut = source;
            aether::SceneDesc directOut = source;
            const auto port = evaluation.evaluateSkins(source, seconds, portOut);
            const auto direct = aether::SceneAnimator::evaluateSkins(source, seconds, directOut);
            ASSERT_EQ(port.size(), direct.size());
            EXPECT_FALSE(port.empty()) << "the fixture declares a skin";
            EXPECT_TRUE(same(port, direct));
            EXPECT_TRUE(same(portOut, directOut)) << "the evaluation written into the reusable output";
            EXPECT_EQ(port.size(), source.skins.size());
            for (std::size_t i = 0; i < port.size(); ++i) {
                EXPECT_EQ(port[i].nodeId, source.skins[i].nodeId);
                EXPECT_EQ(port[i].skinMatrices.size(), source.skins[i].joints.size());
            }
        }
    }
}

TEST(SceneEvaluationPort, EvaluateMorphWeightsIsTheAnimator) {
    const harmonia::scene_reader::ISceneEvaluation& evaluation = harmonia::scene_reader::aetherSceneReader();
    for (const char* sceneFile : {"skinned_orbit.scene.toml", "skinned_dqs.scene.toml", "cornell_classic.scene.toml"}) {
        SCOPED_TRACE(sceneFile);
        const aether::SceneDesc source = parsedBoth(sceneFile);
        for (const float seconds : {0.0F, 0.5F, 1.0F, 2.0F}) {
            SCOPED_TRACE(seconds);
            aether::SceneDesc portOut;
            aether::SceneDesc directOut;
            const auto port = evaluation.evaluateMorphWeights(source, seconds, portOut);
            const auto direct = aether::SceneAnimator::evaluateMorphWeights(source, seconds, directOut);
            EXPECT_EQ(port, direct);
            EXPECT_EQ(port.size(), source.morphs.size()) << "the weights are parallel to the morphs";
            EXPECT_TRUE(same(portOut, directOut));
        }
    }
    // The morph-weight track of the orbit fixture really moves the weight between its keys.
    const aether::SceneDesc orbit = parsedBoth("skinned_orbit.scene.toml");
    aether::SceneDesc out;
    const auto weights = evaluation.evaluateMorphWeights(orbit, 1.0F, out);
    ASSERT_EQ(weights.size(), 1U);
    EXPECT_FLOAT_EQ(weights[0], 1.0F);
    aether::SceneDesc outAtStart;
    EXPECT_FLOAT_EQ(evaluation.evaluateMorphWeights(orbit, 0.0F, outAtStart)[0], 0.0F);
}

TEST(SceneEvaluationPort, CameraPoseFromEvaluatedIsTheAnimator) {
    const harmonia::scene_reader::ISceneEvaluation& evaluation = harmonia::scene_reader::aetherSceneReader();
    // A camera bound to an animated node, a static camera and a scene without any placement.
    const aether::SceneDesc orbit = parsedBoth("skinned_orbit.scene.toml");
    ASSERT_TRUE(orbit.camera.nodeId.has_value());
    const aether::SceneDesc cornell = parsedBoth("cornell_classic.scene.toml");
    aether::SceneDesc bare;
    bare.camera.nodeId.reset();
    for (const float seconds : {0.0F, 0.5F, 1.0F, 2.0F}) {
        SCOPED_TRACE(seconds);
        aether::SceneDesc portEvaluated;
        aether::SceneDesc directEvaluated;
        evaluation.evaluate(orbit, seconds, portEvaluated);
        aether::SceneAnimator::evaluate(orbit, seconds, directEvaluated);
        const auto port = evaluation.cameraPoseFromEvaluated(portEvaluated);
        const auto direct = aether::SceneAnimator::cameraPoseFromEvaluated(directEvaluated);
        ASSERT_TRUE(port.has_value() && direct.has_value());
        EXPECT_EQ(port->position, direct->position);
        EXPECT_EQ(port->rotation, direct->rotation);
        // The pose of the evaluated scene equals the animator's one-call camera evaluation.
        const auto oneCall = aether::SceneAnimator::evaluateCamera(orbit, seconds);
        ASSERT_TRUE(oneCall.has_value());
        EXPECT_EQ(port->position, oneCall->position);
        EXPECT_EQ(port->rotation, oneCall->rotation);
    }
    const auto portStatic = evaluation.cameraPoseFromEvaluated(cornell);
    const auto directStatic = aether::SceneAnimator::cameraPoseFromEvaluated(cornell);
    ASSERT_TRUE(portStatic.has_value() && directStatic.has_value());
    EXPECT_EQ(portStatic->position, directStatic->position);
    EXPECT_EQ(portStatic->rotation, directStatic->rotation);
    EXPECT_FALSE(evaluation.cameraPoseFromEvaluated(bare).has_value());
    EXPECT_FALSE(aether::SceneAnimator::cameraPoseFromEvaluated(bare).has_value());
    // The camera moved along its orbit: the poses at two times differ.
    aether::SceneDesc atZero;
    aether::SceneDesc atOne;
    evaluation.evaluate(orbit, 0.0F, atZero);
    evaluation.evaluate(orbit, 1.0F, atOne);
    const auto poseAtZero = evaluation.cameraPoseFromEvaluated(atZero);
    const auto poseAtOne = evaluation.cameraPoseFromEvaluated(atOne);
    ASSERT_TRUE(poseAtZero.has_value() && poseAtOne.has_value());
    EXPECT_NE(poseAtZero->rotation, poseAtOne->rotation);
}

TEST(SceneEvaluationPort, SkinDualQuaternionsIsTheSkinnings) {
    const harmonia::scene_reader::ISceneEvaluation& evaluation = harmonia::scene_reader::aetherSceneReader();
    // The evaluated poses of both blend modes, and a degenerate matrix.
    for (const char* sceneFile : {"skinned_orbit.scene.toml", "skinned_dqs.scene.toml"}) {
        SCOPED_TRACE(sceneFile);
        const aether::SceneDesc source = parsedBoth(sceneFile);
        aether::SceneDesc out;
        const auto poses = evaluation.evaluateSkins(source, 0.75F, out);
        ASSERT_FALSE(poses.empty());
        for (const aether::SkinPose& pose : poses) {
            const auto port = evaluation.skinDualQuaternions(pose.skinMatrices);
            const auto direct = aether::skinDualQuaternions(pose.skinMatrices);
            ASSERT_TRUE(port.has_value() && direct.has_value());
            EXPECT_EQ(*port, *direct);
            EXPECT_EQ(port->size(), pose.skinMatrices.size() * 8U) << "8 floats per joint";
        }
    }
    const std::vector<aether::Mat4> degenerate{aether::Mat4{0.0F}, aether::Mat4{1.0F}};
    EXPECT_FALSE(evaluation.skinDualQuaternions(degenerate).has_value());
    EXPECT_FALSE(aether::skinDualQuaternions(degenerate).has_value());
    // An empty pose is an empty result through both.
    const auto emptyPort = evaluation.skinDualQuaternions({});
    const auto emptyDirect = aether::skinDualQuaternions({});
    ASSERT_TRUE(emptyPort.has_value() && emptyDirect.has_value());
    EXPECT_TRUE(emptyPort->empty());
    EXPECT_EQ(*emptyPort, *emptyDirect);
}

TEST(SceneReaderPort, ProcessWideReaderIsOneInstanceBehindBothPorts) {
    const auto& reader = harmonia::scene_reader::aetherSceneReader();
    EXPECT_EQ(&reader, &harmonia::scene_reader::aetherSceneReader());
    const harmonia::scene_reader::ISceneReader* import = &harmonia::scene_reader::aetherSceneReader();
    const harmonia::scene_reader::ISceneEvaluation* evaluation = &harmonia::scene_reader::aetherSceneReader();
    EXPECT_NE(import, nullptr);
    EXPECT_NE(evaluation, nullptr);
    // A second instance forwards the same way (the class is stateless).
    const harmonia::scene_reader::AetherSceneReader another;
    const std::filesystem::path file = assetsDir() / "cornell_classic.scene.toml";
    EXPECT_TRUE(same(another.readScene(file).value(), import->readScene(file).value()));
}

// ── SceneBase evaluates through the injected ISceneEvaluation ──────────────

/// A minimal concrete SceneBase: no GPU work, the animation entry points under test.
class PortScene final : public harmonia::scene::SceneBase {
  public:
    using SceneBase::addInstance;
    using SceneBase::attachAnimation;
    using SceneBase::SceneBase;

    [[nodiscard]] std::uint32_t addSphereMesh(const harmonia::DeviceContext&,
                                              const harmonia::core::CommandPool&,
                                              float,
                                              std::string_view) override {
        return 0U;
    }

  protected:
    [[nodiscard]] VkResult buildSceneBuffers(const harmonia::DeviceContext&,
                                             const harmonia::core::CommandPool&) override {
        return VK_SUCCESS;
    }

    [[nodiscard]] std::unique_ptr<harmonia::scene::Geometry> createTriangleMesh(const harmonia::DeviceContext&,
                                                                                const harmonia::core::CommandPool&,
                                                                                harmonia::scene::MeshData&&,
                                                                                const harmonia::scene::MeshOpacity&,
                                                                                std::string_view) override {
        return nullptr;
    }

    [[nodiscard]] VkResult finishBuild(const harmonia::DeviceContext&, const harmonia::core::CommandPool&) override {
        return VK_SUCCESS;
    }
};

/// Records every call the scene makes and answers with scripted results the caller can tell
/// from any real evaluation.
class RecordingEvaluation final : public harmonia::scene_reader::ISceneEvaluation {
  public:
    enum class Method {
        Evaluate,
        EvaluateInto,
        EvaluateSkins,
        EvaluateMorphWeights,
        CameraPoseFromEvaluated,
        SkinDualQuaternions,
    };
    struct Call {
        Method method;
        const aether::SceneDesc* scene;
        float seconds;
        aether::SceneDesc* out;
    };

    mutable std::vector<Call> calls;

    static constexpr float kSkinTime = 0.25F;
    static constexpr float kMorphTime = 0.75F;
    static constexpr float kStampTime = 1.5F;

    /// What the fake stamps: every instance translated along x by one metre plus the time.
    [[nodiscard]] static aether::Vec3 stamp(float seconds) { return aether::Vec3{seconds + 1.0F, 0.0F, 0.0F}; }

    [[nodiscard]] static const std::vector<aether::SkinPose>& scriptedSkins() {
        static const std::vector<aether::SkinPose> skins{{"part", {aether::Mat4{2.0F}, aether::Mat4{3.0F}}}};
        return skins;
    }
    [[nodiscard]] static const std::vector<float>& scriptedMorphWeights() {
        static const std::vector<float> weights{0.125F, 0.5F, 7.0F};
        return weights;
    }
    [[nodiscard]] static const aether::CameraPose& scriptedCamera() {
        static const aether::CameraPose pose{aether::Vec3{1.0F, 2.0F, 3.0F}, aether::Quat{0.0F, 0.0F, 0.0F, 1.0F}};
        return pose;
    }

    [[nodiscard]] aether::SceneDesc evaluate(const aether::SceneDesc& scene, float timeSeconds) const override {
        calls.push_back({Method::Evaluate, &scene, timeSeconds, nullptr});
        aether::SceneDesc out = scene;
        stampInto(out, timeSeconds);
        return out;
    }

    void evaluate(const aether::SceneDesc& scene, float timeSeconds, aether::SceneDesc& out) const override {
        calls.push_back({Method::EvaluateInto, &scene, timeSeconds, &out});
        out = scene;
        stampInto(out, timeSeconds);
    }

    [[nodiscard]] std::vector<aether::SkinPose>
    evaluateSkins(const aether::SceneDesc& scene, float timeSeconds, aether::SceneDesc& out) const override {
        calls.push_back({Method::EvaluateSkins, &scene, timeSeconds, &out});
        out = scene;
        return scriptedSkins();
    }

    [[nodiscard]] std::vector<float>
    evaluateMorphWeights(const aether::SceneDesc& scene, float timeSeconds, aether::SceneDesc& out) const override {
        calls.push_back({Method::EvaluateMorphWeights, &scene, timeSeconds, &out});
        out = scene;
        return scriptedMorphWeights();
    }

    [[nodiscard]] std::optional<aether::CameraPose>
    cameraPoseFromEvaluated(const aether::SceneDesc& stamped) const override {
        calls.push_back({Method::CameraPoseFromEvaluated, &stamped, 0.0F, nullptr});
        return scriptedCamera();
    }

    [[nodiscard]] std::optional<std::vector<float>>
    skinDualQuaternions(const std::vector<aether::Mat4>& skinMatrices) const override {
        calls.push_back({Method::SkinDualQuaternions, nullptr, 0.0F, nullptr});
        return std::vector<float>(skinMatrices.size() * 8U, 0.5F);
    }

    [[nodiscard]] std::size_t count(Method method) const {
        std::size_t n = 0;
        for (const Call& call : calls) {
            n += call.method == method ? 1U : 0U;
        }
        return n;
    }

  private:
    static void stampInto(aether::SceneDesc& out, float seconds) {
        for (aether::InstanceDesc& instance : out.instances) {
            instance.translation = stamp(seconds);
        }
    }
};

/// The animated source of the receipts: one meshed node bound as the camera, the instance the
/// node emits, a skin and a morph over it (the two bindings the evaluation entry points need).
aether::SceneDesc portSource() {
    aether::SceneDesc source;
    source.animationFps = 30.0;
    aether::NodeDesc node;
    node.id = "part";
    node.meshName = "mesh";
    source.nodes.push_back(node);
    source.camera.nodeId = "part";
    aether::InstanceDesc flat;
    flat.meshName = "mesh";
    source.instances.push_back(flat);
    source.nodeWorlds.assign(1U, aether::Mat4{1.0F});
    aether::SkinDesc skin;
    skin.nodeId = "part";
    skin.joints = {"root"};
    skin.inverseBind.assign(16U, 0.0F);
    skin.inverseBind[0] = 1.0F;
    skin.inverseBind[5] = 1.0F;
    skin.inverseBind[10] = 1.0F;
    skin.inverseBind[15] = 1.0F;
    skin.boneIndices = {0U, 0U, 0U, 0U};
    skin.boneWeights = {1.0F, 0.0F, 0.0F, 0.0F};
    source.skins.push_back(std::move(skin));
    aether::MorphTarget morph;
    morph.meshName = "mesh";
    morph.name = "bulge";
    morph.deltas = {aether::Vec3{0.0F}};
    source.morphs.push_back(std::move(morph));
    source.morphWeights = {0.0F};
    return source;
}

using Method = RecordingEvaluation::Method;

TEST(SceneEvaluationPort, SceneBaseRoutesEveryEvaluationThroughTheInjectedEvaluation) {
    RecordingEvaluation evaluation;
    PortScene scene{evaluation};
    ASSERT_EQ(scene.addInstance(0U, harmonia::scene::Transform{}, 0U), 0U);
    scene.attachAnimation(portSource(), {0U});
    const aether::SceneDesc* attached = scene.attachedScene();
    ASSERT_NE(attached, nullptr);
    ASSERT_EQ(evaluation.calls.size(), 0U) << "attaching a source evaluates nothing";

    // setAnimationTime -> evaluate(scene, seconds, out): the attached source, the time and the
    // scene's reusable storage; the stamped transforms are the fake's output, not any evaluation.
    scene.setAnimationTime(RecordingEvaluation::kStampTime);
    ASSERT_EQ(evaluation.calls.size(), 1U);
    EXPECT_EQ(evaluation.calls[0].method, Method::EvaluateInto);
    EXPECT_EQ(evaluation.calls[0].scene, attached);
    EXPECT_FLOAT_EQ(evaluation.calls[0].seconds, RecordingEvaluation::kStampTime);
    EXPECT_EQ(evaluation.calls[0].out, scene.evaluatedScene());
    const aether::SceneDesc* evaluated = scene.evaluatedScene();
    ASSERT_EQ(scene.instances().size(), 1U);
    EXPECT_EQ(scene.instances()[0].transform.translation, RecordingEvaluation::stamp(RecordingEvaluation::kStampTime));
    EXPECT_TRUE(scene.instancesDirty());

    // evaluateSkins -> evaluateSkins(scene, seconds, out): exactly the scripted poses, the same storage.
    const auto poses = scene.evaluateSkins(RecordingEvaluation::kSkinTime);
    ASSERT_EQ(evaluation.calls.size(), 2U);
    EXPECT_EQ(evaluation.calls[1].method, Method::EvaluateSkins);
    EXPECT_EQ(evaluation.calls[1].scene, attached);
    EXPECT_FLOAT_EQ(evaluation.calls[1].seconds, RecordingEvaluation::kSkinTime);
    EXPECT_EQ(evaluation.calls[1].out, evaluated) << "the same reusable storage";
    EXPECT_TRUE(same(poses, RecordingEvaluation::scriptedSkins()));

    // evaluateMorphWeights -> evaluateMorphWeights(scene, seconds, out): exactly the scripted weights.
    const auto weights = scene.evaluateMorphWeights(RecordingEvaluation::kMorphTime);
    ASSERT_EQ(evaluation.calls.size(), 3U);
    EXPECT_EQ(evaluation.calls[2].method, Method::EvaluateMorphWeights);
    EXPECT_EQ(evaluation.calls[2].scene, attached);
    EXPECT_FLOAT_EQ(evaluation.calls[2].seconds, RecordingEvaluation::kMorphTime);
    EXPECT_EQ(evaluation.calls[2].out, evaluated);
    EXPECT_EQ(weights, RecordingEvaluation::scriptedMorphWeights());

    // evaluatedCameraPose -> cameraPoseFromEvaluated(the scene's evaluated storage): exactly the
    // scripted pose.
    const auto pose = scene.evaluatedCameraPose();
    ASSERT_EQ(evaluation.calls.size(), 4U);
    EXPECT_EQ(evaluation.calls[3].method, Method::CameraPoseFromEvaluated);
    EXPECT_EQ(evaluation.calls[3].scene, scene.evaluatedScene());
    ASSERT_TRUE(pose.has_value());
    EXPECT_EQ(pose->position, RecordingEvaluation::scriptedCamera().position);
    EXPECT_EQ(pose->rotation, RecordingEvaluation::scriptedCamera().rotation);

    // Nothing else was asked of the evaluation: no returned-copy evaluation, no dual quaternions.
    EXPECT_EQ(evaluation.count(Method::Evaluate), 0U);
    EXPECT_EQ(evaluation.count(Method::SkinDualQuaternions), 0U);
}

TEST(SceneEvaluationPort, SceneBaseWithoutAnEvaluationEvaluatesThroughAether) {
    // The default of the constructor parameter is the process-wide Aether reader.
    PortScene scene;
    const std::filesystem::path file = assetsDir() / "skinned_orbit.scene.toml";
    const auto parsed = aether::SceneParser::parse(file);
    ASSERT_TRUE(parsed.has_value());
    scene.attachAnimation(aether::SceneDesc{*parsed}, {});
    const aether::SceneDesc* attached = scene.attachedScene();
    ASSERT_NE(attached, nullptr);
    aether::SceneDesc scratch;
    EXPECT_TRUE(same(scene.evaluateSkins(0.5F), aether::SceneAnimator::evaluateSkins(*attached, 0.5F, scratch)));
    EXPECT_EQ(scene.evaluateMorphWeights(0.5F), aether::SceneAnimator::evaluateMorphWeights(*attached, 0.5F, scratch));
    scene.setAnimationTime(1.0F);
    const auto pose = scene.evaluatedCameraPose();
    const auto expected = aether::SceneAnimator::evaluateCamera(*attached, 1.0F);
    ASSERT_TRUE(pose.has_value() && expected.has_value());
    EXPECT_EQ(pose->position, expected->position);
    EXPECT_EQ(pose->rotation, expected->rotation);
    EXPECT_TRUE(same(*scene.evaluatedScene(), aether::SceneAnimator::evaluate(*attached, 1.0F)));
}

} // namespace
