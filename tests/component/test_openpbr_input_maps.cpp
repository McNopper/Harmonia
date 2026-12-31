#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <initializer_list>
#include <slang-math/slang-math.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fixtures/ShaderDispatchFixture.hpp"
#include "harmonia/scene/MaterialLibrary.hpp"

namespace {

// ── Host: a material with every map bound lands on the expected slots ────────────────────────

struct Scratch {
    std::filesystem::path dir;

    explicit Scratch(std::string_view name)
        : dir(std::filesystem::temp_directory_path() / ("harmonia_openpbr_input_maps_" + std::string{name})) {
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
    }

    ~Scratch() { std::filesystem::remove_all(dir); }
};

using MaterialTextureRefs = harmonia::scene::MaterialLibrary::MaterialTextureRefs;
using MaterialTextureRef = harmonia::scene::MaterialLibrary::MaterialTextureRef;
using TextureSlot = harmonia::scene::TextureSlot;
using HarmoniaTextureColorSpace = harmonia::scene::TextureColorSpace;
using harmonia::kMaterialTextureSlots;

/// The "no texture" sentinel in all four lanes, as a value that fits a gtest macro argument.
constexpr sm::uint4 kNoTextureGroup{harmonia::kNoTexture,
                                    harmonia::kNoTexture,
                                    harmonia::kNoTexture,
                                    harmonia::kNoTexture};

/// One row per bindless slot: the slot, the `map_*` key of the Aether format it binds, the member
/// of MaterialTextureRefs that carries the map, and whether the map is a colour map (declared
/// sRGB by default; every other map is data).
struct SlotRow {
    std::uint32_t slot;
    const char* key;
    const MaterialTextureRef MaterialTextureRefs::* ref;
    bool color;
};

/// The expected layout: slots 0-17 at their historical positions, 18-40 appended in the order of
/// OpenPBR's parameter reference.
constexpr std::array<SlotRow, kMaterialTextureSlots> kSlotRows{{
    {0U, "map_base_color", &MaterialTextureRefs::base_color, true},
    {1U, "map_geometry_normal", &MaterialTextureRefs::normal, false},
    {2U, "map_orm", &MaterialTextureRefs::orm, false},
    {3U, "map_emission_color", &MaterialTextureRefs::emission, true},
    {4U, "map_geometry_coat_normal", &MaterialTextureRefs::coat_normal, false},
    {5U, "map_geometry_tangent", &MaterialTextureRefs::tangent, false},
    {6U, "map_geometry_coat_tangent", &MaterialTextureRefs::coat_tangent, false},
    {7U, "map_geometry_opacity", &MaterialTextureRefs::opacity, false},
    {8U, "map_coat_weight", &MaterialTextureRefs::coat_weight, false},
    {9U, "map_transmission_weight", &MaterialTextureRefs::transmission_weight, false},
    {10U, "map_subsurface_color", &MaterialTextureRefs::subsurface_color, true},
    {11U, "map_subsurface_weight", &MaterialTextureRefs::subsurface_weight, false},
    {12U, "map_transmission_color", &MaterialTextureRefs::transmission_color, true},
    {13U, "map_transmission_scatter", &MaterialTextureRefs::transmission_scatter, false},
    {14U, "map_emission_luminance", &MaterialTextureRefs::emission_luminance, false},
    {15U, "map_fuzz_weight", &MaterialTextureRefs::fuzz_weight, false},
    {16U, "map_specular_roughness", &MaterialTextureRefs::specular_roughness, false},
    {17U, "map_base_metalness", &MaterialTextureRefs::base_metalness, false},
    {18U, "map_base_weight", &MaterialTextureRefs::base_weight, false},
    {19U, "map_base_diffuse_roughness", &MaterialTextureRefs::base_diffuse_roughness, false},
    {20U, "map_specular_weight", &MaterialTextureRefs::specular_weight, false},
    {21U, "map_specular_color", &MaterialTextureRefs::specular_color, true},
    {22U, "map_specular_roughness_anisotropy", &MaterialTextureRefs::specular_roughness_anisotropy, false},
    {23U, "map_specular_ior", &MaterialTextureRefs::specular_ior, false},
    {24U, "map_transmission_depth", &MaterialTextureRefs::transmission_depth, false},
    {25U, "map_transmission_scatter_anisotropy", &MaterialTextureRefs::transmission_scatter_anisotropy, false},
    {26U, "map_transmission_dispersion_scale", &MaterialTextureRefs::transmission_dispersion_scale, false},
    {27U, "map_transmission_dispersion_abbe_number", &MaterialTextureRefs::transmission_dispersion_abbe_number, false},
    {28U, "map_subsurface_radius", &MaterialTextureRefs::subsurface_radius, false},
    {29U, "map_subsurface_radius_scale", &MaterialTextureRefs::subsurface_radius_scale, false},
    {30U, "map_subsurface_scatter_anisotropy", &MaterialTextureRefs::subsurface_scatter_anisotropy, false},
    {31U, "map_coat_color", &MaterialTextureRefs::coat_color, true},
    {32U, "map_coat_roughness", &MaterialTextureRefs::coat_roughness, false},
    {33U, "map_coat_roughness_anisotropy", &MaterialTextureRefs::coat_roughness_anisotropy, false},
    {34U, "map_coat_ior", &MaterialTextureRefs::coat_ior, false},
    {35U, "map_coat_darkening", &MaterialTextureRefs::coat_darkening, false},
    {36U, "map_fuzz_color", &MaterialTextureRefs::fuzz_color, true},
    {37U, "map_fuzz_roughness", &MaterialTextureRefs::fuzz_roughness, false},
    {38U, "map_thin_film_weight", &MaterialTextureRefs::thin_film_weight, false},
    {39U, "map_thin_film_thickness", &MaterialTextureRefs::thin_film_thickness, false},
    {40U, "map_thin_film_ior", &MaterialTextureRefs::thin_film_ior, false},
}};

} // namespace

/// The layout pins of this package: the first eighteen slots keep their positions, the maps of the
/// inputs that had none are appended (18-40), a slot out of range is ignored, and the material
/// struct grew by exactly the six new index groups.
TEST(OpenPbrInputMaps, GpuMaterialLayoutIsPinned) {
    static_assert(sizeof(harmonia::GpuMaterial) == 496);
    EXPECT_EQ(sizeof(harmonia::GpuMaterial), 496U);
    EXPECT_EQ(kMaterialTextureSlots, 41U);
    EXPECT_EQ(static_cast<std::uint32_t>(TextureSlot::BaseColor), 0U);
    EXPECT_EQ(static_cast<std::uint32_t>(TextureSlot::BaseMetalness), 17U);
    EXPECT_EQ(static_cast<std::uint32_t>(TextureSlot::BaseWeight), 18U);
    EXPECT_EQ(static_cast<std::uint32_t>(TextureSlot::ThinFilmIor), 40U);
    // The layout as the host and the shader mirror declare it: the groups textureIndices2..11
    // follow each other without padding, and the four geometry vectors close the struct.
    const harmonia::GpuMaterial gpu{};
    EXPECT_EQ(&gpu.textureIndices11 - &gpu.textureIndices2, 9);
    EXPECT_EQ(reinterpret_cast<const std::byte*>(&gpu.geometryNormal) -
                  reinterpret_cast<const std::byte*>(&gpu.textureIndices11),
              sizeof(sm::uint4));
    EXPECT_EQ(sizeof gpu - (reinterpret_cast<const std::byte*>(&gpu.textureIndices11) -
                            reinterpret_cast<const std::byte*>(&gpu)),
              5 * sizeof(sm::uint4));
}

/// A library whose material binds every map: each map is recorded with its path and its default
/// colour space, and a patched bindless index for a slot lands in that slot's group and lane.
TEST(OpenPbrInputMaps, EveryMapOfTheFormatBindsItsSlot) {
    Scratch scratch("binding");
    {
        std::ofstream lib(scratch.dir / "l.materials.toml");
        lib << "model = \"openpbr\"\ncolorspace = \"lin_rec709_scene\"\n\n[Everything]\n";
        for (const SlotRow& row : kSlotRows) {
            lib << row.key << " = \"" << row.slot << ".png\"\n";
        }
    }
    harmonia::scene::MaterialLibrary library;
    ASSERT_TRUE(
        library.load(scratch.dir / "l.materials.toml", harmonia::utils::ColorSpace::WorkingColorSpace::LinRec709));
    const auto refs = library.textureRefs("Everything");
    ASSERT_TRUE(refs.has_value());
    for (const SlotRow& row : kSlotRows) {
        SCOPED_TRACE("slot " + std::to_string(row.slot));
        const MaterialTextureRef& ref = (*refs).*row.ref;
        EXPECT_EQ(ref.path, std::to_string(row.slot) + ".png");
        EXPECT_EQ(ref.colorSpace,
                  row.color ? HarmoniaTextureColorSpace::SrgbRec709Scene : HarmoniaTextureColorSpace::Data);
        library.patchTextureIndex("Everything", row.slot, 100U + row.slot);
    }
    // Out of range: no write, and the getter reports no texture.
    library.patchTextureIndex("Everything", kMaterialTextureSlots, 7U);
    library.patchTextureIndex("Everything", 1000U, 7U);

    const auto material = library.get("Everything");
    ASSERT_TRUE(material.has_value());
    for (const SlotRow& row : kSlotRows) {
        SCOPED_TRACE("slot " + std::to_string(row.slot));
        EXPECT_EQ(material->textureIndex(row.slot), 100U + row.slot);
    }
    EXPECT_EQ(material->textureIndex(kMaterialTextureSlots), harmonia::kNoTexture);
    EXPECT_EQ(material->textureIndex(1000U), harmonia::kNoTexture);

    // The first eighteen positions are unchanged; the new groups follow contiguously.
    const harmonia::GpuMaterial& gpu = material->gpu();
    EXPECT_EQ(gpu.textureIndices, (sm::uint4{100U, 101U, 102U, 103U}));
    EXPECT_EQ(gpu.textureIndices2, (sm::uint4{104U, 105U, 106U, 107U}));
    EXPECT_EQ(gpu.textureIndices3, (sm::uint4{108U, 109U, 110U, 111U}));
    EXPECT_EQ(gpu.textureIndices4, (sm::uint4{112U, 113U, 114U, 115U}));
    EXPECT_EQ(gpu.textureIndices5, (sm::uint4{116U, 117U, 118U, 119U}));
    EXPECT_EQ(gpu.textureIndices6, (sm::uint4{120U, 121U, 122U, 123U}));
    EXPECT_EQ(gpu.textureIndices7, (sm::uint4{124U, 125U, 126U, 127U}));
    EXPECT_EQ(gpu.textureIndices8, (sm::uint4{128U, 129U, 130U, 131U}));
    EXPECT_EQ(gpu.textureIndices9, (sm::uint4{132U, 133U, 134U, 135U}));
    EXPECT_EQ(gpu.textureIndices10, (sm::uint4{136U, 137U, 138U, 139U}));
    EXPECT_EQ(gpu.textureIndices11,
              (sm::uint4{140U, harmonia::kNoTexture, harmonia::kNoTexture, harmonia::kNoTexture}));
}

/// A fresh material has no texture in any slot, including the new groups, and the factory
/// materials that set texture indices by hand agree with the getter.
TEST(OpenPbrInputMaps, FreshMaterialsBindNoTexture) {
    const harmonia::GpuMaterial gpu{};
    EXPECT_EQ(gpu.textureIndices5, kNoTextureGroup);
    EXPECT_EQ(gpu.textureIndices11, kNoTextureGroup);
    const harmonia::scene::Material material = harmonia::scene::Material::diffuse(sm::float3{0.8F, 0.8F, 0.8F});
    for (std::uint32_t slot = 0; slot < kMaterialTextureSlots + 4U; ++slot) {
        EXPECT_EQ(material.textureIndex(slot), harmonia::kNoTexture) << "slot " << slot;
    }
}

// ── GPU: applyOpenPbrTextureMaps resolves every connected input ──────────────────────────────

constexpr std::size_t kFields = 16U;
constexpr std::size_t kModes = 5U;

void expectField(const std::vector<sm::float4>& values, std::size_t mode, std::size_t field, sm::float4 expected) {
    const sm::float4 actual = values[mode * kFields + field];
    SCOPED_TRACE("mode " + std::to_string(mode) + ", field " + std::to_string(field));
    EXPECT_NEAR(actual.x, expected.x, 1.0e-6F);
    EXPECT_NEAR(actual.y, expected.y, 1.0e-6F);
    EXPECT_NEAR(actual.z, expected.z, 1.0e-6F);
    EXPECT_NEAR(actual.w, expected.w, 1.0e-6F);
}

/// The sixteen value fields of the baseline material of openpbr_input_maps_test.slang.
constexpr sm::float4 kBaseline[kFields] = {
    {0.1F, 0.2F, 0.3F, 1.0F},   // baseColorWeight
    {0.0F, 0.0F, 0.0F, 0.0F},   // baseMetalnessDiffRough
    {1.0F, 1.0F, 1.0F, 1.0F},   // specularColorWeight
    {0.3F, 0.0F, 1.5F, 0.0F},   // specularRoughAnisoIor
    {1.0F, 1.0F, 1.0F, 0.0F},   // transmissionColorWeight
    {0.0F, 0.0F, 0.0F, 20.0F},  // transmissionParams
    {0.0F, 0.0F, 0.0F, 0.0F},   // transmissionScatter
    {0.8F, 0.8F, 0.8F, 0.0F},   // subsurfaceColorWeight
    {1.0F, 0.5F, 0.25F, 0.01F}, // subsurfaceRadiusScale
    {500.0F, 1.4F, 0.0F, 0.0F}, // thinFilmParams
    {1.0F, 1.0F, 1.0F, 0.0F},   // coatColorWeight
    {0.0F, 0.0F, 1.6F, 1.0F},   // coatRoughAnisoIorDark
    {1.0F, 1.0F, 1.0F, 0.0F},   // fuzzColorWeight
    {0.5F, 0.0F, 0.0F, 0.0F},   // fuzzRoughPad
    {1.0F, 0.0F, 0.0F, 0.0F},   // opacityFlagsPad
    {1.0F, 1.0F, 1.0F, 0.0F},   // emissionColorLum
};

/// The baseline with the fields a mode's maps replace; the untouched fields prove that a map
/// writes its own input and nothing else.
std::array<sm::float4, kFields> baselineWith(std::initializer_list<std::pair<std::size_t, sm::float4>> replaced) {
    std::array<sm::float4, kFields> fields;
    for (std::size_t field = 0; field < kFields; ++field) {
        fields[field] = kBaseline[field];
    }
    for (const auto& [field, value] : replaced) {
        fields[field] = value;
    }
    return fields;
}

void expectMode(const std::vector<sm::float4>& values,
                std::size_t mode,
                const std::array<sm::float4, kFields>& expected) {
    for (std::size_t field = 0; field < kFields; ++field) {
        expectField(values, mode, field, expected[field]);
    }
}

TEST_F(ShaderDispatchFixture, OpenPbrInputMapsResolveEveryConnectedInput) {
    const auto values = runShader("openpbr_input_maps_test.spv", kModes * kFields);
    ASSERT_EQ(values.size(), kModes * kFields);

    // Mode 1, the control: no map bound, the baseline everywhere.
    expectMode(values, 1U, baselineWith({}));

    // Mode 0: every map of the inputs that had none is bound; lengths arrive in the input's
    // OpenPBR unit and are converted like the scalar (2 cm = 0.02 m, 0.5 um = 500 nm).
    expectMode(values,
               0U,
               baselineWith({
                   {0U, {0.1F, 0.2F, 0.3F, 0.5F}},    // base_weight 0.5
                   {1U, {0.0F, 0.75F, 0.0F, 0.0F}},   // base_diffuse_roughness 0.75
                   {2U, {0.9F, 0.8F, 0.7F, 0.25F}},   // specular_color, specular_weight 0.25
                   {3U, {0.3F, 0.6F, 1.0F, 0.0F}},    // anisotropy 0.6, IOR 0.5 raised to 1
                   {5U, {0.02F, 0.0F, 0.125F, 1.0F}}, // depth 2 cm, dispersion 0.125, Abbe 0.25 raised to 1
                   {6U, {0.0F, 0.0F, 0.0F, 0.375F}},  // transmission scatter anisotropy
                   {8U, {0.25F, 0.5F, 0.75F, 0.03F}}, // radius scale, radius 3 cm
                   {9U, {500.0F, 1.0F, 1.0F, 0.0F}},  // 0.5 um, IOR raised to 1, weight 1.5 saturated to 1
                   {10U, {0.6F, 0.7F, 0.8F, 0.0F}},   // coat_color
                   {11U, {0.2F, 0.4F, 1.0F, 0.9F}},   // coat roughness, anisotropy, IOR raised to 1, darkening
                   {12U, {0.3F, 0.2F, 0.1F, 0.0F}},   // fuzz_color
                   {13U, {0.7F, 0.0F, 0.0F, 0.0F}},   // fuzz roughness
                   {14U, {1.0F, 0.0F, -0.5F, 0.0F}},  // subsurface scatter anisotropy -0.5
               }));

    // Mode 2: texels outside the range of their input get the treatment of the scalar of that
    // input: saturate for the [0, 1] inputs, max 0 for specular_weight and the dispersion scale,
    // clamp to [-1, 1] for the phase anisotropies, the floor of 1 for the IORs and the Abbe
    // number, and nothing for the inputs the BSDF ranges itself.
    expectMode(values,
               2U,
               baselineWith({
                   {0U, {0.1F, 0.2F, 0.3F, 1.0F}},  // base_weight 1.5 saturated to 1
                   {1U, {0.0F, 1.5F, 0.0F, 0.0F}},  // base_diffuse_roughness verbatim
                   {2U, {2.0F, -1.0F, 0.5F, 1.5F}}, // specular_color verbatim; specular_weight 1.5 kept
                   {3U, {0.3F, 0.0F, 1.0F, 0.0F}},  // anisotropy -0.25 to 0; IOR 0.2 raised to 1
                   {5U, {0.02F, 0.0F, 0.0F, 1.0F}}, // dispersion scale -1 to 0; Abbe 0.25 raised to 1
                   {6U, {0.0F, 0.0F, 0.0F, -1.0F}}, // scatter anisotropy -1.5 clamped to -1
                   {8U, {1.0F, 0.0F, 0.0F, 0.03F}}, // radius scale verbatim, radius 3 cm
                   {9U, {0.0F, 1.0F, 1.0F, 0.0F}},  // thickness -0.5 um raised to 0; IOR to 1; weight to 1
                   {10U, {0.1F, 0.1F, 0.1F, 0.0F}}, // coat_color verbatim
                   {11U, {1.0F, 0.0F, 1.0F, 0.0F}}, // roughness to 1, anisotropy to 0, IOR to 1, darkening to 0
                   {13U, {1.0F, 0.0F, 0.0F, 0.0F}}, // fuzz roughness 2 to 1
                   {14U, {1.0F, 0.0F, 1.0F, 0.0F}}, // subsurface anisotropy 2 clamped to 1
               }));

    // Modes 3 and 4: the ORM convention inside the table-driven path, unchanged: G roughness,
    // B metalness, and the two per-input maps replace the ORM channel they name.
    expectMode(values,
               3U,
               baselineWith({
                   {3U, {0.4F, 0.0F, 1.5F, 0.0F}},
                   {1U, {0.6F, 0.0F, 0.0F, 0.0F}},
               }));
    expectMode(values,
               4U,
               baselineWith({
                   {3U, {0.1F, 0.0F, 1.5F, 0.0F}},
                   {1U, {0.2F, 0.0F, 0.0F, 0.0F}},
               }));
}
