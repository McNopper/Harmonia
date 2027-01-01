#include "harmonia/scene/MaterialLibrary.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <utility>

#include "aether/types/MaterialDesc.hpp"
#include "harmonia/GpuTypes.hpp"
#include "harmonia/core/Logger.hpp"
#include "harmonia/utils/ColorSpace.hpp"

namespace harmonia::scene {

namespace {

/// Map Aether's texture color-space enum to Harmonia's (identical value order).
[[nodiscard]] TextureColorSpace toHarmonia(aether::TextureColorSpace cs) noexcept {
    switch (cs) {
    case aether::TextureColorSpace::SrgbRec709Scene:
        return TextureColorSpace::SrgbRec709Scene;
    case aether::TextureColorSpace::LinRec709Scene:
        return TextureColorSpace::LinRec709Scene;
    case aether::TextureColorSpace::LinRec2020Scene:
        return TextureColorSpace::LinRec2020Scene;
    case aether::TextureColorSpace::LinAcesCgScene:
        return TextureColorSpace::LinAcesCgScene;
    case aether::TextureColorSpace::Data:
        break;
    }
    return TextureColorSpace::Data;
}

/// Map Aether's wrap and filter tokens to Harmonia's samplers.
[[nodiscard]] TextureAddressMode toHarmonia(aether::TextureWrap wrap) noexcept {
    switch (wrap) {
    case aether::TextureWrap::Repeat:
        return TextureAddressMode::Repeat;
    case aether::TextureWrap::Clamp:
        return TextureAddressMode::Clamp;
    case aether::TextureWrap::Border:
        return TextureAddressMode::Border;
    case aether::TextureWrap::Mirror:
        return TextureAddressMode::Mirror;
    }
    return TextureAddressMode::Repeat;
}

[[nodiscard]] TextureFilter toHarmonia(aether::TextureFilter filter) noexcept {
    return filter == aether::TextureFilter::Nearest ? TextureFilter::Nearest : TextureFilter::Linear;
}

[[nodiscard]] TextureProjection toHarmonia(aether::TextureProjection projection) noexcept {
    switch (projection) {
    case aether::TextureProjection::UV:
        return TextureProjection::UV;
    case aether::TextureProjection::Box:
        return TextureProjection::Box;
    case aether::TextureProjection::Sphere:
        return TextureProjection::Sphere;
    case aether::TextureProjection::Tube:
        return TextureProjection::Tube;
    }
    return TextureProjection::UV;
}

constexpr float kDegreesToRadians = 0.017453292519943295F;

// ── Build a GpuMaterial from a parsed OpenPBR MaterialDesc ─────────────────
// Color values are converted from the material's declared (linear) input color
// space to the scene's working color space; non-color data (subsurface_radius,
// transmission_scatter) is never color-converted.  All lobes are set directly;
// no threshold-based type select.
// flags: 0 = general layered, 2 = glass/dielectric, 3 = mirror (not set here).
[[nodiscard]] Material buildMaterial(const aether::MaterialDesc& p,
                                     harmonia::utils::ColorSpace::WorkingColorSpace workingSpace) {
    auto sourceSpace = harmonia::utils::ColorSpace::WorkingColorSpace::LinRec709;
    switch (p.inputColorSpace) {
    case aether::MaterialColorSpace::LinRec709:
        sourceSpace = harmonia::utils::ColorSpace::WorkingColorSpace::LinRec709;
        break;
    case aether::MaterialColorSpace::LinRec2020:
        sourceSpace = harmonia::utils::ColorSpace::WorkingColorSpace::LinRec2020;
        break;
    case aether::MaterialColorSpace::LinAcesCg:
        sourceSpace = harmonia::utils::ColorSpace::WorkingColorSpace::LinAcesCg;
        break;
    }
    const auto cc = [sourceSpace, workingSpace](sm::float3 c) {
        return harmonia::utils::ColorSpace::convertLinearRgb(c, sourceSpace, workingSpace);
    };

    GpuMaterial g{};

    // Base layer
    g.baseColorWeight = sm::float4(cc(p.base_color), p.base_weight);
    // A textured emitter has no constant radiance: its emission is carried by the path that hits it.
    const bool texturedEmission = !p.map_emission_color.empty() || !p.map_emission_luminance.empty();
    g.baseMetalnessDiffRough =
        sm::float4{p.base_metalness, p.base_diffuse_roughness, texturedEmission ? 1.0f : 0.0f, 0.0f};

    // Specular
    g.specularColorWeight = sm::float4(cc(p.specular_color), p.specular_weight);
    g.specularRoughAnisoIor =
        sm::float4{p.specular_roughness, p.specular_roughness_anisotropy, std::max(p.specular_ior, 1.0f), 0.0f};

    // Transmission. OpenPBR stores its lengths in centimetres; the shaders work in metres. The y
    // lane is unused: no shader reads it, so nothing is stored there.
    g.transmissionColorWeight = sm::float4(cc(p.transmission_color), p.transmission_weight);
    g.transmissionParams = sm::float4{p.transmission_depth * aether::kMetresPerOpenPbrLength,
                                      0.0f,
                                      p.transmission_dispersion_scale,
                                      std::max(p.transmission_dispersion_abbe_number, 1.0f)};
    g.transmissionScatter = sm::float4(p.transmission_scatter, p.transmission_scatter_anisotropy);

    // Subsurface: GpuMaterial packs the per-channel scale in xyz, scalar radius (metres) in w.
    g.subsurfaceColorWeight = sm::float4(cc(p.subsurface_color), p.subsurface_weight);
    g.subsurfaceRadiusScale =
        sm::float4(p.subsurface_radius_scale, p.subsurface_radius * aether::kMetresPerOpenPbrLength);

    // Texture indices (filled by SceneLoader later; sentinel = kNoTexture)
    g.textureIndices = sm::uint4{kNoTexture, kNoTexture, kNoTexture, kNoTexture};
    g.textureIndices2 = sm::uint4{kNoTexture, kNoTexture, kNoTexture, kNoTexture};
    g.textureIndices3 = sm::uint4{kNoTexture, kNoTexture, kNoTexture, kNoTexture};
    g.textureIndices4 = sm::uint4{kNoTexture, kNoTexture, kNoTexture, kNoTexture};

    // Thin film. OpenPBR stores the thickness in micrometres; the shaders work in nanometres.
    g.thinFilmParams = sm::float4{p.thin_film_thickness * aether::kNanometresPerOpenPbrThickness,
                                  std::max(p.thin_film_ior, 1.0f),
                                  p.thin_film_weight,
                                  0.0f};

    // OpenPBR's vector3 inputs. The zero vector is OpenPBR's default, the unperturbed normal /
    // tangent of the geometry; the surface frame (surface.slang) applies an authored vector.
    g.geometryNormal = sm::float4(p.geometry_normal, 0.0f);
    g.geometryTangent = sm::float4(p.geometry_tangent, 0.0f);
    g.geometryCoatNormal = sm::float4(p.geometry_coat_normal, 0.0f);
    g.geometryCoatTangent = sm::float4(p.geometry_coat_tangent, 0.0f);

    // Coat
    g.coatColorWeight = sm::float4(cc(p.coat_color), p.coat_weight);
    g.coatRoughAnisoIorDark = sm::float4{
        p.coat_roughness, p.coat_roughness_anisotropy, std::max(p.coat_ior, 1.0f), sm::saturate(p.coat_darkening)};

    // Fuzz / sheen. The other lanes of fuzzRoughPad are the texture-metadata row and the
    // projection flag; withTextureMetadata sets them once the maps are known.
    g.fuzzColorWeight = sm::float4(cc(p.fuzz_color), p.fuzz_weight);
    g.fuzzRoughPad = sm::float4{sm::saturate(p.fuzz_roughness), 0.0f, 0.0f, 0.0f};

    // Emission. OpenPBR: the luminance is emission_luminance; with a mapped luminance it is the
    // material's scale times the map (the shaders multiply the two). The product is the luminance,
    // so a scale of zero emits nothing.
    g.emissionColorLum = sm::float4(cc(p.emission_color), std::max(p.emission_luminance, 0.0f));

    // The glass flag advertises the exact full-dielectric R+T path to SMS. Fractional transmission
    // remains a layered substrate mixture; computeLobeWeights resolves the same condition again
    // after texture maps replace the scalar weight/metalness.
    const float flags = (p.transmission_weight >= 1.0f && p.base_metalness <= 0.0f) ? 2.0f : 0.0f;
    g.opacityFlagsPad = sm::float4{
        sm::saturate(p.geometry_opacity), flags, p.subsurface_scatter_anisotropy, p.geometry_thin_walled ? 1.0f : 0.0f};

    // Textured emission has no untextured power CDF. Keep it out of constant-radiance NEE and
    // mark it for unbiased BSDF-hit emission at every depth instead (evalEmissionGuarded).
    return Material::fromGpu(g, !texturedEmission);
}

[[nodiscard]] MaterialLibrary::MaterialTextureRef toRef(const aether::TextureRef& r,
                                                        const std::filesystem::path& libraryDir) {
    std::filesystem::path texturePath(r.path);
    if (!texturePath.empty() && texturePath.is_relative()) {
        // A library in a subdirectory naturally refers to ../textures. Prefer that declaring
        // library's directory when the file exists there; otherwise leave the path relative so
        // SceneLoader's established scene-directory then assets-directory fallback still applies.
        const std::filesystem::path local = (libraryDir / texturePath).lexically_normal();
        std::error_code ec;
        if (std::filesystem::exists(local, ec)) {
            texturePath = local;
        }
    }
    MaterialLibrary::MaterialTextureRef ref;
    ref.path = texturePath.string();
    ref.colorSpace = toHarmonia(r.colorSpace);
    ref.sampling = TextureSampling{
        .addressU = toHarmonia(r.wrapU), .addressV = toHarmonia(r.wrapV), .filter = toHarmonia(r.filter)};
    ref.uvScale = r.uvScale;
    ref.uvRotation = r.uvRotation;
    ref.uvTranslation = r.uvTranslation;
    ref.projection = toHarmonia(r.projection);
    return ref;
}

/// The texture-metadata row of a material's maps, in slot order (MaterialLibrary::textureRefSlots):
/// one GpuTextureMeta per bound map from its UV transform and projection; the identity for an
/// unbound map or one with the identity lookup. Appends the row to @p textureMetadata when any
/// entry differs from the identity, and returns the material addressing it: fuzzRoughPad.y is the
/// row plus one, fuzzRoughPad.z is 1 when any map projects (box, sphere, tube).
[[nodiscard]] Material withTextureMetadata(Material&& material,
                                           const MaterialLibrary::MaterialTextureRefs& refs,
                                           std::vector<GpuTextureMeta>& textureMetadata) {
    std::array<GpuTextureMeta, kMaterialTextureSlots> row;
    bool anyMetadata = false;
    bool anyProjection = false;
    for (const auto& [slot, refMember] : MaterialLibrary::textureRefSlots()) {
        const MaterialLibrary::MaterialTextureRef& ref = refs.*refMember;
        if (ref.empty()) {
            continue;
        }
        GpuTextureMeta& meta = row[slot];
        const float radians = ref.uvRotation * kDegreesToRadians;
        meta.uvScaleRotation = sm::float4{ref.uvScale.x, ref.uvScale.y, std::cos(radians), std::sin(radians)};
        meta.uvTranslationProjection =
            sm::float4{ref.uvTranslation.x, ref.uvTranslation.y, static_cast<float>(ref.projection), 0.0f};
        anyMetadata = anyMetadata || !meta.isIdentity();
        anyProjection = anyProjection || ref.projection != TextureProjection::UV;
    }
    if (!anyMetadata) {
        return std::move(material); // no row: fuzzRoughPad.y stays 0, the identity lookup everywhere
    }
    GpuMaterial gpu = material.gpu();
    gpu.fuzzRoughPad.y = static_cast<float>(textureMetadata.size() / kMaterialTextureSlots) + 1.0f;
    gpu.fuzzRoughPad.z = anyProjection ? 1.0f : 0.0f;
    textureMetadata.insert(textureMetadata.end(), row.begin(), row.end());
    return Material::fromGpu(gpu, material.hasConstantRadiance());
}

/// One entry per bindless map slot, in slot order (TextureSlot): the member of MaterialTextureRefs
/// that holds the map. The one place the slot-to-reference mapping lives.
constexpr std::array<MaterialLibrary::TextureRefSlot, kMaterialTextureSlots> kTextureRefSlots{{
    {0U, &MaterialLibrary::MaterialTextureRefs::base_color},
    {1U, &MaterialLibrary::MaterialTextureRefs::normal},
    {2U, &MaterialLibrary::MaterialTextureRefs::orm},
    {3U, &MaterialLibrary::MaterialTextureRefs::emission},
    {4U, &MaterialLibrary::MaterialTextureRefs::coat_normal},
    {5U, &MaterialLibrary::MaterialTextureRefs::tangent},
    {6U, &MaterialLibrary::MaterialTextureRefs::coat_tangent},
    {7U, &MaterialLibrary::MaterialTextureRefs::opacity},
    {8U, &MaterialLibrary::MaterialTextureRefs::coat_weight},
    {9U, &MaterialLibrary::MaterialTextureRefs::transmission_weight},
    {10U, &MaterialLibrary::MaterialTextureRefs::subsurface_color},
    {11U, &MaterialLibrary::MaterialTextureRefs::subsurface_weight},
    {12U, &MaterialLibrary::MaterialTextureRefs::transmission_color},
    {13U, &MaterialLibrary::MaterialTextureRefs::transmission_scatter},
    {14U, &MaterialLibrary::MaterialTextureRefs::emission_luminance},
    {15U, &MaterialLibrary::MaterialTextureRefs::fuzz_weight},
    {16U, &MaterialLibrary::MaterialTextureRefs::specular_roughness},
    {17U, &MaterialLibrary::MaterialTextureRefs::base_metalness},
    {18U, &MaterialLibrary::MaterialTextureRefs::base_weight},
    {19U, &MaterialLibrary::MaterialTextureRefs::base_diffuse_roughness},
    {20U, &MaterialLibrary::MaterialTextureRefs::specular_weight},
    {21U, &MaterialLibrary::MaterialTextureRefs::specular_color},
    {22U, &MaterialLibrary::MaterialTextureRefs::specular_roughness_anisotropy},
    {23U, &MaterialLibrary::MaterialTextureRefs::specular_ior},
    {24U, &MaterialLibrary::MaterialTextureRefs::transmission_depth},
    {25U, &MaterialLibrary::MaterialTextureRefs::transmission_scatter_anisotropy},
    {26U, &MaterialLibrary::MaterialTextureRefs::transmission_dispersion_scale},
    {27U, &MaterialLibrary::MaterialTextureRefs::transmission_dispersion_abbe_number},
    {28U, &MaterialLibrary::MaterialTextureRefs::subsurface_radius},
    {29U, &MaterialLibrary::MaterialTextureRefs::subsurface_radius_scale},
    {30U, &MaterialLibrary::MaterialTextureRefs::subsurface_scatter_anisotropy},
    {31U, &MaterialLibrary::MaterialTextureRefs::coat_color},
    {32U, &MaterialLibrary::MaterialTextureRefs::coat_roughness},
    {33U, &MaterialLibrary::MaterialTextureRefs::coat_roughness_anisotropy},
    {34U, &MaterialLibrary::MaterialTextureRefs::coat_ior},
    {35U, &MaterialLibrary::MaterialTextureRefs::coat_darkening},
    {36U, &MaterialLibrary::MaterialTextureRefs::fuzz_color},
    {37U, &MaterialLibrary::MaterialTextureRefs::fuzz_roughness},
    {38U, &MaterialLibrary::MaterialTextureRefs::thin_film_weight},
    {39U, &MaterialLibrary::MaterialTextureRefs::thin_film_thickness},
    {40U, &MaterialLibrary::MaterialTextureRefs::thin_film_ior},
}};
static_assert(kTextureRefSlots.size() == kMaterialTextureSlots);
static_assert(kTextureRefSlots.back().first == kMaterialTextureSlots - 1U);

} // namespace

// ── MaterialLibrary ───────────────────────────────────────────────────────

std::span<const MaterialLibrary::TextureRefSlot> MaterialLibrary::textureRefSlots() noexcept {
    return kTextureRefSlots;
}

bool MaterialLibrary::load(const std::filesystem::path& path,
                           harmonia::utils::ColorSpace::WorkingColorSpace workingSpace,
                           const scene_reader::ISceneReader& reader) {
    const auto parsed = reader.readMaterialLibrary(path);
    if (!parsed) {
        core::Logger::error("MaterialLibrary: cannot open '{}'", path.string());
        return false;
    }

    const std::filesystem::path libraryDir = std::filesystem::absolute(path).lexically_normal().parent_path();
    for (const auto& [name, desc] : *parsed) {
        MaterialTextureRefs refs;
        refs.base_color = toRef(desc.map_base_color, libraryDir);
        refs.normal = toRef(desc.map_geometry_normal, libraryDir);
        refs.orm = toRef(desc.map_orm, libraryDir);
        refs.emission = toRef(desc.map_emission_color, libraryDir);
        refs.coat_normal = toRef(desc.map_geometry_coat_normal, libraryDir);
        refs.tangent = toRef(desc.map_geometry_tangent, libraryDir);
        refs.coat_tangent = toRef(desc.map_geometry_coat_tangent, libraryDir);
        refs.opacity = toRef(desc.map_geometry_opacity, libraryDir);
        refs.coat_weight = toRef(desc.map_coat_weight, libraryDir);
        refs.transmission_weight = toRef(desc.map_transmission_weight, libraryDir);
        refs.subsurface_color = toRef(desc.map_subsurface_color, libraryDir);
        refs.subsurface_weight = toRef(desc.map_subsurface_weight, libraryDir);
        refs.transmission_color = toRef(desc.map_transmission_color, libraryDir);
        refs.transmission_scatter = toRef(desc.map_transmission_scatter, libraryDir);
        refs.emission_luminance = toRef(desc.map_emission_luminance, libraryDir);
        refs.fuzz_weight = toRef(desc.map_fuzz_weight, libraryDir);
        // The two inputs map_orm packs have maps of their own; bound, a map replaces that input's
        // ORM channel (surface.slang reads them after the ORM map).
        refs.specular_roughness = toRef(desc.map_specular_roughness, libraryDir);
        refs.base_metalness = toRef(desc.map_base_metalness, libraryDir);
        // The maps of the inputs that had none (slots 18-40), in slot order.
        refs.base_weight = toRef(desc.map_base_weight, libraryDir);
        refs.base_diffuse_roughness = toRef(desc.map_base_diffuse_roughness, libraryDir);
        refs.specular_weight = toRef(desc.map_specular_weight, libraryDir);
        refs.specular_color = toRef(desc.map_specular_color, libraryDir);
        refs.specular_roughness_anisotropy = toRef(desc.map_specular_roughness_anisotropy, libraryDir);
        refs.specular_ior = toRef(desc.map_specular_ior, libraryDir);
        refs.transmission_depth = toRef(desc.map_transmission_depth, libraryDir);
        refs.transmission_scatter_anisotropy = toRef(desc.map_transmission_scatter_anisotropy, libraryDir);
        refs.transmission_dispersion_scale = toRef(desc.map_transmission_dispersion_scale, libraryDir);
        refs.transmission_dispersion_abbe_number = toRef(desc.map_transmission_dispersion_abbe_number, libraryDir);
        refs.subsurface_radius = toRef(desc.map_subsurface_radius, libraryDir);
        refs.subsurface_radius_scale = toRef(desc.map_subsurface_radius_scale, libraryDir);
        refs.subsurface_scatter_anisotropy = toRef(desc.map_subsurface_scatter_anisotropy, libraryDir);
        refs.coat_color = toRef(desc.map_coat_color, libraryDir);
        refs.coat_roughness = toRef(desc.map_coat_roughness, libraryDir);
        refs.coat_roughness_anisotropy = toRef(desc.map_coat_roughness_anisotropy, libraryDir);
        refs.coat_ior = toRef(desc.map_coat_ior, libraryDir);
        refs.coat_darkening = toRef(desc.map_coat_darkening, libraryDir);
        refs.fuzz_color = toRef(desc.map_fuzz_color, libraryDir);
        refs.fuzz_roughness = toRef(desc.map_fuzz_roughness, libraryDir);
        refs.thin_film_weight = toRef(desc.map_thin_film_weight, libraryDir);
        refs.thin_film_thickness = toRef(desc.map_thin_film_thickness, libraryDir);
        refs.thin_film_ior = toRef(desc.map_thin_film_ior, libraryDir);

        // The material's texture-metadata row (the per-map UV transform and projection) while the
        // references are at hand: the material addresses the row the loader hands to the scene.
        Material material = withTextureMetadata(buildMaterial(desc, workingSpace), refs, m_textureMetadata);
        m_materials.insert_or_assign(name, std::move(material));
        m_textureRefs.insert_or_assign(name, std::move(refs));
    }

    core::Logger::info(
        "MaterialLibrary: loaded {} material(s) from '{}'", m_materials.size(), path.filename().string());
    return true;
}

std::optional<Material> MaterialLibrary::get(const std::string& name) const {
    const auto it = m_materials.find(name);
    return it != m_materials.end() ? std::optional{it->second} : std::nullopt;
}

Material MaterialLibrary::getOrDefault(const std::string& name) const {
    return get(name).value_or(Material::diffuse(sm::float3{0.8f, 0.8f, 0.8f}));
}

std::optional<MaterialLibrary::MaterialTextureRefs> MaterialLibrary::textureRefs(const std::string& name) const {
    const auto it = m_textureRefs.find(name);
    return it != m_textureRefs.end() ? std::optional{it->second} : std::nullopt;
}

void MaterialLibrary::patchTextureIndex(const std::string& name, std::uint32_t slot, std::uint32_t idx) {
    const auto it = m_materials.find(name);
    if (it != m_materials.end())
        it->second.setTextureIndex(slot, idx);
}

} // namespace harmonia::scene
