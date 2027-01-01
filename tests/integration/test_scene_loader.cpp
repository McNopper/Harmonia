#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <limits>
#include <slang-math/slang-math.hpp>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "aether/format/ObjImporter.hpp"
#include "aether/types/OpacityMicromap.hpp"
#include "harmonia/app/App.hpp"
#include "harmonia/core/Barrier.hpp"
#include "harmonia/scene/MaterialLibrary.hpp"
#include "harmonia/scene/SceneLoader.hpp"
#include "harmonia/scene_reader/AetherSceneReader.hpp"

namespace {

class RecordingSceneBuilder final : public harmonia::scene::ISceneBuilder {
  public:
    std::uint32_t addMaterial(harmonia::scene::Material&& mat) override {
        const auto& c = mat.gpu().baseColorWeight;
        materialColors.emplace_back(c.x, c.y, c.z); // oracle for the material-resolution tests
        ++materialCount;
        return static_cast<std::uint32_t>(materialCount - 1);
    }

    std::uint32_t addTexture(harmonia::scene::Texture&& /*texture*/) override {
        ++textureCount;
        return static_cast<std::uint32_t>(textureCount - 1);
    }

    std::uint32_t addMesh(const harmonia::DeviceContext& /*ctx*/,
                          const harmonia::core::CommandPool& /*pool*/,
                          harmonia::scene::MeshData&& data,
                          const harmonia::scene::MeshOpacity& /*opacity*/,
                          std::string_view /*name*/) override {
        if (data.vertices.empty() || data.indices.empty()) {
            return std::numeric_limits<std::uint32_t>::max();
        }
        ++meshCount;
        return static_cast<std::uint32_t>(meshCount - 1);
    }

    const aether::OpacityMicromapData& addOpacityMicromap(aether::OpacityMicromapData&& data) override {
        ommAssets.push_back(std::move(data));
        return ommAssets.back();
    }

    std::uint32_t addSphereMesh(const harmonia::DeviceContext& /*ctx*/,
                                const harmonia::core::CommandPool& /*pool*/,
                                float radius,
                                std::string_view /*name*/) override {
        if (radius <= 0.0F) {
            return std::numeric_limits<std::uint32_t>::max();
        }
        ++sphereMeshCount;
        return static_cast<std::uint32_t>(meshCount + sphereMeshCount - 1);
    }

    std::uint32_t addInstance(std::uint32_t meshIndex,
                              const harmonia::scene::Transform& /*transform*/,
                              std::uint32_t materialIdx,
                              bool matte) override {
        placements.emplace_back(meshIndex, materialIdx);
        matteFlags.push_back(matte);
        ++instanceCount;
        return static_cast<std::uint32_t>(instanceCount - 1);
    }

    std::size_t materialCount = 0;
    std::size_t textureCount = 0;
    std::size_t meshCount = 0;
    std::size_t sphereMeshCount = 0;
    std::size_t instanceCount = 0;
    std::vector<aether::OpacityMicromapData> ommAssets;
    std::vector<sm::float3> materialColors;                          // per material index
    std::vector<std::pair<std::uint32_t, std::uint32_t>> placements; // (mesh index, material index)
    std::vector<bool> matteFlags;
};

std::filesystem::path assetsDir() {
    return std::filesystem::path{AETHER_ASSETS_DIR};
}

TEST(SceneLoader, LoadsRealSceneAndProducesExpectedConfig) {
    RecordingSceneBuilder scene;
    const harmonia::DeviceContext dummyCtx{};
    const harmonia::core::CommandPool dummyPool{};

    const auto cfg = harmonia::scene::SceneLoader::load(
        assetsDir() / "cornell_classic.scene.toml", assetsDir(), scene, dummyCtx, dummyPool);

    ASSERT_TRUE(cfg.has_value());
    EXPECT_EQ(cfg->workingColorSpace, harmonia::utils::ColorSpace::WorkingColorSpace::LinRec2020);
    ASSERT_TRUE(cfg->spp.has_value());
    EXPECT_EQ(*cfg->spp, 64U);
    ASSERT_TRUE(cfg->maxDepth.has_value());
    EXPECT_EQ(*cfg->maxDepth, 8U);
    ASSERT_TRUE(cfg->cameraVfov.has_value());
    EXPECT_FLOAT_EQ(*cfg->cameraVfov, 39.1F);
    ASSERT_TRUE(cfg->cameraEv100.has_value());
    EXPECT_FLOAT_EQ(*cfg->cameraEv100, 7.0F);
    EXPECT_GT(scene.meshCount, 0U);
    // cornell_classic has 1 OBJ (split into N sub-meshes) + 2 boxes; every
    // registered mesh is placed exactly once, so instances == meshes.
    EXPECT_EQ(scene.instanceCount, scene.meshCount);
    EXPECT_GE(scene.instanceCount, 3U);
}

TEST(SceneLoader, MissingDeclaredMaterialLibraryFailsBeforeAnySceneContent) {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / "harmonia_scene_loader_missing_material_library";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const std::filesystem::path scenePath = dir / "missing_library.scene.toml";
    {
        std::ofstream out(scenePath);
        out << "material_libraries = [\"missing.materials.toml\"]\n"
               "\n[camera]\ntranslate = [0.0, 1.0, 4.0]\nrotate_x = -10.0\n";
    }

    const harmonia::DeviceContext dummyCtx{};
    const harmonia::core::CommandPool dummyPool{};
    RecordingSceneBuilder rejectedScene;
    const auto rejected = harmonia::scene::SceneLoader::load(scenePath, dir, rejectedScene, dummyCtx, dummyPool);
    EXPECT_FALSE(rejected.has_value()) << "a declared but unreadable material library invalidates the scene";
    EXPECT_EQ(rejectedScene.materialCount, 0U);
    EXPECT_EQ(rejectedScene.meshCount, 0U);
    EXPECT_EQ(rejectedScene.instanceCount, 0U);

    // Positive control: the identical scene loads as soon as its declared library exists.
    {
        std::ofstream library(dir / "missing.materials.toml");
        library << "model = \"openpbr\"\n"
                   "colorspace = \"lin_rec709_scene\"\n"
                   "[Red]\nbase_color = [1.0, 0.0, 0.0]\n";
    }
    RecordingSceneBuilder acceptedScene;
    const auto accepted = harmonia::scene::SceneLoader::load(scenePath, dir, acceptedScene, dummyCtx, dummyPool);
    EXPECT_TRUE(accepted.has_value());
    std::filesystem::remove_all(dir);
}

TEST(SceneLoader, AcesCgWorkingSpaceAndFullAcesViewAreSerializedSettings) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "harmonia_scene_loader_aces_settings";
    std::filesystem::create_directories(dir);
    const std::filesystem::path scenePath = dir / "aces.scene.toml";
    {
        std::ofstream out(scenePath);
        out << "[render]\nworking_color_space = \"lin_ap1_scene\"\n"
               "\n[tonemap]\ntonemapper = \"aces_1_0_sdr_video\"\n"
               "\n[camera]\ntranslate = [0.0, 1.0, 4.0]\nrotate_x = -10.0\n";
    }
    RecordingSceneBuilder scene;
    const harmonia::DeviceContext dummyCtx{};
    const harmonia::core::CommandPool dummyPool{};
    const auto cfg = harmonia::scene::SceneLoader::load(scenePath, assetsDir(), scene, dummyCtx, dummyPool);
    ASSERT_TRUE(cfg.has_value());
    EXPECT_EQ(cfg->workingColorSpace, harmonia::utils::ColorSpace::WorkingColorSpace::LinAcesCg);
    ASSERT_TRUE(cfg->tonemapper.has_value());
    EXPECT_EQ(*cfg->tonemapper, 4U);
    std::filesystem::remove_all(dir);
}

TEST(SceneLoader, UnknownTonemapperStillFallsBackToDefault) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "harmonia_scene_loader_tonemap_fallback";
    std::filesystem::create_directories(dir);
    const std::filesystem::path scenePath = dir / "fallback.scene.toml";
    {
        std::ofstream out(scenePath);
        out << "[tonemap]\n";
        out << "tonemapper = \"unknown_tonemap\"\n";
        // Camera-presence contract (owner 2026-11-20): every loadable scene carries
        // a placement; this test's subject is the tonemapper fallback, so the scene
        // must otherwise be valid.
        out << "\n[camera]\ntranslate = [0.0, 1.0, 4.0]\nrotate_x = -10.0\nrotate_y = 0.0\n";
    }

    RecordingSceneBuilder scene;
    const harmonia::DeviceContext dummyCtx{};
    const harmonia::core::CommandPool dummyPool{};

    const auto cfg = harmonia::scene::SceneLoader::load(scenePath, assetsDir(), scene, dummyCtx, dummyPool);

    ASSERT_TRUE(cfg.has_value());
    EXPECT_FALSE(cfg->tonemapper.has_value());

    std::filesystem::remove_all(dir);
}

// Camera-presence contract (owner ruling 2026-11-20, Theia/PLAN "CAMERA PRESENCE
// CONTRACT"): a scene without a camera placement must fail the shared load - the
// private per-renderer fallbacks (Hyperion's Cornell constants, Theia's
// keep-internal-defaults path) were the bug this replaces. The scene below is
// otherwise valid (box mesh + instance), so the missing camera is the only reason
// the load fails.
TEST(SceneLoader, RejectsSceneWithoutCamera) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "harmonia_scene_loader_no_camera";
    std::filesystem::create_directories(dir);
    const std::filesystem::path scenePath = dir / "no_camera.scene.toml";
    {
        std::ofstream out(scenePath);
        out << "[[mesh]]\n"
               "name = \"box\"\n"
               "type = \"box\"\n"
               "half_extents = [1.0, 1.0, 1.0]\n"
               "\n"
               "[[instance]]\n"
               "mesh = \"box\"\n";
    }

    RecordingSceneBuilder scene;
    const harmonia::DeviceContext dummyCtx{};
    const harmonia::core::CommandPool dummyPool{};

    const auto cfg = harmonia::scene::SceneLoader::load(scenePath, assetsDir(), scene, dummyCtx, dummyPool);

    EXPECT_FALSE(cfg.has_value()) << "a scene without a camera placement must fail the load";
    std::filesystem::remove_all(dir);
}

// H-05 rejection test: the working color space is always scene-referred linear.
// An unknown token (typo) or a display-referred space (srgb_rec709_scene) must
// abort the scene load — silently defaulting would render the scene in a color
// space the assets were never converted into.
TEST(SceneLoader, UnsupportedWorkingColorSpaceFailsSceneLoad) {
    const std::array rejectedTokens{"lin_unknown_scene", "srgb_rec709_scene"};
    for (const std::string_view token : rejectedTokens) {
        const std::filesystem::path dir =
            std::filesystem::temp_directory_path() / "harmonia_scene_loader_working_space_reject";
        std::filesystem::create_directories(dir);
        const std::filesystem::path scenePath = dir / "reject.scene.toml";
        {
            std::ofstream out(scenePath);
            out << "[render]\n";
            out << "working_color_space = \"" << token << "\"\n";
        }

        RecordingSceneBuilder scene;
        const harmonia::DeviceContext dummyCtx{};
        const harmonia::core::CommandPool dummyPool{};

        const auto cfg = harmonia::scene::SceneLoader::load(scenePath, assetsDir(), scene, dummyCtx, dummyPool);

        ASSERT_FALSE(cfg.has_value()) << "working_color_space = '" << token << "' must fail the scene load";

        std::filesystem::remove_all(dir);
    }
}

TEST(SceneLoader, ParsesStageTogglesFromRenderPresetAndInlineOverride) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "harmonia_scene_loader_stage_toggles";
    std::filesystem::create_directories(dir / "presets");

    const std::filesystem::path presetPath = dir / "presets" / "render_stage_preset.toml";
    {
        std::ofstream preset(presetPath);
        preset << "enable_accumulation_stage = false\n";
        preset << "enable_denoiser_stage = false\n";
        preset << "enable_tonemapper_stage = true\n";
    }

    const std::filesystem::path scenePath = dir / "stage_toggles.scene.toml";
    {
        std::ofstream out(scenePath);
        out << "[render]\n";
        out << "reference = \"presets/render_stage_preset.toml\"\n";
        out << "enable_denoiser_stage = true\n";
        out << "stages.tonemapper = false\n";
        // Camera-presence contract (owner 2026-11-20): the test's subject is the
        // stage toggles, so the scene is otherwise made valid.
        out << "\n[camera]\ntranslate = [0.0, 1.0, 4.0]\nrotate_x = -10.0\nrotate_y = 0.0\n";
    }

    RecordingSceneBuilder scene;
    const harmonia::DeviceContext dummyCtx{};
    const harmonia::core::CommandPool dummyPool{};

    const auto cfg = harmonia::scene::SceneLoader::load(scenePath, assetsDir(), scene, dummyCtx, dummyPool);

    ASSERT_TRUE(cfg.has_value());
    ASSERT_TRUE(cfg->accumulationStageEnabled.has_value());
    EXPECT_FALSE(*cfg->accumulationStageEnabled);
    ASSERT_TRUE(cfg->denoiserStageEnabled.has_value());
    EXPECT_TRUE(*cfg->denoiserStageEnabled);
    ASSERT_TRUE(cfg->tonemapperStageEnabled.has_value());
    EXPECT_FALSE(*cfg->tonemapperStageEnabled);

    std::filesystem::remove_all(dir);
}

// A31: stage toggles and post_tonemap come from aether::SceneDesc via the reader port,
// never from SceneLoader re-reading the scene TOML; `reference` resolves in sceneDir then assetsDir.

TEST(SceneLoader, FeatureMatrixRequestsGreenScreenThroughTheLoader) {
    const harmonia::scene_reader::ISceneReader& reader = harmonia::scene_reader::aetherSceneReader();
    const std::filesystem::path featureMatrix = assetsDir() / "feature_matrix.scene.toml";

    // The reader's description already carries `[post_tonemap] renderer = "green_screen"`.
    std::string readerError;
    const auto desc = reader.readScene(featureMatrix, assetsDir(), &readerError);
    ASSERT_TRUE(desc.has_value()) << readerError;
    ASSERT_TRUE(desc->postTonemapRenderer.has_value());
    EXPECT_EQ(*desc->postTonemapRenderer, "green_screen");

    // SceneLoader::load produces SceneConfig::postTonemapRenderer from that description.
    // The shipped feature_matrix.scene.toml is a Blender format fixture with no camera placement
    // (SceneLoader's camera-presence contract refuses a camera-less scene), so a temp copy with
    // an added camera placement exercises the full loader path on the unchanged asset text.
    std::ifstream in(featureMatrix, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    ASSERT_FALSE(text.empty());
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / "harmonia_scene_loader_feature_matrix_green";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const std::filesystem::path scenePath = dir / "feature_matrix.scene.toml";
    {
        std::ofstream out(scenePath, std::ios::binary);
        out << text << "\n[camera]\ntranslate = [4.0, 3.0, 6.0]\nrotate_x = -22.0\nrotate_y = 30.0\nev100 = 12.0\n";
    }

    RecordingSceneBuilder scene;
    const harmonia::DeviceContext dummyCtx{};
    const harmonia::core::CommandPool dummyPool{};
    const auto cfg = harmonia::scene::SceneLoader::load(scenePath, assetsDir(), scene, dummyCtx, dummyPool);

    ASSERT_TRUE(cfg.has_value());
    ASSERT_TRUE(cfg->postTonemapRenderer.has_value());
    EXPECT_EQ(*cfg->postTonemapRenderer, "green_screen");
    EXPECT_EQ(cfg->spp, 128U);    // inline samples_per_pixel of feature_matrix overrides its preset
    EXPECT_EQ(cfg->maxDepth, 5U); // inline max_depth of feature_matrix
    EXPECT_EQ(cfg->accumulationStageEnabled, std::nullopt);
    EXPECT_EQ(cfg->denoiserStageEnabled, std::nullopt);
    EXPECT_EQ(cfg->tonemapperStageEnabled, std::nullopt);

    std::filesystem::remove_all(dir);
}

TEST(SceneLoader, SceneOutsideAssetsRootGetsRenderPresetFromAssetsDir) {
    // A24: a scene outside the assets root referencing `presets/preview.render.toml` gets the
    // preset's samples_per_pixel (64) and max_depth (8) through the reader's assetsDir search.
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "harmonia_scene_loader_a24_preset";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path scenePath = dir / "exported.scene.toml";
    {
        std::ofstream out(scenePath, std::ios::binary);
        out << "[render]\nreference = \"presets/preview.render.toml\"\n"
               "[camera]\ntranslate = [0.0, 1.0, 4.0]\nrotate_x = -10.0\n";
    }

    RecordingSceneBuilder scene;
    const harmonia::DeviceContext dummyCtx{};
    const harmonia::core::CommandPool dummyPool{};

    testing::internal::CaptureStdout();
    testing::internal::CaptureStderr();
    auto cfg = harmonia::scene::SceneLoader::load(scenePath, assetsDir(), scene, dummyCtx, dummyPool);
    const std::string log = testing::internal::GetCapturedStdout() + testing::internal::GetCapturedStderr();

    ASSERT_TRUE(cfg.has_value()) << log;
    EXPECT_EQ(cfg->spp, 64U) << log;
    EXPECT_EQ(cfg->maxDepth, 8U) << log;
    EXPECT_EQ(log.find("malformed render preset reference"), std::string::npos) << log;
    EXPECT_EQ(log.find("VUID-"), std::string::npos) << log;

    // Inline keys still override the preset now resolved through assetsDir.
    {
        std::ofstream out(scenePath, std::ios::binary);
        out << "[render]\n"
               "reference = \"presets/preview.render.toml\"\n"
               "samples_per_pixel = 16\n"
               "enable_accumulation_stage = false\n"
               "[camera]\ntranslate = [0.0, 1.0, 4.0]\nrotate_x = -10.0\n";
    }
    RecordingSceneBuilder scene2;
    const auto overridden = harmonia::scene::SceneLoader::load(scenePath, assetsDir(), scene2, dummyCtx, dummyPool);
    ASSERT_TRUE(overridden.has_value());
    EXPECT_EQ(overridden->spp, 16U);
    EXPECT_EQ(overridden->maxDepth, 8U);
    EXPECT_EQ(overridden->accumulationStageEnabled, std::optional<bool>{false});

    fs::remove_all(dir);
}

TEST(SceneLoader, MissingOrMalformedReferenceIsRefusedBeforeAnyContentWithReaderMessage) {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "harmonia_scene_loader_a31_refusal";
    const fs::path sceneDir = root / "scene";
    const fs::path assets = root / "assets";
    fs::remove_all(root);
    fs::create_directories(sceneDir);
    fs::create_directories(assets);

    const fs::path scenePath = sceneDir / "s.scene.toml";
    {
        std::ofstream lib(sceneDir / "m.materials.toml", std::ios::binary);
        lib << "model = \"openpbr\"\ncolorspace = \"lin_rec709_scene\"\n[Red]\nbase_color = [1.0, 0.0, 0.0]\n";
    }
    const fs::path presetRel = fs::path("presets") / "only_in_assets.render.toml";
    {
        std::ofstream out(scenePath, std::ios::binary);
        out << "material_libraries = [\"m.materials.toml\"]\n"
               "[render]\n"
            << "reference = \"" << presetRel.generic_string() << "\"\n"
            << "[camera]\ntranslate = [0.0, 1.0, 4.0]\nrotate_x = -10.0\n"
               "[[mesh]]\nname = \"box\"\ntype = \"box\"\nhalf_extents = [1.0, 1.0, 1.0]\n"
               "[[instance]]\nmesh = \"box\"\n";
    }

    const harmonia::scene_reader::ISceneReader& reader = harmonia::scene_reader::aetherSceneReader();
    const harmonia::DeviceContext dummyCtx{};
    const harmonia::core::CommandPool dummyPool{};

    // 1. Missing in both directories: refused with the reader's message, before any content.
    std::string readerError;
    ASSERT_FALSE(reader.readScene(scenePath, assets, &readerError).has_value());
    ASSERT_FALSE(readerError.empty());

    RecordingSceneBuilder rejectedScene;
    testing::internal::CaptureStderr();
    testing::internal::CaptureStdout();
    auto rejected = harmonia::scene::SceneLoader::load(scenePath, assets, rejectedScene, dummyCtx, dummyPool);
    const std::string log = testing::internal::GetCapturedStdout() + testing::internal::GetCapturedStderr();
    ASSERT_FALSE(rejected.has_value()) << log;
    EXPECT_EQ(rejected.error(), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_NE(log.find(readerError), std::string::npos) << log;
    EXPECT_EQ(log.find("malformed render preset reference"), std::string::npos) << log;
    EXPECT_EQ(rejectedScene.materialCount, 0U);
    EXPECT_EQ(rejectedScene.textureCount, 0U);
    EXPECT_EQ(rejectedScene.meshCount, 0U);
    EXPECT_EQ(rejectedScene.instanceCount, 0U);

    // Positive control on the SAME scene and reference: placing the preset in the assets directory
    // makes it load (proving the refusal above was caused by the missing reference, not the scene).
    fs::create_directories((assets / presetRel).parent_path());
    {
        std::ofstream p(assets / presetRel, std::ios::binary);
        p << "samples_per_pixel = 32\nmax_depth = 6\n";
    }
    RecordingSceneBuilder acceptedScene;
    const auto accepted = harmonia::scene::SceneLoader::load(scenePath, assets, acceptedScene, dummyCtx, dummyPool);
    ASSERT_TRUE(accepted.has_value());
    EXPECT_EQ(accepted->spp, 32U);
    EXPECT_EQ(accepted->maxDepth, 6U);
    EXPECT_GT(acceptedScene.materialCount, 0U);
    EXPECT_GT(acceptedScene.instanceCount, 0U);

    // 2. Malformed preset in assets directory: refused (no fallback to inline keys), nothing loaded.
    {
        std::ofstream p(assets / presetRel, std::ios::binary);
        p << "samples_per_pixel = [broken\n";
    }
    ASSERT_FALSE(reader.readScene(scenePath, assets, &readerError).has_value());
    ASSERT_NE(readerError.find("is not valid TOML: "), std::string::npos) << readerError;
    RecordingSceneBuilder badPresetScene;
    testing::internal::CaptureStderr();
    testing::internal::CaptureStdout();
    rejected = harmonia::scene::SceneLoader::load(scenePath, assets, badPresetScene, dummyCtx, dummyPool);
    const std::string badLog = testing::internal::GetCapturedStdout() + testing::internal::GetCapturedStderr();
    ASSERT_FALSE(rejected.has_value()) << badLog;
    EXPECT_NE(badLog.find(readerError), std::string::npos) << badLog;
    EXPECT_EQ(badPresetScene.materialCount, 0U);
    EXPECT_EQ(badPresetScene.meshCount, 0U);
    EXPECT_EQ(badPresetScene.instanceCount, 0U);

    fs::remove_all(root);
}

namespace {

/// Minimal clear renderer for the capture-level refusal receipt (must render cleanly on the positive control).
class ClearProbeRenderer final : public harmonia::app::IRenderer {
  public:
    void record(VkCommandBuffer cmd, const harmonia::app::RenderTarget& target) noexcept override {
        const auto barrier =
            harmonia::core::imageBarrier(target.image,
                                         frames == 0 ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL,
                                         VK_IMAGE_LAYOUT_GENERAL,
                                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                         VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                                         VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                                         VK_ACCESS_2_TRANSFER_WRITE_BIT);
        harmonia::core::pipelineBarrier(cmd, std::span{&barrier, 1});
        const VkClearColorValue color{.float32 = {0.25F, 0.25F, 0.25F, 1.0F}};
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, target.image, VK_IMAGE_LAYOUT_GENERAL, &color, 1, &range);
        ++frames;
    }
    bool onResize(VkExtent2D) noexcept override {
        frames = 0;
        return true;
    }
    const char* name() const noexcept override { return "ClearProbeRenderer"; }
    VkPipelineStageFlags2 outputStageMask() const noexcept override { return VK_PIPELINE_STAGE_2_TRANSFER_BIT; }
    VkAccessFlags2 outputAccessMask() const noexcept override { return VK_ACCESS_2_TRANSFER_WRITE_BIT; }

  private:
    std::uint32_t frames = 0;
};

class RefusalCaptureApp final : public harmonia::app::App {
  protected:
    bool onInitialize() override { return true; }
    bool onSceneLoaded(const harmonia::scene::SceneLoader::SceneConfig&) override { return true; }
    harmonia::app::IRenderer& renderer() noexcept override { return m_renderer; }
    harmonia::scene::ISceneBuilder& sceneBuilder() noexcept override { return m_scene; }

  private:
    ClearProbeRenderer m_renderer;
    RecordingSceneBuilder m_scene;
};

} // namespace

TEST(SceneLoader, MissingReferenceRefusesCaptureWithReaderMessageAndWritesNoFiles) {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "harmonia_scene_loader_a31_capture_refusal";
    const fs::path assets = root / "assets";
    fs::remove_all(root);
    fs::create_directories(assets);

    const fs::path scenePath = root / "s.scene.toml";
    {
        std::ofstream out(scenePath, std::ios::binary);
        out << "[render]\nreference = \"presets/capture_only.render.toml\"\n"
               "[camera]\ntranslate = [0.0, 1.0, 4.0]\nrotate_x = -10.0\n";
    }

    harmonia::app::App::Config cfg;
    cfg.width = cfg.height = 16;
    cfg.sceneFile = scenePath;
    cfg.assetsDir = assets;
    cfg.outputFile = root / "out.exr";
    cfg.offscreenFrames = 1;
    cfg.validation = true;
    cfg.noPostfx = true;
    cfg.stages = {.accumulation = true, .denoiser = false, .tonemapper = false};

    std::string readerError;
    ASSERT_FALSE(harmonia::scene_reader::aetherSceneReader().readScene(scenePath, assets, &readerError).has_value());

    std::string log;
    testing::internal::CaptureStdout();
    testing::internal::CaptureStderr();
    int exitCode = 0;
    {
        RefusalCaptureApp app;
        exitCode = app.run(harmonia::app::App::Config(cfg));
    }
    log = testing::internal::GetCapturedStdout() + testing::internal::GetCapturedStderr();

    EXPECT_NE(exitCode, 0) << log;
    EXPECT_FALSE(fs::exists(root / "out.exr")) << log;
    EXPECT_FALSE(fs::exists(root / "out.png")) << log;
    EXPECT_NE(log.find(readerError), std::string::npos) << log;
    EXPECT_EQ(log.find("malformed render preset reference"), std::string::npos) << log;

    // Positive control: the preset becomes reachable via assetsDir, and the capture writes its images.
    fs::create_directories(assets / "presets");
    {
        std::ofstream p(assets / "presets" / "capture_only.render.toml", std::ios::binary);
        p << "samples_per_pixel = 1\nmax_depth = 2\n";
    }
    testing::internal::CaptureStdout();
    testing::internal::CaptureStderr();
    {
        RefusalCaptureApp app;
        exitCode = app.run(harmonia::app::App::Config(cfg));
    }
    log = testing::internal::GetCapturedStdout() + testing::internal::GetCapturedStderr();
    ASSERT_EQ(exitCode, 0) << log;
    EXPECT_TRUE(fs::exists(root / "out.exr")) << log;
    EXPECT_TRUE(fs::exists(root / "out.png")) << log;
    EXPECT_EQ(log.find("VUID-"), std::string::npos) << log;
    EXPECT_EQ(log.find("malformed render preset reference"), std::string::npos) << log;

    fs::remove_all(root);
}

// ── Per-sub-mesh material resolution ─────────────────────────────────────────
// A multi-material OBJ splits into sub-meshes at every `usemtl`. A Blender
// export names all of them after their object, so only the `usemtl` label tells
// them apart - a scene's per-sub-mesh keys must address either label.

/// Name a library color by its dominant channel. The primaries survive the
/// working-space conversion identifiable; the neutral fallback does not.
std::string classify(const sm::float3& c) {
    if (c.x > c.y && c.x > c.z) {
        return "R";
    }
    if (c.y > c.x && c.y > c.z) {
        return "G";
    }
    if (c.z > c.x && c.z > c.y) {
        return "B";
    }
    return "N";
}

void writeQuadObj(const std::filesystem::path& path);

TEST(GroupMaterialLoader, ResolvesPerSubmeshByUsemtlLabelThenGroupName) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "harmonia_group_materials";
    fs::create_directories(dir);
    {
        std::ofstream obj(dir / "part.obj");
        // A Blender-style multi-material export: one object, one usemtl per slot.
        obj << "o Part\n"
               "v 0 0 0\n"
               "v 1 0 0\n"
               "v 0 1 0\n"
               "v 2 0 0\n"
               "v 3 0 0\n"
               "v 2 1 0\n"
               "vn 0 0 1\n"
               "usemtl Frame\n"
               "f 1//1 2//1 3//1\n"
               "usemtl Glass\n"
               "f 4//1 5//1 6//1\n";
    }
    {
        std::ofstream lib(dir / "m.materials.toml");
        lib << "model = \"openpbr\"\n"
               "colorspace = \"lin_rec709_scene\"\n"
               "\n[Fallback]\n"
               "base_color = [0.1, 0.1, 0.1]\n"
               "\n[Red]\n"
               "base_color = [0.9, 0.05, 0.05]\n"
               "\n[Green]\n"
               "base_color = [0.05, 0.9, 0.05]\n"
               "\n[Blue]\n"
               "base_color = [0.05, 0.05, 0.9]\n";
    }
    {
        std::ofstream scn(dir / "s.scene.toml");
        scn << "material_libraries = \"m.materials.toml\"\n"
               "\n"
               "[camera]\n"
               "translate = [0.0, 1.0, 4.0]\n"
               "rotate_x = -10.0\n"
               "rotate_y = 0.0\n"
               "\n"
               "[[mesh]]\n"
               "name = \"part\"\n"
               "path = \"part.obj\"\n"
               "\n"
               "[[node]]\n"
               "id = \"by_usemtl\"\n"
               "mesh = \"part\"\n"
               "material = \"Fallback\"\n"
               "materials = { Frame = \"Red\", Glass = \"Green\" }\n"
               "\n"
               "[[node]]\n"
               "id = \"by_group\"\n"
               "matte = true\n"
               "mesh = \"part\"\n"
               "material = \"Fallback\"\n"
               "materials = { Part = \"Blue\" }\n"
               "\n"
               "[[node]]\n"
               "id = \"usemtl_wins\"\n"
               "mesh = \"part\"\n"
               "material = \"Fallback\"\n"
               "materials = { Part = \"Blue\", Glass = \"Green\" }\n"
               "\n"
               // A key naming no sub-mesh: diagnosed, the whole-mesh material stands.
               "[[node]]\n"
               "id = \"unknown_key\"\n"
               "mesh = \"part\"\n"
               "material = \"Fallback\"\n"
               "materials = { NoSuchGroup = \"Red\" }\n";
    }

    RecordingSceneBuilder scene;
    const harmonia::DeviceContext dummyCtx{};
    const harmonia::core::CommandPool dummyPool{};
    const auto cfg = harmonia::scene::SceneLoader::load(dir / "s.scene.toml", dir, scene, dummyCtx, dummyPool);

    ASSERT_TRUE(cfg.has_value());
    ASSERT_EQ(scene.meshCount, 2U) << "one sub-mesh per usemtl";
    ASSERT_EQ(scene.placements.size(), 8U) << "two sub-meshes per node";

    std::string resolved;
    for (const auto& [meshIndex, materialIdx] : scene.placements) {
        ASSERT_LT(materialIdx, scene.materialColors.size());
        resolved += classify(scene.materialColors[materialIdx]);
    }
    //                by_usemtl | by_group | usemtl_wins | unknown_key
    EXPECT_EQ(resolved, "RGBBBGNN");
    ASSERT_EQ(scene.matteFlags.size(), 8U);
    for (std::size_t i = 0; i < scene.matteFlags.size(); ++i) {
        EXPECT_EQ(scene.matteFlags[i], i == 2U || i == 3U) << "submesh " << i;
    }
    fs::remove_all(dir);
}

TEST(SceneLoader, RejectsPartiallyOpaqueMatte) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "harmonia_matte_opacity";
    fs::create_directories(dir);
    writeQuadObj(dir / "q.obj");
    {
        std::ofstream lib(dir / "m.materials.toml");
        lib << "model = \"openpbr\"\n"
               "colorspace = \"lin_rec709_scene\"\n"
               "[Cutout]\n"
               "geometry_opacity = 0.5\n";
    }
    {
        std::ofstream scene(dir / "s.scene.toml");
        scene << "material_libraries = \"m.materials.toml\"\n"
                 "[camera]\n"
                 "translate = [0.0, 0.0, 4.0]\n"
                 "rotate = [0.0, 0.0, 0.0, 1.0]\n"
                 "[[mesh]]\n"
                 "name = \"q\"\n"
                 "path = \"q.obj\"\n"
                 "[[node]]\n"
                 "id = \"matte\"\n"
                 "mesh = \"q\"\n"
                 "material = \"Cutout\"\n"
                 "matte = true\n";
    }
    RecordingSceneBuilder scene;
    const harmonia::DeviceContext dummyCtx{};
    const harmonia::core::CommandPool dummyPool{};
    const auto cfg = harmonia::scene::SceneLoader::load(dir / "s.scene.toml", dir, scene, dummyCtx, dummyPool);
    ASSERT_FALSE(cfg.has_value());
    EXPECT_TRUE(scene.matteFlags.empty());
    fs::remove_all(dir);
}

// ── ANI4: skin coverage binding (parser validates all but the vertex count,
// which only the import knows - these run against the recording builder, no GPU).

// Mini OBJ: unit quad, full v/vt/vn face refs -> 4 deduplicated vertices.
void writeQuadObj(const std::filesystem::path& path) {
    std::ofstream out(path);
    out << "v 0 0 0\n"
           "v 1 0 0\n"
           "v 1 1 0\n"
           "v 0 1 0\n"
           "vt 0 0\n"
           "vt 1 0\n"
           "vt 1 1\n"
           "vt 0 1\n"
           "vn 0 0 1\n"
           "f 1/1/1 2/2/1 3/3/1\n"
           "f 1/1/1 3/3/1 4/4/1\n";
}

std::size_t quadVertexCount(const std::filesystem::path& path) {
    const auto groups = aether::ObjImporter::parse(path);
    if (!groups) {
        return 0;
    }
    std::size_t total = 0;
    for (const aether::MeshGroup& g : *groups) {
        total += g.mesh.vertices.size();
    }
    return total;
}

TEST(SceneLoader, MaterialTexturePathsPreferTheDeclaringLibraryDirectory) {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "harmonia_material_library_texture_origin";
    fs::remove_all(root);
    fs::create_directories(root / "materials");
    fs::create_directories(root / "textures");
    std::ofstream(root / "textures" / "present.png") << "existence is sufficient for path ownership";
    {
        std::ofstream lib(root / "materials" / "m.materials.toml");
        lib << "model = \"openpbr\"\n"
               "colorspace = \"lin_rec709_scene\"\n"
               "[Mapped]\n"
               "map_base_color = \"../textures/present.png\"\n"
               "map_geometry_normal = \"../textures/missing.png\"\n";
    }
    harmonia::scene::MaterialLibrary library;
    ASSERT_TRUE(library.load(root / "materials" / "m.materials.toml"));
    const auto refs = library.textureRefs("Mapped");
    ASSERT_TRUE(refs.has_value());
    EXPECT_EQ(refs->base_color.path, (root / "textures" / "present.png").lexically_normal().string());
    EXPECT_EQ(refs->normal.path, "../textures/missing.png") << "the scene/assets fallback remains available";
    fs::remove_all(root);
}

TEST(SceneLoader, MissingDeclaredTextureFailsInsteadOfPublishingDefaultMaterial) {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "harmonia_scene_loader_missing_texture";
    fs::remove_all(root);
    fs::create_directories(root / "materials");
    writeQuadObj(root / "q.obj");
    {
        std::ofstream lib(root / "materials" / "m.materials.toml");
        lib << "model = \"openpbr\"\n"
               "colorspace = \"lin_rec709_scene\"\n"
               "[Mapped]\n"
               "map_base_color = \"../textures/missing.png\"\n";
    }
    {
        std::ofstream scene(root / "s.scene.toml");
        scene << "material_libraries = [\"materials/m.materials.toml\"]\n"
                 "[camera]\ntranslate = [0.0, 1.0, 4.0]\nrotate_x = -10.0\n"
                 "[[mesh]]\nname = \"q\"\npath = \"q.obj\"\n"
                 "[[instance]]\nmesh = \"q\"\nmaterial = \"Mapped\"\n";
    }
    RecordingSceneBuilder scene;
    const harmonia::DeviceContext dummyCtx{};
    const harmonia::core::CommandPool dummyPool{};
    const auto cfg = harmonia::scene::SceneLoader::load(root / "s.scene.toml", root, scene, dummyCtx, dummyPool);
    EXPECT_FALSE(cfg.has_value());
    EXPECT_EQ(scene.meshCount, 1U) << "the mesh phase precedes texture binding";
    EXPECT_EQ(scene.instanceCount, 0U) << "no instance with a default substitute material is published";
    fs::remove_all(root);
}

/// Skin scene over the quad; @p rows extra bone rows override the exact count
/// (0 = exact coverage) so the mismatch path can be driven deliberately.
std::string skinSceneToml(std::size_t vertexCount, std::ptrdiff_t rowDelta) {
    const std::size_t rows = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(vertexCount) + rowDelta);
    std::ostringstream os;
    // Camera-presence contract (owner 2026-11-20): fixtures that must LOAD carry a
    // placement, so the tests keep judging their own subjects (vertex coverage) -
    // the contract does not bend for fixtures, fixtures adapt to the contract.
    os << "[camera]\n"
          "translate = [0.0, 1.0, 4.0]\n"
          "rotate_x = -10.0\n"
          "rotate_y = 0.0\n"
          "\n"
          "[[mesh]]\n"
          "name = \"q\"\n"
          "path = \"q.obj\"\n"
          "\n"
          "[[node]]\n"
          "id = \"root\"\n"
          "\n"
          "[[node]]\n"
          "id = \"part\"\n"
          "mesh = \"q\"\n"
          "\n"
          "[[skin]]\n"
          "node = \"part\"\n"
          "joints = [\"root\"]\n"
          "inverse_bind = [[1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]]\n"
          "bone_indices = [";
    for (std::size_t v = 0; v < rows; ++v) {
        os << (v == 0 ? "\n  " : ",\n  ") << "[0, 0, 0, 0]";
    }
    os << "\n]\nbone_weights = [";
    for (std::size_t v = 0; v < rows; ++v) {
        os << (v == 0 ? "\n  " : ",\n  ") << "[1, 0, 0, 0]";
    }
    os << "\n]\n";
    return os.str();
}

TEST(SkinLoader, AcceptsExactVertexCoverage) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "harmonia_skin_cover_ok";
    fs::create_directories(dir);
    writeQuadObj(dir / "q.obj");
    const std::size_t count = quadVertexCount(dir / "q.obj");
    ASSERT_GT(count, 0U);
    {
        std::ofstream scn(dir / "s.scene.toml");
        scn << skinSceneToml(count, 0);
    }

    RecordingSceneBuilder scene;
    const harmonia::DeviceContext dummyCtx{};
    const harmonia::core::CommandPool dummyPool{};
    const auto cfg = harmonia::scene::SceneLoader::load(dir / "s.scene.toml", dir, scene, dummyCtx, dummyPool);

    EXPECT_TRUE(cfg.has_value());
    EXPECT_EQ(scene.meshCount, 1U);
    EXPECT_EQ(scene.instanceCount, 1U);
    fs::remove_all(dir);
}

TEST(SkinLoader, RejectsVertexCoverageMismatch) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "harmonia_skin_cover_bad";
    fs::create_directories(dir);
    writeQuadObj(dir / "q.obj");
    const std::size_t count = quadVertexCount(dir / "q.obj");
    ASSERT_GT(count, 0U);
    {
        std::ofstream scn(dir / "s.scene.toml");
        scn << skinSceneToml(count, +1); // one vertex too many
    }

    RecordingSceneBuilder scene;
    const harmonia::DeviceContext dummyCtx{};
    const harmonia::core::CommandPool dummyPool{};
    const auto cfg = harmonia::scene::SceneLoader::load(dir / "s.scene.toml", dir, scene, dummyCtx, dummyPool);

    EXPECT_FALSE(cfg.has_value()) << "coverage mismatch must fail the load";
    fs::remove_all(dir);
}

TEST(SkinLoader, RejectsProceduralSphereSkin) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "harmonia_skin_sphere";
    fs::create_directories(dir);
    {
        std::ofstream scn(dir / "s.scene.toml");
        scn << "[[mesh]]\n"
               "name = \"ball\"\n"
               "type = \"sphere\"\n"
               "radius = 0.5\n"
               "\n"
               "[[node]]\n"
               "id = \"root\"\n"
               "\n"
               "[[node]]\n"
               "id = \"part\"\n"
               "mesh = \"ball\"\n"
               "\n"
               "[[skin]]\n"
               "node = \"part\"\n"
               "joints = [\"root\"]\n"
               "inverse_bind = [[1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]]\n"
               "bone_indices = [[0, 0, 0, 0]]\n"
               "bone_weights = [[1, 0, 0, 0]]\n"
               "\n"
               // Camera-presence contract (owner 2026-11-20): the scene must be valid
               // apart from its subject, so the sphere-skin rejection stays the
               // reason this load fails (camera check runs before import).
               "[camera]\n"
               "translate = [0.0, 1.0, 4.0]\n"
               "rotate_x = -10.0\n"
               "rotate_y = 0.0\n";
    }

    RecordingSceneBuilder scene;
    const harmonia::DeviceContext dummyCtx{};
    const harmonia::core::CommandPool dummyPool{};
    const auto cfg = harmonia::scene::SceneLoader::load(dir / "s.scene.toml", dir, scene, dummyCtx, dummyPool);

    EXPECT_FALSE(cfg.has_value()) << "procedural sphere meshes carry no stable count - rejected";
    fs::remove_all(dir);
}

// ── ANI5: morph coverage binding (the row COUNT binds to the import) ────────

/// Morph scene over the quad (no nodes needed - [[morph]] references the mesh);
/// @p rowDelta skews the authored rows away from the exact vertex count.
std::string morphSceneToml(std::size_t vertexCount, std::ptrdiff_t rowDelta) {
    const std::size_t rows = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(vertexCount) + rowDelta);
    std::ostringstream os;
    // Camera-presence contract (owner 2026-11-20): same rationale as skinSceneToml -
    // the loadable shape carries a placement so the morph tests judge row counts.
    os << "[camera]\n"
          "translate = [0.0, 1.0, 4.0]\n"
          "rotate_x = -10.0\n"
          "rotate_y = 0.0\n"
          "\n"
          "[[mesh]]\n"
          "name = \"q\"\n"
          "path = \"q.obj\"\n"
          "\n"
          "[[instance]]\n"
          "mesh = \"q\"\n"
          "\n"
          "[[morph]]\n"
          "mesh = \"q\"\n"
          "name = \"bulge\"\n"
          "deltas = [";
    for (std::size_t v = 0; v < rows; ++v) {
        os << (v == 0 ? "\n  " : ",\n  ") << "[0, 0, 1]";
    }
    os << "\n]\n";
    return os.str();
}

TEST(MorphLoader, AcceptsExactVertexCoverage) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "harmonia_morph_cover_ok";
    fs::create_directories(dir);
    writeQuadObj(dir / "q.obj");
    const std::size_t count = quadVertexCount(dir / "q.obj");
    ASSERT_GT(count, 0U);
    {
        std::ofstream scn(dir / "s.scene.toml");
        scn << morphSceneToml(count, 0);
    }

    RecordingSceneBuilder scene;
    const harmonia::DeviceContext dummyCtx{};
    const harmonia::core::CommandPool dummyPool{};
    const auto cfg = harmonia::scene::SceneLoader::load(dir / "s.scene.toml", dir, scene, dummyCtx, dummyPool);

    EXPECT_TRUE(cfg.has_value());
    EXPECT_EQ(scene.meshCount, 1U);
    fs::remove_all(dir);
}

TEST(MorphLoader, RejectsVertexCoverageMismatch) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "harmonia_morph_cover_bad";
    fs::create_directories(dir);
    writeQuadObj(dir / "q.obj");
    const std::size_t count = quadVertexCount(dir / "q.obj");
    ASSERT_GT(count, 0U);
    {
        std::ofstream scn(dir / "s.scene.toml");
        scn << morphSceneToml(count, +1); // one vertex too many
    }

    RecordingSceneBuilder scene;
    const harmonia::DeviceContext dummyCtx{};
    const harmonia::core::CommandPool dummyPool{};
    const auto cfg = harmonia::scene::SceneLoader::load(dir / "s.scene.toml", dir, scene, dummyCtx, dummyPool);

    EXPECT_FALSE(cfg.has_value()) << "morph row count must bind to the imported vertex count";
    fs::remove_all(dir);
}

// ── Relative asset paths ─────────────────────────────────────────────────────

TEST(SceneLoader, ResolvesRelativePathsAgainstTheSceneDirectoryThenTheAssetsDir) {
    // A Blender export is one folder: the scene, its meshes and its material
    // library. The assets scenes share live in the assets directory. A relative
    // path in the scene names the scene's own folder first, the assets
    // directory second.
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "harmonia_scene_relative_paths";
    const fs::path assets = root / "assets";
    const fs::path exported = root / "export";
    fs::create_directories(assets);
    fs::create_directories(exported);
    writeQuadObj(exported / "own.obj");
    writeQuadObj(assets / "shared.obj");
    {
        std::ofstream lib(exported / "m.materials.toml");
        lib << "model = \"openpbr\"\n"
               "colorspace = \"lin_rec709_scene\"\n"
               "\n[Red]\n"
               "base_color = [0.9, 0.05, 0.05]\n";
    }
    {
        std::ofstream scn(exported / "s.scene.toml");
        scn << "material_libraries = \"m.materials.toml\"\n"
               "\n"
               "[camera]\n"
               "translate = [0.0, 1.0, 4.0]\n"
               "rotate_x = -10.0\n"
               "rotate_y = 0.0\n"
               "\n"
               "[[mesh]]\n"
               "name = \"own\"\n"
               "path = \"own.obj\"\n"
               "\n"
               "[[mesh]]\n"
               "name = \"shared\"\n"
               "path = \"shared.obj\"\n"
               "\n"
               "[[node]]\n"
               "id = \"a\"\n"
               "mesh = \"own\"\n"
               "material = \"Red\"\n"
               "\n"
               "[[node]]\n"
               "id = \"b\"\n"
               "mesh = \"shared\"\n"
               "material = \"Red\"\n";
    }

    RecordingSceneBuilder scene;
    const harmonia::DeviceContext dummyCtx{};
    const harmonia::core::CommandPool dummyPool{};
    // The assets directory holds neither the scene nor the export's own files.
    const auto cfg = harmonia::scene::SceneLoader::load(exported / "s.scene.toml", assets, scene, dummyCtx, dummyPool);

    ASSERT_TRUE(cfg.has_value());
    EXPECT_EQ(scene.meshCount, 2U) << "the own mesh from the scene's folder, the shared one from the assets dir";
    ASSERT_EQ(scene.placements.size(), 2U);
    for (const auto& [meshIndex, materialIdx] : scene.placements) {
        // The library came from the export's folder - unknown, the material would be the neutral default.
        EXPECT_EQ(classify(scene.materialColors.at(materialIdx)), "R");
    }
    fs::remove_all(root);
}

} // namespace
