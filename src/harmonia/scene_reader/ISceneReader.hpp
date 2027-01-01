#ifndef HARMONIA_SCENE_READER_ISCENEREADER_HPP
#define HARMONIA_SCENE_READER_ISCENEREADER_HPP

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "aether/types/MaterialDesc.hpp"
#include "aether/types/MeshData.hpp"
#include "aether/types/OpacityMicromap.hpp"
#include "aether/types/SceneDesc.hpp"

namespace harmonia::scene_reader {

/// The import port of the scene description interface (seam 1): files to `aether::types`.
///
/// The engine never calls a format library itself. The `scene` module reads every file of a
/// description and runs its bind-time validations through this port, and `aether::types` stays
/// the description model the results are made of. Every method mirrors one function of the
/// description's reader layer exactly - the same parameters in the same order, the same result
/// type, an error text passed through unchanged - so an implementation forwards 1:1 and never
/// converts. A second reader (OpenUSD, glTF) is a new module implementing this port against the
/// same model, never an edit of the importer.
///
///   readScene                  `aether::SceneParser::parse` (both forms)
///   readScene (assetsDir)      `aether::SceneParser::parse` (three-argument form)
///   readObj                    `aether::ObjImporter::parse`
///   readOpacityMicromap        `aether::OmmImporter::parse`
///   readMaterialLibrary        `aether::MaterialLibrary::load`, its result `materials()`
///   validateSkinVertexCounts   `aether::validateSkinVertexCounts`
///   validateMorphVertexCounts  `aether::validateMorphVertexCounts`
///
/// The implementation of the port (`AetherSceneReader`) is the only Harmonia code that includes
/// the reader layer; this header includes the plain-data layer only.
class ISceneReader {
  public:
    virtual ~ISceneReader() = default;

    /// Parse @p sceneFile into a description; std::nullopt when the file cannot be opened or is
    /// structurally invalid (`aether::SceneParser::parse(sceneFile)`).
    [[nodiscard]] virtual std::optional<aether::SceneDesc> readScene(const std::filesystem::path& sceneFile) const = 0;

    /// As `readScene(sceneFile)`, reporting the parser's reason for a rejection in @p errorMessage
    /// verbatim (`aether::SceneParser::parse(sceneFile, errorMessage)`).
    [[nodiscard]] virtual std::optional<aether::SceneDesc> readScene(const std::filesystem::path& sceneFile,
                                                                     std::string* errorMessage) const = 0;

    /// As `readScene(sceneFile, errorMessage)`, resolving `reference` presets against the scene
    /// file's directory first and then @p assetsDir (`aether::SceneParser::parse(sceneFile,
    /// assetsDir, errorMessage)`); an empty @p assetsDir searches the scene directory only.
    [[nodiscard]] virtual std::optional<aether::SceneDesc> readScene(const std::filesystem::path& sceneFile,
                                                                     const std::filesystem::path& assetsDir,
                                                                     std::string* errorMessage) const = 0;

    /// Parse a Wavefront OBJ file into its named mesh groups (`aether::ObjImporter::parse`).
    [[nodiscard]] virtual std::optional<std::vector<aether::MeshGroup>>
    readObj(const std::filesystem::path& path) const = 0;

    /// Parse an opacity-micromap asset, its `.micromap.toml` descriptor with the `.omm` sidecar it
    /// references (`aether::OmmImporter::parse`).
    [[nodiscard]] virtual std::optional<aether::OpacityMicromapData>
    readOpacityMicromap(const std::filesystem::path& micromapToml) const = 0;

    /// Load a `.materials.toml` library: its materials by name in the reader's order (the
    /// iteration order of `aether::MaterialLibrary::materials()` - the engine's material rows
    /// follow it), or std::nullopt exactly when `aether::MaterialLibrary::load` returns false
    /// (the file cannot be opened or parsed). A sequence, not a map: the result is handed over
    /// by value, and a copy of a hash map does not keep its iteration order on every standard
    /// library (MSVC's re-inserts), while the reader's order is part of the result.
    [[nodiscard]] virtual std::optional<std::vector<std::pair<std::string, aether::MaterialDesc>>>
    readMaterialLibrary(const std::filesystem::path& path) const = 0;

    /// Bind-time validation of every `[[skin]]` against the imported vertex counts
    /// (`aether::validateSkinVertexCounts`): false, and @p error names the offending skin.
    [[nodiscard]] virtual bool
    validateSkinVertexCounts(const aether::SceneDesc& desc,
                             const std::unordered_map<std::string, std::size_t>& vertexCounts,
                             std::string* error) const = 0;

    /// Bind-time validation of every `[[morph]]` against the imported vertex counts
    /// (`aether::validateMorphVertexCounts`): false, and @p error names the offending morph.
    [[nodiscard]] virtual bool
    validateMorphVertexCounts(const aether::SceneDesc& desc,
                              const std::unordered_map<std::string, std::size_t>& vertexCounts,
                              std::string* error) const = 0;
};

} // namespace harmonia::scene_reader

#endif // HARMONIA_SCENE_READER_ISCENEREADER_HPP
