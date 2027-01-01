#ifndef HARMONIA_APP_APPCONFIG_HPP
#define HARMONIA_APP_APPCONFIG_HPP

#include <cstdint>
#include <filesystem>
#include <string>

#include "harmonia/app/RenderSession.hpp"

namespace harmonia::app {

/// The configuration of the window host `App`: the render-related settings a
/// `RenderSession` reads (`RenderSession::Config`, the base) plus the settings of the
/// window. `App::Config` is this type; the session the host drives holds the same object
/// as its base, so the stage toggles a scene load applies are seen through `App::config()`.
struct AppConfig : RenderSession::Config {
    std::string title = "Harmonia";
    std::uint32_t width = 1920;
    std::uint32_t height = 1080;
    /// The scene to load: a path, or a name / subdirectory path inside assetsDir. The
    /// window host resolves it and hands the resolved path to the session's loadScene().
    std::filesystem::path sceneFile;
    /// Demo window size used by BOTH renderer mains (Theia and Hyperion).
    /// Hoisted by the cross-renderer audit decision (2026-11-19): the literal pair
    /// 1024x768 was written into two separate main.cpp files - two copies that could
    /// drift exactly the way the camera fallbacks did. Values unchanged; only the
    /// second copy is gone. The struct's generic default above stays 1920x1080.
    static constexpr std::uint32_t kDemoWidth = 1024;
    static constexpr std::uint32_t kDemoHeight = 768;
    /// Vulkan validation layers: ALWAYS ENABLED BY DEFAULT (family contract, 2026-11-15).
    /// Context creation hard-fails without VK_LAYER_KHRONOS_validation, the test
    /// fixtures all set enableValidation = true, and no family tool passes
    /// --no-validation anymore (every render is validated — the dedicated zero-warning
    /// gate is tools/check_vulkan_validation.py). Keep it this way: this session's
    /// bugs (a push-constant block emitted as a descriptor, a missing TRANSFER_DST
    /// usage) were only visible under validation.
    bool validation = true;
    /// Allow interactive window resizing. Renderers whose passes cannot
    /// recreate their targets yet should keep this off.
    bool resizable = true;
    /// Interactive window: accumulation frames per swapchain flip (1 = one render per
    /// present, the classic cadence). N > 1 converges the DISPLAYED image faster per
    /// flip on a static/slow camera at the cost of flip rate and input latency;
    /// accumulation still resets on camera move. The interactive-window analogue of
    /// --offscreen-frames (which is the headless equivalent).
    std::uint32_t framesPerFlip = 1;
    /// Presentation-only indirect ambient boost (scene-referred linear units).
    /// Kept at 0.0 for parity fixtures; non-zero values are for interactive
    /// quality tuning only.
    float indirectAmbient = 0.0f;
    /// IBL diffuse irradiance atlas width; height is width / 2 (2:1 lat-long).
    std::uint32_t iblDiffuseResolution = 256;
    /// Optional stochastic debug path switch for renderer-side visualization/tests.
    bool rngDebug = false;
};

} // namespace harmonia::app

#endif // HARMONIA_APP_APPCONFIG_HPP
