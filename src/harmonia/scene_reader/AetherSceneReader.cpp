#include "harmonia/scene_reader/AetherSceneReader.hpp"

// The reader layer of the description (the parsers and the CPU evaluation). This is the one
// Harmonia file that includes it: everything above goes through the two ports.
#include "aether/format/MaterialLibrary.hpp"
#include "aether/format/Morphing.hpp"
#include "aether/format/ObjImporter.hpp"
#include "aether/format/OmmImporter.hpp"
#include "aether/format/SceneAnimator.hpp"
#include "aether/format/SceneParser.hpp"
#include "aether/format/Skinning.hpp"

namespace harmonia::scene_reader {

// ── ISceneReader: files to aether::types ────────────────────────────────────

std::optional<aether::SceneDesc> AetherSceneReader::readScene(const std::filesystem::path& sceneFile) const {
    return aether::SceneParser::parse(sceneFile);
}

std::optional<aether::SceneDesc> AetherSceneReader::readScene(const std::filesystem::path& sceneFile,
                                                              std::string* errorMessage) const {
    return aether::SceneParser::parse(sceneFile, errorMessage);
}

std::optional<aether::SceneDesc> AetherSceneReader::readScene(const std::filesystem::path& sceneFile,
                                                              const std::filesystem::path& assetsDir,
                                                              std::string* errorMessage) const {
    return aether::SceneParser::parse(sceneFile, assetsDir, errorMessage);
}

std::optional<std::vector<aether::MeshGroup>> AetherSceneReader::readObj(const std::filesystem::path& path) const {
    return aether::ObjImporter::parse(path);
}

std::optional<aether::OpacityMicromapData>
AetherSceneReader::readOpacityMicromap(const std::filesystem::path& micromapToml) const {
    return aether::OmmImporter::parse(micromapToml);
}

std::optional<std::vector<std::pair<std::string, aether::MaterialDesc>>>
AetherSceneReader::readMaterialLibrary(const std::filesystem::path& path) const {
    aether::MaterialLibrary library;
    if (!library.load(path)) {
        return std::nullopt;
    }
    // The library's materials in its own iteration order (the engine's material rows follow it):
    // copied one by one, because a copy of the hash map itself would not keep that order on every
    // standard library.
    std::vector<std::pair<std::string, aether::MaterialDesc>> materials;
    materials.reserve(library.size());
    for (const auto& [name, desc] : library.materials()) {
        materials.emplace_back(name, desc);
    }
    return materials;
}

bool AetherSceneReader::validateSkinVertexCounts(const aether::SceneDesc& desc,
                                                 const std::unordered_map<std::string, std::size_t>& vertexCounts,
                                                 std::string* error) const {
    return aether::validateSkinVertexCounts(desc, vertexCounts, error);
}

bool AetherSceneReader::validateMorphVertexCounts(const aether::SceneDesc& desc,
                                                  const std::unordered_map<std::string, std::size_t>& vertexCounts,
                                                  std::string* error) const {
    return aether::validateMorphVertexCounts(desc, vertexCounts, error);
}

// ── ISceneEvaluation: a description and a time to the state of that instant ──

aether::SceneDesc AetherSceneReader::evaluate(const aether::SceneDesc& scene, float timeSeconds) const {
    return aether::SceneAnimator::evaluate(scene, timeSeconds);
}

void AetherSceneReader::evaluate(const aether::SceneDesc& scene, float timeSeconds, aether::SceneDesc& out) const {
    aether::SceneAnimator::evaluate(scene, timeSeconds, out);
}

std::vector<aether::SkinPose>
AetherSceneReader::evaluateSkins(const aether::SceneDesc& scene, float timeSeconds, aether::SceneDesc& out) const {
    return aether::SceneAnimator::evaluateSkins(scene, timeSeconds, out);
}

std::vector<float> AetherSceneReader::evaluateMorphWeights(const aether::SceneDesc& scene,
                                                           float timeSeconds,
                                                           aether::SceneDesc& out) const {
    return aether::SceneAnimator::evaluateMorphWeights(scene, timeSeconds, out);
}

std::optional<aether::CameraPose> AetherSceneReader::cameraPoseFromEvaluated(const aether::SceneDesc& stamped) const {
    return aether::SceneAnimator::cameraPoseFromEvaluated(stamped);
}

std::optional<std::vector<float>>
AetherSceneReader::skinDualQuaternions(const std::vector<aether::Mat4>& skinMatrices) const {
    return aether::skinDualQuaternions(skinMatrices);
}

const AetherSceneReader& aetherSceneReader() noexcept {
    static const AetherSceneReader reader;
    return reader;
}

} // namespace harmonia::scene_reader
