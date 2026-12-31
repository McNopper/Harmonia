#ifndef HARMONIA_SCENE_MATERIALLIBRARY_HPP
#define HARMONIA_SCENE_MATERIALLIBRARY_HPP

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>

#include "harmonia/scene/Material.hpp"
#include "harmonia/scene/Texture.hpp"

namespace harmonia::scene {

/// Loads an OpenPBR `.materials.toml` material library into GPU-ready Harmonia materials.
///
/// Parsing of the `.materials.toml` TOML format is owned by Aether (`aether::MaterialLibrary`,
/// producing renderer-agnostic `aether::MaterialDesc`). This class is the GPU-side
/// half shared by every renderer: it drives the Aether parser, packs each parsed
/// `MaterialDesc` into a `GpuMaterial` (converting color values from the
/// material's declared linear input color space to the scene's working color
/// space), records the per-material texture references, and lets the caller
/// patch bindless texture indices once the textures have been uploaded.
///
/// The `.materials.toml` format, OpenPBR keyword set and texture color-space
/// handling are all documented on `aether::MaterialLibrary`.
class MaterialLibrary {
  public:
    /// Reference to one texture map: file path + source color space.
    struct MaterialTextureRef {
        std::string path;
        TextureColorSpace colorSpace = TextureColorSpace::SrgbRec709Scene;
        [[nodiscard]] bool empty() const noexcept { return path.empty(); }
    };

    /// All texture references for one material (one entry per bindless map slot, TextureSlot).
    /// Slot order matches GpuMaterial::textureIndices: [0] base_color, [1] normal,
    /// [2] ORM (occlusion/roughness/metalness), [3] emission; textureIndices2:
    /// [4] coat_normal, [5] tangent, [6] coat_tangent, [7] opacity;
    /// textureIndices3: [8] coat_weight, [9] transmission_weight, [10] subsurface_color,
    /// [11] subsurface_weight; textureIndices4: [12] transmission_color, [13] transmission_scatter,
    /// [14] emission_luminance, [15] fuzz_weight; textureIndices5: [16] specular_roughness,
    /// [17] base_metalness, [18] base_weight, [19] base_diffuse_roughness; then one member named
    /// after its OpenPBR input for each of the slots 20–40, in slot order.
    struct MaterialTextureRefs {
        MaterialTextureRef base_color;
        MaterialTextureRef normal; ///< geometry_normal
        MaterialTextureRef orm;
        MaterialTextureRef emission;
        MaterialTextureRef coat_normal;  ///< geometry_coat_normal
        MaterialTextureRef tangent;      ///< geometry_tangent
        MaterialTextureRef coat_tangent; ///< geometry_coat_tangent
        MaterialTextureRef opacity;      ///< cutout/alpha-test map (Data space); drives the rasterizer alpha test
        MaterialTextureRef coat_weight;
        MaterialTextureRef transmission_weight;
        MaterialTextureRef subsurface_color;
        MaterialTextureRef subsurface_weight;
        MaterialTextureRef transmission_color;
        MaterialTextureRef transmission_scatter;
        MaterialTextureRef emission_luminance;
        MaterialTextureRef fuzz_weight;
        MaterialTextureRef specular_roughness; ///< the input's own map; replaces the ORM roughness when bound
        MaterialTextureRef base_metalness;     ///< the input's own map; replaces the ORM metalness when bound
        MaterialTextureRef base_weight;
        MaterialTextureRef base_diffuse_roughness;
        MaterialTextureRef specular_weight;
        MaterialTextureRef specular_color;
        MaterialTextureRef specular_roughness_anisotropy;
        MaterialTextureRef specular_ior;
        MaterialTextureRef transmission_depth;
        MaterialTextureRef transmission_scatter_anisotropy;
        MaterialTextureRef transmission_dispersion_scale;
        MaterialTextureRef transmission_dispersion_abbe_number;
        MaterialTextureRef subsurface_radius;
        MaterialTextureRef subsurface_radius_scale;
        MaterialTextureRef subsurface_scatter_anisotropy;
        MaterialTextureRef coat_color;
        MaterialTextureRef coat_roughness;
        MaterialTextureRef coat_roughness_anisotropy;
        MaterialTextureRef coat_ior;
        MaterialTextureRef coat_darkening;
        MaterialTextureRef fuzz_color;
        MaterialTextureRef fuzz_roughness;
        MaterialTextureRef thin_film_weight;
        MaterialTextureRef thin_film_thickness;
        MaterialTextureRef thin_film_ior;
    };

    /// Load material definitions from a .materials.toml file, converting color
    /// values into @p workingSpace. Returns false only if the file cannot be opened.
    bool load(const std::filesystem::path& path,
              harmonia::utils::ColorSpace::WorkingColorSpace workingSpace =
                  harmonia::utils::ColorSpace::WorkingColorSpace::LinRec2020);

    /// Look up a material by name.  Returns std::nullopt if not found.
    [[nodiscard]] std::optional<Material> get(const std::string& name) const;

    /// Look up a material by name, or return a default diffuse-gray material.
    [[nodiscard]] Material getOrDefault(const std::string& name) const;

    /// Return the texture references recorded for the named material,
    /// or std::nullopt if the material is not found.
    [[nodiscard]] std::optional<MaterialTextureRefs> textureRefs(const std::string& name) const;

    /// Patch the texture index for slot in the stored material.
    /// Call this after the texture has been uploaded to the GPU so that
    /// subsequent getOrDefault() calls return the correct bindless index.
    void patchTextureIndex(const std::string& name, std::uint32_t slot, std::uint32_t idx);

    [[nodiscard]] bool empty() const noexcept { return m_materials.empty(); }
    [[nodiscard]] std::size_t size() const noexcept { return m_materials.size(); }

  private:
    std::unordered_map<std::string, Material> m_materials;
    std::unordered_map<std::string, MaterialTextureRefs> m_textureRefs;
};

} // namespace harmonia::scene

#endif // HARMONIA_SCENE_MATERIALLIBRARY_HPP
