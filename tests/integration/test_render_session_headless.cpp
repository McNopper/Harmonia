// Integration tests: the headless render session (the render interface's engine side).
//
// A RenderSession created without a window drives the same client the window host App
// drives. The client is built like the capture fixtures' renderer: a stub renderer that
// copies a known frame into the HDR image, behind an empty scene builder (the frame does
// not depend on the scene, so the manifest scene cornell_classic only has to load).
//
//   - the same client class and the same frame, driven through App (--output, a hidden
//     window) and through a window-less RenderSession, write the same files: every byte of
//     the PNG, the pixels and the header of the EXR - all but its two write-time stamps
//     (`capDate`, OpenEXR's, and `DateTime`, OpenImageIO's), the only data that differs
//     between two writes;
//   - no SDL subsystem is initialized on the headless path (SDL_WasInit before and after);
//   - no validation message reaches a messenger of the test's own;
//   - a second host shape: the session's renderSceneReferred() driven directly, frame by
//     frame, with the animation clock and the timeline values read back - no present path.

#include <volk/volk.h>

#include <SDL3/SDL.h>

#include <OpenImageIO/imageio.h>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <optional>
#include <random>
#include <slang-math/slang-math.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fixtures/EmptySceneBuilder.hpp"
#include "harmonia/app/App.hpp"
#include "harmonia/app/CliParser.hpp"
#include "harmonia/app/RenderSession.hpp"
#include "harmonia/core/Barrier.hpp"
#include "harmonia/core/Buffer.hpp"
#include "harmonia/core/OneShot.hpp"

namespace {

namespace app = harmonia::app;
using harmonia::DeviceContext;

constexpr std::uint32_t kWidth = 40U;
constexpr std::uint32_t kHeight = 24U;
constexpr std::uint32_t kFrames = 3U;
constexpr double kFps = 24.0;
constexpr const char* kScene = "cornell_classic";

// ---------------------------------------------------------------------------
// The frame and the renderer that writes it
// ---------------------------------------------------------------------------

using Frame = std::vector<sm::float4>;

/// A frame of its own: every pixel a different value, so that a wrong read-back,
/// a wrong extent or a wrong channel order cannot pass unnoticed.
[[nodiscard]] Frame frame() {
    std::mt19937 engine{20270101U};
    std::uniform_real_distribution<float> spread(0.0F, 2.0F);
    Frame pixels(static_cast<std::size_t>(kWidth) * kHeight);
    for (sm::float4& pixel : pixels) {
        pixel = sm::float4(spread(engine), spread(engine), spread(engine), 1.0F);
    }
    return pixels;
}

/// Copies the frame into the HDR image whenever it records.
class FrameRenderer final : public app::IRenderer {
  public:
    [[nodiscard]] bool setSource(const DeviceContext& ctx, const Frame& pixels) {
        const VkDeviceSize byteSize = pixels.size() * sizeof(sm::float4);
        auto staging = harmonia::core::Buffer::create(
            ctx, byteSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VMA_MEMORY_USAGE_AUTO_PREFER_HOST, "test.session.frame");
        if (!staging) {
            return false;
        }
        staging->uploadData(pixels.data(), byteSize);
        m_staging = std::move(*staging);
        m_copies = 0U;
        return true;
    }

    void record(VkCommandBuffer cmd, const app::RenderTarget& target) noexcept override {
        const bool first = m_copies++ == 0U;
        const std::array toCopy{
            harmonia::core::imageBarrier(target.image,
                                         first ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL,
                                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                         first ? VK_PIPELINE_STAGE_2_NONE : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                         first ? 0U : (VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT),
                                         VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                                         VK_ACCESS_2_TRANSFER_WRITE_BIT)};
        harmonia::core::pipelineBarrier(cmd, toCopy);
        const VkBufferImageCopy region{
            .bufferOffset = 0,
            .bufferRowLength = 0,
            .bufferImageHeight = 0,
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .imageOffset = {0, 0, 0},
            .imageExtent = {target.extent.width, target.extent.height, 1},
        };
        vkCmdCopyBufferToImage(cmd, m_staging.handle(), target.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        const std::array copied{
            harmonia::core::imageBarrier(target.image,
                                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                         VK_IMAGE_LAYOUT_GENERAL,
                                         VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                                         VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                         VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT)};
        harmonia::core::pipelineBarrier(cmd, copied);
    }

    bool onResize(VkExtent2D) noexcept override { return true; }
    [[nodiscard]] const char* name() const noexcept override { return "SessionFrameProbe"; }
    [[nodiscard]] VkPipelineStageFlags2 outputStageMask() const noexcept override {
        return VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    }
    [[nodiscard]] VkAccessFlags2 outputAccessMask() const noexcept override { return VK_ACCESS_2_TRANSFER_WRITE_BIT; }

  private:
    harmonia::core::Buffer m_staging;
    std::uint32_t m_copies = 0U;
};

/// The client of a session: the frame renderer and an empty scene builder behind the
/// client interface, counting every call the host or the session makes.
class FrameClient final : public app::ISessionClient {
  public:
    std::uint32_t initializeCalls = 0U;
    std::uint32_t sceneUnloadCalls = 0U;
    std::uint32_t sceneLoadedCalls = 0U;
    std::uint32_t framesReady = 0U;

    [[nodiscard]] app::IRenderer& renderer() noexcept override { return m_renderer; }
    [[nodiscard]] harmonia::scene::ISceneBuilder& sceneBuilder() noexcept override { return m_scene; }
    [[nodiscard]] bool onInitialize() override {
        ++initializeCalls;
        return m_renderer.setSource(*m_deviceContext, frame());
    }
    [[nodiscard]] bool onSceneLoaded(const harmonia::scene::SceneLoader::SceneConfig&) override {
        ++sceneLoadedCalls;
        return true;
    }
    void onSceneUnload() override { ++sceneUnloadCalls; }
    [[nodiscard]] std::uint32_t offscreenFrameCount() const noexcept override { return kFrames; }
    void onSceneFrameReady(VkCommandBuffer) noexcept override { ++framesReady; }

    /// The device the session created: onInitialize() uploads the frame onto it.
    void setDeviceContext(const DeviceContext& ctx) noexcept { m_deviceContext = &ctx; }

  private:
    FrameRenderer m_renderer;
    EmptySceneBuilder m_scene;
    const DeviceContext* m_deviceContext = nullptr;
};

/// The window host driving the same client: every hook of the host contract forwards to
/// the client, so the two hosts differ in nothing but the window. The client is a member
/// of the host, as a renderer's `Application` owns its renderer: it ends with the derived
/// object, before `~App()` ends the session and its device.
class ClientApp final : public app::App {
  public:
    ClientApp() = default;

    [[nodiscard]] const FrameClient& client() const noexcept { return m_client; }

  protected:
    [[nodiscard]] app::IRenderer& renderer() noexcept override { return m_client.renderer(); }
    [[nodiscard]] harmonia::scene::ISceneBuilder& sceneBuilder() noexcept override { return m_client.sceneBuilder(); }
    [[nodiscard]] bool onInitialize() override {
        m_client.setDeviceContext(deviceContext());
        return m_client.onInitialize();
    }
    [[nodiscard]] bool onSceneLoaded(const harmonia::scene::SceneLoader::SceneConfig& sceneConfig) override {
        return m_client.onSceneLoaded(sceneConfig);
    }
    void onSceneUnload() override { m_client.onSceneUnload(); }
    [[nodiscard]] std::uint32_t offscreenFrameCount() const noexcept override { return m_client.offscreenFrameCount(); }
    [[nodiscard]] app::IFrameCompletion* sceneFrameCompletion() noexcept override {
        return m_client.sceneFrameCompletion();
    }
    [[nodiscard]] std::pair<VkCommandBuffer, VkSemaphore>
    onBeforeSceneStages(VkCommandBuffer renderCmd) noexcept override {
        return m_client.onBeforeSceneStages(renderCmd);
    }
    void onSceneFrameReady(VkCommandBuffer cmd) noexcept override { m_client.onSceneFrameReady(cmd); }

  private:
    FrameClient m_client;
};

// ---------------------------------------------------------------------------
// Files, settings and the validation oracle
// ---------------------------------------------------------------------------

struct CaptureFiles {
    std::filesystem::path root =
        std::filesystem::temp_directory_path() /
        ("harmonia_render_session_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    CaptureFiles() { std::filesystem::create_directory(root); }
    ~CaptureFiles() {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
    CaptureFiles(const CaptureFiles&) = delete;
    CaptureFiles& operator=(const CaptureFiles&) = delete;
    [[nodiscard]] static std::filesystem::path assets() { return std::filesystem::path(AETHER_ASSETS_DIR); }
};

/// The settings both hosts get: the window's configuration for App, its render-related
/// base for the session (one object type: AppConfig derives from the session's Config).
[[nodiscard]] app::AppConfig settings(const CaptureFiles& files, const char* stem) {
    app::AppConfig config;
    config.title = "HarmoniaRenderSessionTest";
    config.width = kWidth;
    config.height = kHeight;
    config.assetsDir = CaptureFiles::assets();
    config.sceneFile = kScene;
    config.outputFile = files.root / (std::string(stem) + ".exr");
    config.offscreenFrames = kFrames;
    config.validation = true;
    return config;
}

[[nodiscard]] std::vector<std::uint8_t> readBytes(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

/// An EXR as the test compares it: its pixel data and its header.
struct Exr {
    OIIO::ImageSpec spec;
    std::vector<float> pixels;
};

[[nodiscard]] Exr readExr(const std::filesystem::path& path) {
    Exr out;
    auto input = OIIO::ImageInput::open(path.string());
    if (!input) {
        return out;
    }
    out.spec = input->spec();
    out.pixels.resize(static_cast<std::size_t>(out.spec.width) * out.spec.height * out.spec.nchannels);
    if (!input->read_image(0, 0, 0, out.spec.nchannels, OIIO::TypeDesc::FLOAT, out.pixels.data())) {
        out.pixels.clear();
    }
    input->close();
    return out;
}

/// Two header attributes with the same type, the same count and the same bytes.
[[nodiscard]] bool sameAttribute(const OIIO::ParamValue& a, const OIIO::ParamValue& b) {
    return a.type() == b.type() && a.nvalues() == b.nvalues() &&
           std::memcmp(a.data(), b.data(), static_cast<std::size_t>(a.nvalues()) * a.type().size()) == 0;
}

/// A messenger of the test's own, counting every warning and error the validation layer
/// reports after it is installed (independent of the engine's logger).
class ValidationMessages {
  public:
    ValidationMessages() = default;
    ValidationMessages(const ValidationMessages&) = delete;
    ValidationMessages& operator=(const ValidationMessages&) = delete;
    ~ValidationMessages() {
        if (m_messenger != VK_NULL_HANDLE) {
            vkDestroyDebugUtilsMessengerEXT(m_instance, m_messenger, nullptr);
        }
    }

    void install(VkInstance instance) {
        m_instance = instance;
        const VkDebugUtilsMessengerCreateInfoEXT info{
            .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
            .pNext = nullptr,
            .flags = 0,
            .messageSeverity =
                VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
            .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
            .pfnUserCallback = &ValidationMessages::onMessage,
            .pUserData = this,
        };
        EXPECT_EQ(vkCreateDebugUtilsMessengerEXT(instance, &info, nullptr, &m_messenger), VK_SUCCESS);
    }

    std::uint32_t count = 0U;
    std::string first;

  private:
    static VKAPI_ATTR VkBool32 VKAPI_CALL onMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                    VkDebugUtilsMessageTypeFlagsEXT /*types*/,
                                                    const VkDebugUtilsMessengerCallbackDataEXT* data,
                                                    void* userData) {
        if (severity < VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT || data == nullptr) {
            return VK_FALSE;
        }
        auto& self = *static_cast<ValidationMessages*>(userData);
        if (self.count++ == 0U && data->pMessage != nullptr) {
            self.first = data->pMessage;
        }
        return VK_FALSE;
    }

    VkInstance m_instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT m_messenger = VK_NULL_HANDLE;
};

/// Everything a headless session owns, in the order the ends need: the client (it holds
/// a buffer on the device) and the messenger (it lives on the instance) are declared after
/// the session, so they end before it; the configuration (the session points into it)
/// before it, so it ends after.
struct Headless {
    explicit Headless(const CaptureFiles& files) : config(settings(files, "headless")) {}

    /// Creates the session without a window, installs the messenger, initializes the
    /// renderer and loads the scene. False when a step failed (reported).
    [[nodiscard]] bool start() {
        app::RenderSession::Desc desc;
        desc.appName = config.title;
        desc.enableValidation = config.validation;
        desc.extent = VkExtent2D{.width = kWidth, .height = kHeight};
        // No progress callback: a headless host has no window age to log.
        EXPECT_EQ(SDL_WasInit(SDL_INIT_VIDEO), 0U) << "SDL video is not initialized before the headless session";
        auto created = app::RenderSession::create(desc, config, client);
        if (!created) {
            ADD_FAILURE() << "RenderSession::create failed: VkResult " << static_cast<int>(created.error());
            return false;
        }
        session.emplace(std::move(*created));
        EXPECT_EQ(SDL_WasInit(SDL_INIT_VIDEO), 0U) << "RenderSession::create initializes no SDL subsystem";
        EXPECT_EQ(session->context().surface(), VK_NULL_HANDLE);
        client.setDeviceContext(session->deviceContext());
        validation.install(session->context().instance());
        EXPECT_TRUE(session->initializeRenderer());
        // The scene resolves the way the window host resolves it: a bare name in the assets.
        const std::filesystem::path scene = harmonia::app::CliParser::resolveScenePath(config, config.sceneFile);
        EXPECT_TRUE(std::filesystem::exists(scene)) << scene;
        if (!session->loadScene(scene)) {
            ADD_FAILURE() << "the scene load failed";
            return false;
        }
        return true;
    }

    app::AppConfig config;
    std::optional<app::RenderSession> session;
    FrameClient client;
    ValidationMessages validation;
};

} // namespace

// ---------------------------------------------------------------------------
// The capture: the window host and the window-less session write the same files
// ---------------------------------------------------------------------------

TEST(RenderSessionHeadless, CaptureIsTheWindowHostsCaptureWithoutAWindow) {
    CaptureFiles files;

    // The window host: the same client class and frame through App, with a hidden window.
    {
        ClientApp app;
        ASSERT_EQ(app.run(settings(files, "window")), 0);
        const FrameClient& windowClient = app.client();
        EXPECT_EQ(windowClient.initializeCalls, 1U);
        EXPECT_EQ(windowClient.sceneUnloadCalls, 1U) << "the load tears the previous scene down first";
        EXPECT_EQ(windowClient.sceneLoadedCalls, 1U);
        EXPECT_EQ(windowClient.framesReady, kFrames) << "App forwards the frame hooks to its session";
    }
    ASSERT_TRUE(std::filesystem::exists(files.root / "window.exr"));
    ASSERT_TRUE(std::filesystem::exists(files.root / "window.png"));

    {
        Headless headless(files);
        ASSERT_TRUE(headless.start());
        EXPECT_EQ(headless.client.initializeCalls, 1U);
        EXPECT_EQ(headless.client.sceneUnloadCalls, 1U);
        EXPECT_EQ(headless.client.sceneLoadedCalls, 1U);

        EXPECT_EQ(headless.session->captureOffscreen(), 0);
        EXPECT_EQ(SDL_WasInit(SDL_INIT_VIDEO), 0U) << "the capture initializes no SDL subsystem";
        EXPECT_TRUE(std::filesystem::exists(files.root / "headless.exr"));
        EXPECT_TRUE(std::filesystem::exists(files.root / "headless.png"));
        EXPECT_EQ(headless.client.framesReady, kFrames);

        // The PNGs are the same bytes.
        const std::vector<std::uint8_t> windowPng = readBytes(files.root / "window.png");
        const std::vector<std::uint8_t> headlessPng = readBytes(files.root / "headless.png");
        ASSERT_FALSE(windowPng.empty());
        EXPECT_EQ(headlessPng, windowPng) << "the tone-mapped PNG of the capture";

        // The EXRs hold the same pixels and the same header, all but the write-time stamps.
        const Exr windowExr = readExr(files.root / "window.exr");
        const Exr headlessExr = readExr(files.root / "headless.exr");
        ASSERT_EQ(windowExr.spec.width, static_cast<int>(kWidth));
        ASSERT_EQ(windowExr.spec.height, static_cast<int>(kHeight));
        ASSERT_FALSE(windowExr.pixels.empty());
        ASSERT_EQ(headlessExr.spec.width, windowExr.spec.width);
        ASSERT_EQ(headlessExr.spec.height, windowExr.spec.height);
        ASSERT_EQ(headlessExr.spec.nchannels, windowExr.spec.nchannels);
        ASSERT_EQ(headlessExr.pixels.size(), windowExr.pixels.size());
        EXPECT_EQ(
            std::memcmp(headlessExr.pixels.data(), windowExr.pixels.data(), windowExr.pixels.size() * sizeof(float)), 0)
            << "the pixel data of the scene-referred EXR";
        int compared = 0;
        for (const OIIO::ParamValue& attribute : windowExr.spec.extra_attribs) {
            const std::string_view name = attribute.name().c_str();
            if (name == "capDate" || name == "DateTime") {
                continue; // OpenEXR's and OpenImageIO's write time: the one data that differs
            }
            const OIIO::ParamValue* other = headlessExr.spec.find_attribute(name);
            ASSERT_NE(other, nullptr) << name;
            EXPECT_TRUE(sameAttribute(*other, attribute)) << name;
            ++compared;
        }
        EXPECT_GE(compared, 1) << "the chromaticities are part of the comparison";

        EXPECT_EQ(headless.validation.count, 0U) << headless.validation.first;
    }
    EXPECT_EQ(SDL_WasInit(SDL_INIT_VIDEO), 0U) << "the session's end initializes no SDL subsystem";
}

// ---------------------------------------------------------------------------
// The second host shape: frames driven directly, the timeline read back
// ---------------------------------------------------------------------------

TEST(RenderSessionHeadless, FramesCanBeDrivenDirectlyAndReadBack) {
    CaptureFiles files;

    {
        Headless headless(files);
        headless.config.outputFile.clear(); // no capture: frames are driven one by one
        headless.config.noPostfx = true;    // the scene output is the HDR image the frames wrote
        ASSERT_TRUE(headless.start());
        EXPECT_FALSE(headless.session->running()) << "the interactive loop is the window host's to start";
        EXPECT_FALSE(headless.session->failed());
        EXPECT_FALSE(headless.session->sequenceCaptureActive());

        constexpr std::uint32_t kDriven = 5U;
        std::uint64_t previous = 0U;
        for (std::uint32_t i = 0U; i < kDriven; ++i) {
            // The clock of the frame about to be recorded: the raw per-render-frame tick.
            const app::RenderSession::AnimationClock clock = headless.session->animationClock(kFps);
            EXPECT_DOUBLE_EQ(clock.seconds, static_cast<double>(i) / kFps);
            EXPECT_EQ(clock.key, i);
            EXPECT_EQ(headless.session->frameIndex(), i);
            EXPECT_EQ(headless.session->animationFrameIndex(), i);

            const auto value = headless.session->renderSceneReferred();
            ASSERT_TRUE(value) << "VkResult " << static_cast<int>(value.error());
            EXPECT_GT(*value, previous) << "the timeline advances with every frame";
            EXPECT_EQ(*value, i + 1U) << "a fresh session signals one value per frame";
            previous = *value;
            // The frame is complete when the timeline reaches its value.
            EXPECT_EQ(harmonia::core::waitTimelineSemaphore(
                          headless.session->deviceContext().device, headless.session->frameSync().timeline(), *value),
                      VK_SUCCESS);
            EXPECT_EQ(headless.session->frameSync().completionValue(i % app::FrameSync::kFrameSlots), *value);
            EXPECT_EQ(headless.client.framesReady, i + 1U) << "the frame hook ran once per frame";
            EXPECT_EQ(headless.validation.count, 0U) << headless.validation.first;
        }
        EXPECT_EQ(headless.session->frameIndex(), kDriven);

        // Read-back without a present path: the HDR image holds the frame.
        const std::filesystem::path exr = files.root / "driven.exr";
        ASSERT_TRUE(headless.session->saveExr(exr));
        const Exr read = readExr(exr);
        ASSERT_EQ(read.pixels.size(), static_cast<std::size_t>(kWidth) * kHeight * 3U);
        const Frame expected = frame();
        for (const std::uint32_t index : {0U, kWidth * kHeight / 2U, kWidth * kHeight - 1U}) {
            SCOPED_TRACE(index);
            EXPECT_FLOAT_EQ(read.pixels[3U * index], expected[index].r);
            EXPECT_FLOAT_EQ(read.pixels[3U * index + 1U], expected[index].g);
            EXPECT_FLOAT_EQ(read.pixels[3U * index + 2U], expected[index].b);
        }

        EXPECT_EQ(headless.validation.count, 0U) << headless.validation.first;
    }
    EXPECT_EQ(SDL_WasInit(SDL_INIT_VIDEO), 0U) << "the session's end initializes no SDL subsystem";
}
