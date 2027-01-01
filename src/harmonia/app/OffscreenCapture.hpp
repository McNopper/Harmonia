#ifndef HARMONIA_APP_OFFSCREENCAPTURE_HPP
#define HARMONIA_APP_OFFSCREENCAPTURE_HPP

#include <volk/volk.h>

#include <cstdint>

#include "harmonia/DeviceContext.hpp"
#include "harmonia/core/CommandPool.hpp"
#include "harmonia/core/Image.hpp"
#include "harmonia/pipeline/GlarePass.hpp"
#include "harmonia/presentation/ToneMapper.hpp"
#include "harmonia/utils/ColorSpace.hpp"
#include "harmonia/utils/OutputColorSpace.hpp"

namespace harmonia::app {

/// Offscreen (headless --output) capture resources of a render session (R8/CH9): a fixed
/// 8-bit sRGB capture image and a dedicated SDR presentation::ToneMapper pipeline used to produce a
/// tone-mapped PNG whose tone curve matches the interactive window. The frame-loop
/// orchestration and EXR save are the session's (RenderSession).
class OffscreenCapture {
  public:
    /// Run the same tone mapper operator the window uses into the capture image (lazily creating the
    /// capture presentation::ToneMapper + capture core::Image). Returns false if the capture pipeline/image
    /// cannot be created (caller falls back to CPU tonemap). The session gates this on the
    /// tonemapper stage of its configuration, never on a window's display tone mapper.
    [[nodiscard]] bool tonemapToCaptureImage(const DeviceContext& ctx,
                                             const core::CommandPool& cmdPool,
                                             VkExtent2D extent,
                                             const core::Image& sceneOutput,
                                             VkPipelineStageFlags2 srcStage,
                                             VkAccessFlags2 srcAccess,
                                             std::uint32_t tonemapper,
                                             utils::ColorSpace::WorkingColorSpace workingSpace,
                                             pipeline::GlarePass* glare = nullptr,
                                             float glareStrength = 0.0F);
    [[nodiscard]] const core::Image& captureImage() const noexcept { return m_displayCaptureImage; }

  private:
    presentation::ToneMapper m_captureToneMapper;
    core::Image m_displayCaptureImage;
};

} // namespace harmonia::app

#endif // HARMONIA_APP_OFFSCREENCAPTURE_HPP
