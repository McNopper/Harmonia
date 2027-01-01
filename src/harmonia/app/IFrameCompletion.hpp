#ifndef HARMONIA_APP_IFRAMECOMPLETION_HPP
#define HARMONIA_APP_IFRAMECOMPLETION_HPP

#include <chrono>
#include <cstdint>
#include <expected>
#include <thread>

#include "harmonia/core/CommandPool.hpp"
#include "harmonia/core/Deadline.hpp"
#include "harmonia/core/EnvBounds.hpp"
#include "harmonia/core/Logger.hpp"

namespace harmonia::app {

/// A producer's bounded GPU work for ONE logical frame. The host may observe
/// only completion/error status, never ray counts or dispatch dimensions. Status
/// is queried only after the preceding submission has finished; implementations
/// must invalidate non-coherent readback memory before reading it.
class IFrameCompletion {
  public:
    virtual ~IFrameCompletion() = default;
    [[nodiscard]] virtual std::expected<bool, VkResult> ready() noexcept = 0;
    /// Resume existing work only: do not launch a new frame/sample or accumulate
    /// an incomplete estimate. All workgroup counts remain GPU-generated.
    [[nodiscard]] virtual VkResult recordContinuation(VkCommandBuffer cmd) noexcept = 0;
};

/// The drain budget: 60 s unless HARMONIA_DRAIN_DEADLINE_S overrides it. Mirrors the
/// deadline of Theia's manifold-sampling frame; Hyperion's continuation queue has no
/// deadline of its own and relies on this one.
HARMONIA_CORE_ENV_ONCE(std::chrono::milliseconds,
                       drainDeadline,
                       harmonia::core::env_bounds::secondsToMs(harmonia::core::envSeconds("HARMONIA_DRAIN_DEADLINE_S",
                                                                                          60.0)),
                       std::chrono::milliseconds{60'000})

/// Caller has already submitted AND waited for the initial producer work. No fixed
/// trial/iteration cap: a pause is resumed, while errors abort the frame. Each
/// continuation must be individually bounded; frame/sample IDs stay fixed.
///
/// The drain is bounded by @p deadline (HARMONIA_DRAIN_DEADLINE_S, default 60 s, from
/// the start of the drain): a producer that reports neither Ready nor Failed before it
/// fails the frame with VK_TIMEOUT instead of submitting continuations forever. Work
/// that is still in flight at that point is retired by the caller's device quiescence.
[[nodiscard]] inline VkResult
drainFrameWork(IFrameCompletion& work,
               const core::CommandPool& pool,
               core::Deadline deadline = core::Deadline::fromNow(drainDeadline())) noexcept {
    std::uint64_t continuations = 0;
    for (;;) {
        if (deadline.expired()) {
            core::Logger::error(
                "Frame drain exceeded its {:.0f} s deadline after {} continuation(s) - failing the frame "
                "(the producer reported neither completion nor an error)",
                std::chrono::duration<double>(deadline.budget()).count(),
                continuations);
            return VK_TIMEOUT;
        }
        const auto ready = work.ready();
        if (!ready)
            return ready.error();
        if (*ready)
            return VK_SUCCESS;
        const auto cmd = pool.beginOneShot();
        if (!cmd)
            return cmd.error();
        const auto recorded = work.recordContinuation(*cmd);
        if (recorded != VK_SUCCESS) {
            pool.free(*cmd);
            return recorded;
        }
        const auto submitted = pool.endOneShot(*cmd);
        if (submitted != VK_SUCCESS)
            return submitted;
        ++continuations;
        std::this_thread::yield();
    }
}

} // namespace harmonia::app
#endif // HARMONIA_APP_IFRAMECOMPLETION_HPP
