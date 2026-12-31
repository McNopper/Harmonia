// CPU-only: the texture-sampling vocabulary of the scene (the TextureSampling key of the sampler
// cache), the one "is this material textured" predicate over all 41 bindless slots, and the
// texture-metadata rows the material library builds from the Aether format.

#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <set>
#include <slang-math/slang-math.hpp>
#include <span>
#include <string>

#include "harmonia/GpuTypes.hpp"
#include "harmonia/scene/Material.hpp"
#include "harmonia/scene/MaterialLibrary.hpp"
#include "harmonia/scene/Texture.hpp"

namespace {

namespace scene = harmonia::scene;
using harmonia::GpuMaterial;
using harmonia::GpuTextureMeta;
using harmonia::TextureProjection;
using scene::TextureAddressMode;
using scene::TextureFilter;
using scene::TextureSampling;

struct LibraryFixture {
    std::filesystem::path file = std::filesystem::temp_directory_path() / "harmonia_texture_metadata.materials.toml";
    scene::MaterialLibrary lib;
    bool loaded = false;

    explicit LibraryFixture(std::string_view body) {
        {
            std::ofstream out(file);
            out << body;
        }
        loaded = lib.load(file, harmonia::utils::ColorSpace::WorkingColorSpace::LinRec2020);
    }
    ~LibraryFixture() { std::filesystem::remove(file); }
};

} // namespace

/// Every map slot, 0 to 40, flips the predicate; the three lanes after the last slot are none.
TEST(HasAnyTextureSlot, EverySlotCountsAndNothingElseDoes) {
    const scene::Material plain = scene::Material::diffuse(sm::float3{0.5F});
    EXPECT_FALSE(harmonia::hasAnyTextureSlot(plain.gpu()));
    // A zero-initialized GpuMaterial binds texture 0 in every slot (the shaders' convention: a stack-built
    // material must unbind its slots itself), so it counts as textured.
    EXPECT_TRUE(harmonia::hasAnyTextureSlot(GpuMaterial{}));
    for (std::uint32_t slot = 0U; slot < harmonia::kMaterialTextureSlots; ++slot) {
        SCOPED_TRACE("slot " + std::to_string(slot));
        scene::Material textured = plain;
        textured.setTextureIndex(slot, 7U);
        EXPECT_TRUE(harmonia::hasAnyTextureSlot(textured.gpu()));
        EXPECT_EQ(textured.textureIndex(slot), 7U);
        textured.setTextureIndex(slot, harmonia::kNoTexture);
        EXPECT_FALSE(harmonia::hasAnyTextureSlot(textured.gpu()));
    }
    scene::Material beyond = plain;
    beyond.setTextureIndex(harmonia::kMaterialTextureSlots, 1U); // ignored: out of range
    EXPECT_FALSE(harmonia::hasAnyTextureSlot(beyond.gpu()));
    // The predicate reads a const material and the first bound slot is enough.
    const GpuMaterial last = scene::Material::fromGpu(([] {
                                 scene::Material m = scene::Material::diffuse(sm::float3{0.5F});
                                 m.setTextureIndex(harmonia::kMaterialTextureSlots - 1U, 3U);
                                 return m.gpu();
                             })())
                                 .gpu();
    EXPECT_TRUE(harmonia::hasAnyTextureSlot(last));
}

/// The GpuTextureMeta record and the row addressing of GpuMaterial::fuzzRoughPad.
TEST(GpuTextureMeta, DefaultIsTheIdentityAndTheRowLaneDefaultsToNone) {
    const GpuTextureMeta identity;
    EXPECT_EQ(sizeof(GpuTextureMeta), 32U);
    EXPECT_TRUE(identity.isIdentity());
    EXPECT_FLOAT_EQ(identity.uvScaleRotation.x, 1.0F);
    EXPECT_FLOAT_EQ(identity.uvScaleRotation.y, 1.0F);
    EXPECT_FLOAT_EQ(identity.uvScaleRotation.z, 1.0F) << "cos 0";
    EXPECT_FLOAT_EQ(identity.uvScaleRotation.w, 0.0F) << "sin 0";
    EXPECT_FLOAT_EQ(identity.uvTranslationProjection.z, 0.0F) << "the uv projection";
    const GpuMaterial material;
    EXPECT_FLOAT_EQ(material.fuzzRoughPad.y, 0.0F) << "zero-initialized: no row";
    EXPECT_FLOAT_EQ(material.fuzzRoughPad.z, 0.0F) << "no projection";
    EXPECT_FLOAT_EQ(scene::Material::diffuse(sm::float3{0.5F}).gpu().fuzzRoughPad.y, 0.0F);
    EXPECT_FLOAT_EQ(scene::Material::glass().gpu().fuzzRoughPad.y, 0.0F);
    EXPECT_EQ(static_cast<std::uint32_t>(TextureProjection::UV), 0U);
    EXPECT_EQ(static_cast<std::uint32_t>(TextureProjection::Box), 1U);
    EXPECT_EQ(static_cast<std::uint32_t>(TextureProjection::Sphere), 2U);
    EXPECT_EQ(static_cast<std::uint32_t>(TextureProjection::Tube), 3U);
}

/// The material library turns the Aether TextureRef of every map into the scene's vocabulary:
/// the sampling of each reference, one texture-metadata row per material that needs one (in the
/// order of loading), and the material's row address and projection flag.
TEST(MaterialLibrary, BuildsTheTextureMetadataRowsFromTheAetherRefs) {
    LibraryFixture f{"[Plain]\nbase_color = [0.5, 0.5, 0.5]\n"
                     "\n[Turned]\nmap_base_color = \"c.png\"\nmap_base_color_uv_scale = [4.0, 2.0]\n"
                     "map_base_color_uv_rotation = 90.0\nmap_base_color_uv_translation = [0.25, 0.75]\n"
                     "map_base_color_wrap_u = \"clamp\"\nmap_base_color_filter = \"nearest\"\n"
                     "\n[Wrapped]\nmap_orm = \"o.png\"\nmap_orm_wrap_v = \"mirror\"\n"
                     "\n[Projected]\nmap_thin_film_ior = \"i.png\"\nmap_thin_film_ior_projection = \"tube\"\n"};
    ASSERT_TRUE(f.loaded);
    ASSERT_EQ(f.lib.size(), 4U);
    const std::span<const GpuTextureMeta> rows = f.lib.textureMetadata();
    ASSERT_EQ(rows.size(), 2U * harmonia::kMaterialTextureSlots) << "Turned and Projected need a row; Wrapped's "
                                                                    "wrap mode is sampler metadata";

    // The parser hands its materials over in the order of a hash map: which material owns which row
    // is not fixed, but a material's lane names its row and the rows are the lanes in order.
    const GpuMaterial turned = f.lib.get("Turned")->gpu();
    const GpuMaterial projected = f.lib.get("Projected")->gpu();
    EXPECT_EQ((std::set<float>{turned.fuzzRoughPad.y, projected.fuzzRoughPad.y}), (std::set<float>{1.0F, 2.0F}))
        << "the two rows, addressed as row plus one";
    EXPECT_FLOAT_EQ(turned.fuzzRoughPad.z, 0.0F) << "the uv projection only";
    EXPECT_FLOAT_EQ(projected.fuzzRoughPad.z, 1.0F) << "a projection other than uv";
    EXPECT_FLOAT_EQ(f.lib.get("Plain")->gpu().fuzzRoughPad.y, 0.0F);
    EXPECT_FLOAT_EQ(f.lib.get("Wrapped")->gpu().fuzzRoughPad.y, 0.0F);
    const auto rowOf = [](const GpuMaterial& material) {
        return static_cast<std::size_t>(material.fuzzRoughPad.y) - 1U;
    };
    const std::size_t turnedRow = rowOf(turned) * harmonia::kMaterialTextureSlots;
    const std::size_t projectedRow = rowOf(projected) * harmonia::kMaterialTextureSlots;

    const GpuTextureMeta& baseColor = rows[turnedRow];
    EXPECT_FLOAT_EQ(baseColor.uvScaleRotation.x, 4.0F);
    EXPECT_FLOAT_EQ(baseColor.uvScaleRotation.y, 2.0F);
    EXPECT_NEAR(baseColor.uvScaleRotation.z, 0.0F, 1.0e-7F) << "cos 90 degrees";
    EXPECT_NEAR(baseColor.uvScaleRotation.w, 1.0F, 1.0e-7F) << "sin 90 degrees";
    EXPECT_FLOAT_EQ(baseColor.uvTranslationProjection.x, 0.25F);
    EXPECT_FLOAT_EQ(baseColor.uvTranslationProjection.y, 0.75F);
    EXPECT_FLOAT_EQ(baseColor.uvTranslationProjection.z, 0.0F);
    for (std::uint32_t slot = 1U; slot < harmonia::kMaterialTextureSlots; ++slot) {
        EXPECT_TRUE(rows[turnedRow + slot].isIdentity()) << "slot " << slot << " of Turned has no map";
        const bool isSlot40 = slot == 40U;
        EXPECT_EQ(rows[projectedRow + slot].isIdentity(), !isSlot40) << "slot " << slot << " of Projected";
    }
    EXPECT_FLOAT_EQ(rows[projectedRow + 40U].uvTranslationProjection.z, 3.0F) << "thin_film_ior";
    EXPECT_FLOAT_EQ(f.lib.get("Turned")->gpu().fuzzRoughPad.x, 0.5F) << "fuzz_roughness keeps its lane";

    // The references carry the sampling for the loader and the transform for the record.
    const auto refs = f.lib.textureRefs("Turned");
    ASSERT_TRUE(refs.has_value());
    EXPECT_EQ(refs->base_color.sampling,
              (TextureSampling{.addressU = TextureAddressMode::Clamp,
                               .addressV = TextureAddressMode::Repeat,
                               .filter = TextureFilter::Nearest}));
    EXPECT_FLOAT_EQ(refs->base_color.uvRotation, 90.0F);
    EXPECT_FLOAT_EQ(refs->base_color.uvScale.x, 4.0F);
    EXPECT_FALSE(refs->base_color.identityLookup());
    const auto wrapped = f.lib.textureRefs("Wrapped");
    ASSERT_TRUE(wrapped.has_value());
    EXPECT_EQ(wrapped->orm.sampling.addressV, TextureAddressMode::Mirror);
    EXPECT_TRUE(wrapped->orm.identityLookup()) << "a wrap mode is not a transform";
    const auto projectedRef = f.lib.textureRefs("Projected");
    ASSERT_TRUE(projectedRef.has_value());
    EXPECT_EQ(projectedRef->thin_film_ior.projection, TextureProjection::Tube);
}

/// An identity written out in the file is no metadata: the material addresses no row.
TEST(MaterialLibrary, AuthoredIdentityMetadataNeedsNoRow) {
    LibraryFixture f{"[Explicit]\nmap_base_color = \"c.png\"\nmap_base_color_uv_scale = [1.0, 1.0]\n"
                     "map_base_color_uv_rotation = 0.0\nmap_base_color_uv_translation = [0.0, 0.0]\n"
                     "map_base_color_projection = \"uv\"\n"};
    ASSERT_TRUE(f.loaded);
    EXPECT_TRUE(f.lib.textureMetadata().empty());
    EXPECT_FLOAT_EQ(f.lib.get("Explicit")->gpu().fuzzRoughPad.y, 0.0F);
    EXPECT_FLOAT_EQ(f.lib.get("Explicit")->gpu().fuzzRoughPad.z, 0.0F);
}
