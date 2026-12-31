// A material with every per-map metadata key of the Aether format (the UV transform, the wrap
// modes, the filter and the projection) loads through the shared SceneLoader: its image is bound
// once per distinct sampling, the textures borrow their samplers from the scene's cache, the
// per-map transform and projection reach the scene's texture-metadata table and the material
// addresses its row; a material without metadata addresses none. A scene builder that cannot hold
// the table refuses such a scene instead of rendering it with a table that does not exist.

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <limits>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "fixtures/VulkanTestFixture.hpp"
#include "harmonia/scene/MaterialLibrary.hpp"
#include "harmonia/scene/SceneLoader.hpp"
#include "harmonia/scene/Texture.hpp"

namespace {

namespace scene = harmonia::scene;
using harmonia::GpuMaterial;
using harmonia::GpuTextureMeta;
using harmonia::kMaterialTextureSlots;
using harmonia::TextureProjection;
using scene::TextureAddressMode;
using scene::TextureFilter;
using scene::TextureSampling;

std::filesystem::path fixture(const char* file) {
    return std::filesystem::path(HARMONIA_TEST_ASSETS_DIR) / "dds" / file;
}

/// Takes everything the loader hands over and keeps it for inspection.
class RecordingScene final : public scene::ISceneBuilder {
  public:
    std::uint32_t addMaterial(scene::Material&& mat) override {
        materials.push_back(mat.gpu());
        return static_cast<std::uint32_t>(materials.size() - 1U);
    }
    std::uint32_t addTexture(scene::Texture&& texture) override {
        textures.push_back(std::move(texture));
        return static_cast<std::uint32_t>(textures.size() - 1U);
    }
    std::uint32_t addMesh(const harmonia::DeviceContext&,
                          const harmonia::core::CommandPool&,
                          scene::MeshData&& data,
                          const scene::MeshOpacity&,
                          std::string_view) override {
        return data.vertices.empty() ? std::numeric_limits<std::uint32_t>::max() : meshes++;
    }
    const aether::OpacityMicromapData& addOpacityMicromap(aether::OpacityMicromapData&& data) override {
        return ommAssets.emplace_back(std::move(data));
    }
    std::uint32_t addSphereMesh(const harmonia::DeviceContext&,
                                const harmonia::core::CommandPool&,
                                float radius,
                                std::string_view) override {
        return radius <= 0.0F ? std::numeric_limits<std::uint32_t>::max() : meshes++;
    }
    std::uint32_t addInstance(std::uint32_t, const scene::Transform&, std::uint32_t materialIdx, bool) override {
        instanceMaterials.push_back(materialIdx);
        return static_cast<std::uint32_t>(instanceMaterials.size() - 1U);
    }
    scene::SamplerCache* samplerCache() noexcept override { return &samplers; }
    bool attachTextureMetadata(std::vector<GpuTextureMeta>&& rows) override {
        textureMetadata = std::move(rows);
        return true;
    }

    std::vector<GpuMaterial> materials;
    std::vector<scene::Texture> textures;
    std::vector<GpuTextureMeta> textureMetadata;
    std::vector<std::uint32_t> instanceMaterials;
    std::size_t meshes = 0;
    scene::SamplerCache samplers;
    std::vector<aether::OpacityMicromapData> ommAssets;
};

/// Writes the scene and its library into a temporary directory; the textures are the DDS fixture,
/// named by absolute path so the test needs no asset tree.
struct MetadataScene {
    std::filesystem::path dir = std::filesystem::temp_directory_path() / "harmonia_texture_metadata_scene";
    std::filesystem::path sceneFile;
    std::string image;

    explicit MetadataScene(bool withMetadata) {
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        image = fixture("bc7_checker16.dds").string();
        std::filesystem::path imagePath{image};
        image = imagePath.generic_string();
        sceneFile = dir / "metadata.scene.toml";
        {
            std::ofstream out(sceneFile);
            out << "material_libraries = [\"metadata.materials.toml\"]\n"
                   "\n[camera]\ntranslate = [0.0, 0.0, 8.0]\nrotate_x = 0.0\n"
                   "\n[[mesh]]\nname = \"box\"\ntype = \"box\"\nhalf_extents = [1.0, 1.0, 1.0]\n"
                   "\n[[instance]]\nmesh = \"box\"\nmaterial = \"Plain\"\n";
            if (withMetadata) {
                out << "\n[[instance]]\nmesh = \"box\"\nmaterial = \"Everything\"\ntranslate = [3.0, 0.0, 0.0]\n"
                       "\n[[instance]]\nmesh = \"box\"\nmaterial = \"OtherSampling\"\ntranslate = [-3.0, 0.0, 0.0]\n";
            }
        }
        {
            std::ofstream library(dir / "metadata.materials.toml");
            library << "[Plain]\nbase_color = [0.5, 0.5, 0.5]\n";
            if (withMetadata) {
                // Every metadata key of every kind, on four maps of one material.
                library << "\n[Everything]\n"
                        << "emission_luminance = 100.0\n"
                        << "map_base_color = \"" << image << "\"\n"
                        << "map_base_color_colorspace = \"data\"\n"
                        << "map_base_color_uv_scale = [2.0, 0.5]\n"
                        << "map_base_color_uv_rotation = 30.0\n"
                        << "map_base_color_uv_translation = [0.1, -0.2]\n"
                        << "map_base_color_wrap_u = \"mirror\"\n"
                        << "map_base_color_wrap_v = \"border\"\n"
                        << "map_base_color_filter = \"nearest\"\n"
                        << "map_base_color_projection = \"uv\"\n"
                        << "map_geometry_opacity = \"" << image << "\"\n"
                        << "map_geometry_opacity_colorspace = \"data\"\n"
                        << "map_geometry_opacity_projection = \"box\"\n"
                        << "map_emission_color = \"" << image << "\"\n"
                        << "map_emission_color_colorspace = \"data\"\n"
                        << "map_emission_color_projection = \"sphere\"\n"
                        << "map_emission_luminance = \"" << image << "\"\n"
                        << "map_emission_luminance_projection = \"tube\"\n"
                           // The same image with the default sampling except for clamp: another texture.
                           "\n[OtherSampling]\n"
                        << "map_base_color = \"" << image << "\"\n"
                        << "map_base_color_colorspace = \"data\"\n"
                        << "map_base_color_wrap_u = \"clamp\"\n";
            }
        }
    }
    ~MetadataScene() { std::filesystem::remove_all(dir); }
};

} // namespace

TEST_F(VulkanFixture, TextureMetadata_AMaterialWithEveryKeyLoadsAndBinds) {
    MetadataScene files{true};
    RecordingScene builder;
    const auto cfg = scene::SceneLoader::load(files.sceneFile, files.dir, builder, deviceCtx(), commandPool());
    ASSERT_TRUE(cfg.has_value()) << "a scene whose materials carry every metadata key must load";
    ASSERT_EQ(builder.materials.size(), 3U) << "Plain, Everything, OtherSampling";
    // The parser hands its materials over in hash-map order; the instances name them in file order.
    ASSERT_EQ(builder.instanceMaterials.size(), 3U);
    const std::uint32_t plainIdx = builder.instanceMaterials[0U];
    const std::uint32_t everythingIdx = builder.instanceMaterials[1U];
    const std::uint32_t otherIdx = builder.instanceMaterials[2U];
    const auto slotOf = [&](std::uint32_t materialIdx, std::uint32_t slot) {
        return scene::Material::fromGpu(builder.materials[materialIdx]).textureIndex(slot);
    };
    ASSERT_NE(slotOf(plainIdx, 0U), slotOf(everythingIdx, 0U)) << "Plain has no map, Everything has";

    // Three textures: the image under three samplings. The three maps of Everything sampled with
    // the default sampling (opacity, both emission maps) share one texture; its base colour has
    // its own sampling; OtherSampling's base colour clamps. One VkSampler per sampling.
    ASSERT_EQ(builder.textures.size(), 3U);
    EXPECT_EQ(builder.samplers.size(), 3U);
    const std::uint32_t baseColorTexture = slotOf(everythingIdx, 0U);
    const std::uint32_t defaultTexture = slotOf(everythingIdx, 7U);
    const std::uint32_t otherBaseColor = slotOf(otherIdx, 0U);
    EXPECT_NE(baseColorTexture, defaultTexture);
    EXPECT_NE(otherBaseColor, baseColorTexture);
    EXPECT_EQ(slotOf(everythingIdx, 3U), defaultTexture)
        << "map_emission_color shares the default-sampling texture of map_geometry_opacity";
    EXPECT_EQ(slotOf(everythingIdx, 14U), defaultTexture) << "map_emission_luminance too";
    EXPECT_EQ(slotOf(plainIdx, 0U), harmonia::kNoTexture);
    EXPECT_LT(baseColorTexture, 3U);
    EXPECT_LT(defaultTexture, 3U);
    EXPECT_LT(otherBaseColor, 3U);
    EXPECT_EQ(builder.textures[baseColorTexture].sampling(),
              (TextureSampling{.addressU = TextureAddressMode::Mirror,
                               .addressV = TextureAddressMode::Border,
                               .filter = TextureFilter::Nearest}));
    EXPECT_EQ(builder.textures[otherBaseColor].sampling(), (TextureSampling{.addressU = TextureAddressMode::Clamp}));
    EXPECT_EQ(builder.textures[defaultTexture].sampling(), TextureSampling{});
    EXPECT_NE(builder.textures[baseColorTexture].sampler(), builder.textures[otherBaseColor].sampler());
    EXPECT_NE(builder.textures[baseColorTexture].sampler(), builder.textures[defaultTexture].sampler());
    EXPECT_NE(builder.textures[otherBaseColor].sampler(), builder.textures[defaultTexture].sampler());
    EXPECT_NE(builder.textures[baseColorTexture].sampler(), VK_NULL_HANDLE);

    // The texture-metadata table: one row, for Everything; its material addresses it (row plus one)
    // and flags its projections; the two other materials address none.
    ASSERT_EQ(builder.textureMetadata.size(), kMaterialTextureSlots);
    const GpuMaterial& everything = builder.materials[everythingIdx];
    EXPECT_FLOAT_EQ(everything.fuzzRoughPad.y, 1.0F);
    EXPECT_FLOAT_EQ(everything.fuzzRoughPad.z, 1.0F);
    EXPECT_FLOAT_EQ(builder.materials[plainIdx].fuzzRoughPad.y, 0.0F);
    EXPECT_FLOAT_EQ(builder.materials[plainIdx].fuzzRoughPad.z, 0.0F);
    EXPECT_FLOAT_EQ(builder.materials[otherIdx].fuzzRoughPad.y, 0.0F) << "a wrap mode is sampler metadata, not a row";
    EXPECT_FLOAT_EQ(everything.fuzzRoughPad.x, 0.5F) << "fuzz_roughness keeps its lane";
    const GpuTextureMeta& baseColor = builder.textureMetadata[0U];
    EXPECT_FLOAT_EQ(baseColor.uvScaleRotation.x, 2.0F);
    EXPECT_FLOAT_EQ(baseColor.uvScaleRotation.y, 0.5F);
    EXPECT_NEAR(baseColor.uvScaleRotation.z, std::cos(0.523598775598298873F), 1.0e-6F) << "cos 30 degrees";
    EXPECT_NEAR(baseColor.uvScaleRotation.w, 0.5F, 1.0e-6F) << "sin 30 degrees";
    EXPECT_FLOAT_EQ(baseColor.uvTranslationProjection.x, 0.1F);
    EXPECT_FLOAT_EQ(baseColor.uvTranslationProjection.y, -0.2F);
    EXPECT_FLOAT_EQ(baseColor.uvTranslationProjection.z, 0.0F) << "the uv projection";
    const GpuTextureMeta identity{};
    EXPECT_EQ(builder.textureMetadata[1U].uvScaleRotation, identity.uvScaleRotation) << "geometry_normal: no map";
    EXPECT_FLOAT_EQ(builder.textureMetadata[7U].uvTranslationProjection.z, 1.0F) << "opacity: box";
    EXPECT_FLOAT_EQ(builder.textureMetadata[14U].uvTranslationProjection.z, 3.0F) << "emission luminance: tube";
    EXPECT_FLOAT_EQ(builder.textureMetadata[3U].uvTranslationProjection.z, 2.0F) << "emission colour: sphere";
    EXPECT_EQ(builder.textureMetadata[3U].uvScaleRotation, identity.uvScaleRotation) << "no transform on slot 3";
    EXPECT_EQ(builder.textureMetadata[16U].uvTranslationProjection, identity.uvTranslationProjection);
}
TEST_F(VulkanFixture, TextureMetadata_SceneWithoutMetadataHasNoTableAndOneSampler) {
    MetadataScene files{false};
    RecordingScene builder;
    const auto cfg = scene::SceneLoader::load(files.sceneFile, files.dir, builder, deviceCtx(), commandPool());
    ASSERT_TRUE(cfg.has_value());
    EXPECT_TRUE(builder.textureMetadata.empty()) << "no material has texture metadata: no row, a null table";
    EXPECT_EQ(builder.samplers.size(), 0U);
    EXPECT_EQ(builder.textures.size(), 0U);
}

/// The seams' defaults: a builder that owns no sampler cache (textures create their own samplers)
/// still loads a metadata-free scene; a builder that cannot hold the table refuses a scene that
/// needs it, before any material reaches it.
TEST_F(VulkanFixture, TextureMetadata_BuilderWithoutTheTableRefusesASceneThatNeedsIt) {
    class BareScene final : public scene::ISceneBuilder {
      public:
        std::uint32_t addMaterial(scene::Material&&) override { return materials++; }
        std::uint32_t addTexture(scene::Texture&&) override { return textures++; }
        const aether::OpacityMicromapData& addOpacityMicromap(aether::OpacityMicromapData&& data) override {
            return ommAssets.emplace_back(std::move(data));
        }
        std::uint32_t addMesh(const harmonia::DeviceContext&,
                              const harmonia::core::CommandPool&,
                              scene::MeshData&& data,
                              const scene::MeshOpacity&,
                              std::string_view) override {
            return data.vertices.empty() ? std::numeric_limits<std::uint32_t>::max() : meshes++;
        }
        std::uint32_t addSphereMesh(const harmonia::DeviceContext&,
                                    const harmonia::core::CommandPool&,
                                    float,
                                    std::string_view) override {
            return std::numeric_limits<std::uint32_t>::max();
        }
        std::uint32_t addInstance(std::uint32_t, const scene::Transform&, std::uint32_t, bool) override {
            return instances++;
        }
        std::size_t materials = 0;
        std::size_t textures = 0;
        std::size_t meshes = 0;
        std::size_t instances = 0;
        std::vector<aether::OpacityMicromapData> ommAssets;
    };

    MetadataScene plain{false};
    BareScene bare;
    EXPECT_TRUE(scene::SceneLoader::load(plain.sceneFile, plain.dir, bare, deviceCtx(), commandPool()).has_value())
        << "a scene without texture metadata needs no table";
    EXPECT_EQ(bare.materials, 1U);

    MetadataScene textured{false};
    {
        std::ofstream library(textured.dir / "metadata.materials.toml", std::ios::app);
        library << "\n[Turned]\nmap_base_color = \"" << textured.image
                << "\"\nmap_base_color_colorspace = \"data\"\nmap_base_color_uv_rotation = 90.0\n";
        std::ofstream out(textured.sceneFile, std::ios::app);
        out << "\n[[instance]]\nmesh = \"box\"\nmaterial = \"Turned\"\n";
    }
    BareScene refusing;
    const auto refused =
        scene::SceneLoader::load(textured.sceneFile, textured.dir, refusing, deviceCtx(), commandPool());
    EXPECT_FALSE(refused.has_value()) << "a UV transform needs the texture-metadata table";
    EXPECT_EQ(refusing.materials, 0U) << "nothing reaches a builder that cannot hold the table";
}
