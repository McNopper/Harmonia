#ifndef HARMONIA_APP_IRENDERER_HPP
#define HARMONIA_APP_IRENDERER_HPP

#include <volk/volk.h>

#include <expected>
#include <string_view>
#include <vector>

#include "harmonia/app/IFrameCompletion.hpp"
#include "harmonia/utils/ColorSpace.hpp"
#include "harmonia/utils/OutputColorSpace.hpp"

namespace harmonia::app {

/// Per-frame target a renderer draws into, supplied by the render session each
/// frame.
///
/// Scene-referred renderers (Hyperion's path tracer, Theia's forward stack)
/// receive the host's linear HDR image: all values are linear radiometric
/// quantities in @ref workingColorSpace. The renderer must leave the image in
/// VK_IMAGE_LAYOUT_GENERAL; the host then runs the shared presentation::ToneMapper — the
/// glue between the scene-referred and display-referred states — and presents.
///
/// Display-referred renderers (future post-tonemap stage) will instead receive
/// the tonemapped target, where @ref colorSpace describes the output encoding.
struct RenderTarget {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkExtent2D extent = {};
    /// Display-referred output encoding (meaningful post-tonemap).
    utils::OutputColorSpace colorSpace = utils::OutputColorSpace::eSDR;
    /// Scene-referred working color space (always linear; meaningful pre-tonemap).
    utils::ColorSpace::WorkingColorSpace workingColorSpace = utils::ColorSpace::WorkingColorSpace::LinRec2020;
};

/// Minimal renderer interface. Harmonia ships a trivial green-screen default;
/// Hyperion (offline path tracer) and Theia (real-time forward renderer) plug
/// in their own implementation, driven by Harmonia's Vulkan context/device,
/// swapchain, tone mapping and presentation (a renderer reaches the frame
/// orchestration of harmonia::app::RenderSession as the client of a host such
/// as harmonia::app::App).
class IRenderer {
  public:
    IRenderer() = default;
    IRenderer(const IRenderer&) = delete;
    IRenderer& operator=(const IRenderer&) = delete;
    IRenderer(IRenderer&&) = delete;
    IRenderer& operator=(IRenderer&&) = delete;
    virtual ~IRenderer() = default;

    /// Record this frame's draw commands into @p cmd. The renderer owns the
    /// target's layout transitions within its pass (first use may be
    /// VK_IMAGE_LAYOUT_UNDEFINED) and must leave the image in
    /// VK_IMAGE_LAYOUT_GENERAL for the host's tonemap pass.
    virtual void record(VkCommandBuffer cmd, const RenderTarget& target) noexcept = 0;

    /// Optional bounded-work continuation for this logical frame. Non-null means
    /// the host submits/waits for producer work, then drains it before accumulation.
    [[nodiscard]] virtual IFrameCompletion* frameCompletion() noexcept { return nullptr; }

    /// Optional offscreen fault-localization hooks. Defaults are a zero-cost
    /// pass-through for every renderer; Theia overrides them only in its explicit
    /// stage-isolation diagnostic mode.
    [[nodiscard]] virtual VkResult captureDiagnosticError() const noexcept { return VK_SUCCESS; }
    /// Return true when the renderer logged and reported the failure itself.
    virtual bool reportCaptureFailure(std::string_view operation, VkResult result) noexcept {
        static_cast<void>(operation);
        static_cast<void>(result);
        return false;
    }
    /// Complete renderer-owned post passes before the shared scene stages.
    [[nodiscard]] virtual std::expected<VkCommandBuffer, VkResult>
    completeCaptureRendererStages(VkCommandBuffer cmd) noexcept {
        return cmd;
    }
    virtual void endCaptureFrameDiagnostics(VkCommandBuffer cmd) noexcept { static_cast<void>(cmd); }
    [[nodiscard]] virtual VkResult waitCaptureFrameDiagnostics(VkSemaphore timeline,
                                                               std::uint64_t signalValue) noexcept {
        static_cast<void>(timeline);
        static_cast<void>(signalValue);
        return VK_SUCCESS;
    }

    /// renderer::Pipeline stage(s) that produce the renderer's final write into the
    /// target — used by the host for the pre-tonemap barrier.
    [[nodiscard]] virtual VkPipelineStageFlags2 outputStageMask() const noexcept {
        return VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    }

    /// Access mask(s) of the renderer's final write into the target — paired
    /// with outputStageMask() by the host's pre-tonemap barrier.
    [[nodiscard]] virtual VkAccessFlags2 outputAccessMask() const noexcept { return VK_ACCESS_2_SHADER_WRITE_BIT; }

    /// Optional renderer-owned G-buffers surfaced to Harmonia's shared stages.
    /// Default: unavailable.
    [[nodiscard]] virtual VkImageView gNormalView() const noexcept { return VK_NULL_HANDLE; }
    [[nodiscard]] virtual VkImageView gDepthView() const noexcept { return VK_NULL_HANDLE; }
    /// Per-pixel (dx, dy) motion-vector image view in VK_IMAGE_LAYOUT_GENERAL
    /// (R32G32_SFLOAT). Populated by renderers that support camera/object motion
    /// vectors; defaults to null (denoiser falls back to static history lookup).
    [[nodiscard]] virtual VkImageView motionVectorView() const noexcept { return VK_NULL_HANDLE; }

    /// Optional renderer-owned light-path AOV buckets (LIGHT_PATH_AOV_DESIGN.md) for the
    /// multilayer-EXR capture: fills @p out with width*height*8*3 floats (row-major,
    /// pixel*8 + bucket, RGB per bucket; bucket order diffuseDirect..emit), exposed and
    /// divided by the sample count so the eight sum to the beauty. Default: unavailable (empty).
    virtual void aovBuckets(std::vector<float>& out) const noexcept { out.clear(); }

    /// Called when the render target is resized, after the host recreated the swapchain,
    /// the HDR image and the tone mapper. Returns false when the renderer could not
    /// rebuild its resources for the new extent: the host then stops the run (exit code 1)
    /// instead of rendering another frame against a half-resized renderer.
    [[nodiscard]] virtual bool onResize(VkExtent2D extent) noexcept = 0;

    /// Debug name for logging.
    [[nodiscard]] virtual const char* name() const noexcept = 0;
};

} // namespace harmonia::app
#endif // HARMONIA_APP_IRENDERER_HPP
