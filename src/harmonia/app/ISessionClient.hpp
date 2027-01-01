#ifndef HARMONIA_APP_ISESSIONCLIENT_HPP
#define HARMONIA_APP_ISESSIONCLIENT_HPP

#include <volk/volk.h>

#include <cstdint>
#include <utility>

#include "harmonia/app/IRenderer.hpp"
#include "harmonia/scene/ISceneBuilder.hpp"
#include "harmonia/scene/SceneLoader.hpp"

namespace harmonia::app {

/// The render-related hooks a host's renderer plug-in implements for a RenderSession:
/// the members of the host contract that drive a frame (the window host `App` forwards
/// its own hooks of these names to the session it drives; a headless host implements
/// this interface directly).
///
/// The session calls `renderer()` and `sceneBuilder()` while it works, `onSceneUnload()`
/// and `onSceneLoaded()` around a scene load, and the frame hooks in the fixed order of a
/// frame: `renderer().record()`, `onBeforeSceneStages()`, the completion drain through
/// `sceneFrameCompletion()`, `onSceneFrameReady()`, then the scene stages.
class ISessionClient {
  public:
    virtual ~ISessionClient() = default;

    /// The scene-referred renderer: records a frame into the HDR image and leaves it in
    /// VK_IMAGE_LAYOUT_GENERAL. Valid after onInitialize() succeeded.
    [[nodiscard]] virtual IRenderer& renderer() noexcept = 0;

    /// The renderer's scene the scene::SceneLoader streams geometry into. Called during
    /// every loadScene(); recreate the scene in onSceneUnload().
    [[nodiscard]] virtual scene::ISceneBuilder& sceneBuilder() noexcept = 0;

    /// Create renderer-specific resources (pipelines, passes, ...). Called once after the
    /// session exists (context, descriptors and HDR image) and before the first scene load.
    [[nodiscard]] virtual bool onInitialize() = 0;

    /// Build renderer-side scene state (acceleration structures, descriptor updates,
    /// camera, IBL wiring through the session's iblProbe()). The scene geometry has been
    /// streamed into sceneBuilder() already.
    [[nodiscard]] virtual bool onSceneLoaded(const scene::SceneLoader::SceneConfig& sceneConfig) = 0;

    /// Tear down scene state before a (re)load. Default: no-op. The device is at rest.
    virtual void onSceneUnload() {}

    /// Number of frames a capture records before it saves (samples for an accumulating path
    /// tracer, warmup frames for a real-time renderer). The window host's default is
    /// max(--offscreen-frames, 1).
    [[nodiscard]] virtual std::uint32_t offscreenFrameCount() const noexcept = 0;

    /// A client coordinating extra producer passes (e.g. async GI) may supply their
    /// completion adapter instead of the injected renderer's adapter.
    [[nodiscard]] virtual IFrameCompletion* sceneFrameCompletion() noexcept { return renderer().frameCompletion(); }

    /// Called after renderer().record() and before the scene stages are recorded.
    /// The default returns {renderCmd, VK_NULL_HANDLE} for the single-queue path.
    /// A client may override to split the frame across an async compute queue:
    ///   - end renderCmd and submit it to the graphics queue (signalling a semaphore)
    ///   - dispatch async compute work on a separate queue
    ///   - begin and return a fresh graphics-family command buffer that the session
    ///     will use to record the scene stages (denoiser etc.)
    /// @return {stagesCmd, asyncWaitSem}: cmd for scene stages and an optional binary
    ///         semaphore the final stages submit waits on (VK_NULL_HANDLE = no wait)
    [[nodiscard]] virtual std::pair<VkCommandBuffer, VkSemaphore>
    onBeforeSceneStages(VkCommandBuffer renderCmd) noexcept {
        return {renderCmd, VK_NULL_HANDLE};
    }

    /// Producer work is now complete. Record any dependent renderer-owned post passes
    /// here; the shared scene stages follow. Default preserves the old order.
    virtual void onSceneFrameReady(VkCommandBuffer cmd) noexcept { static_cast<void>(cmd); }
};

} // namespace harmonia::app

#endif // HARMONIA_APP_ISESSIONCLIENT_HPP
