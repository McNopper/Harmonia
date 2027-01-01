#ifndef HARMONIA_SCENE_READER_AETHERSCENEREADER_HPP
#define HARMONIA_SCENE_READER_AETHERSCENEREADER_HPP

#include "harmonia/scene_reader/ISceneEvaluation.hpp"
#include "harmonia/scene_reader/ISceneReader.hpp"

namespace harmonia::scene_reader {

/// The description's reader layer behind the two ports: Aether's parsers and its CPU evaluation.
///
/// Every call is forwarded to the one function it mirrors and nothing else - no conversion, no
/// second error type, no logic. This class's `.cpp` is the only Harmonia file that includes a
/// header of the reader layer (`aether/format`), so the rest of the engine reaches a format
/// through this port or not at all (the seam gate, `tools/check_seams.toml`). Stateless: one
/// process-wide instance serves every default (`aetherSceneReader()`).
class AetherSceneReader final : public ISceneReader, public ISceneEvaluation {
  public:
    AetherSceneReader() = default;

    // ── ISceneReader: files to aether::types ────────────────────────────────

    [[nodiscard]] std::optional<aether::SceneDesc> readScene(const std::filesystem::path& sceneFile) const override;

    [[nodiscard]] std::optional<aether::SceneDesc> readScene(const std::filesystem::path& sceneFile,
                                                             std::string* errorMessage) const override;

    [[nodiscard]] std::optional<aether::SceneDesc> readScene(const std::filesystem::path& sceneFile,
                                                             const std::filesystem::path& assetsDir,
                                                             std::string* errorMessage) const override;

    [[nodiscard]] std::optional<std::vector<aether::MeshGroup>>
    readObj(const std::filesystem::path& path) const override;

    [[nodiscard]] std::optional<aether::OpacityMicromapData>
    readOpacityMicromap(const std::filesystem::path& micromapToml) const override;

    [[nodiscard]] std::optional<std::vector<std::pair<std::string, aether::MaterialDesc>>>
    readMaterialLibrary(const std::filesystem::path& path) const override;

    [[nodiscard]] bool validateSkinVertexCounts(const aether::SceneDesc& desc,
                                                const std::unordered_map<std::string, std::size_t>& vertexCounts,
                                                std::string* error) const override;

    [[nodiscard]] bool validateMorphVertexCounts(const aether::SceneDesc& desc,
                                                 const std::unordered_map<std::string, std::size_t>& vertexCounts,
                                                 std::string* error) const override;

    // ── ISceneEvaluation: a description and a time to the state of that instant ──

    [[nodiscard]] aether::SceneDesc evaluate(const aether::SceneDesc& scene, float timeSeconds) const override;

    void evaluate(const aether::SceneDesc& scene, float timeSeconds, aether::SceneDesc& out) const override;

    [[nodiscard]] std::vector<aether::SkinPose>
    evaluateSkins(const aether::SceneDesc& scene, float timeSeconds, aether::SceneDesc& out) const override;

    [[nodiscard]] std::vector<float>
    evaluateMorphWeights(const aether::SceneDesc& scene, float timeSeconds, aether::SceneDesc& out) const override;

    [[nodiscard]] std::optional<aether::CameraPose>
    cameraPoseFromEvaluated(const aether::SceneDesc& stamped) const override;

    [[nodiscard]] std::optional<std::vector<float>>
    skinDualQuaternions(const std::vector<aether::Mat4>& skinMatrices) const override;
};

/// The process-wide reader: the default of every port parameter (`SceneLoader::load`,
/// `scene::MaterialLibrary::load`, `SceneBase`), so a caller that names no reader gets Aether's.
[[nodiscard]] const AetherSceneReader& aetherSceneReader() noexcept;

} // namespace harmonia::scene_reader

#endif // HARMONIA_SCENE_READER_AETHERSCENEREADER_HPP
