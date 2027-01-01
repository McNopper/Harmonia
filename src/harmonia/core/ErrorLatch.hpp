#ifndef HARMONIA_CORE_ERRORLATCH_HPP
#define HARMONIA_CORE_ERRORLATCH_HPP

#include <volk/volk.h>

#include <string_view>

namespace harmonia::core {

/// The first failure of a component whose later work would build on it, kept for the
/// rest of the run: a renderer that fails to deform vertices or to update its
/// acceleration structure must not record another frame against that state. The
/// latch stores the result and the operation; the owner reports it through the host's
/// error hooks and the host fails the frame instead of continuing.
class ErrorLatch {
  public:
    /// Latch @p result for @p operation unless an error is already latched. Returns true
    /// when this call latched; VK_SUCCESS latches nothing and returns false.
    bool latch(std::string_view operation, VkResult result) noexcept {
        if (result == VK_SUCCESS || m_error != VK_SUCCESS) {
            return false;
        }
        m_error = result;
        m_operation = operation;
        return true;
    }

    /// The latched error, or VK_SUCCESS while nothing failed.
    [[nodiscard]] constexpr VkResult firstError() const noexcept { return m_error; }

    /// The operation of the latched error; empty while nothing failed. The caller owns
    /// the string (a literal): the latch stores the view.
    [[nodiscard]] constexpr std::string_view firstOperation() const noexcept { return m_operation; }

    /// Forget the latched error (the owner rebuilt the component).
    constexpr void clear() noexcept {
        m_error = VK_SUCCESS;
        m_operation = {};
    }

  private:
    VkResult m_error = VK_SUCCESS;
    std::string_view m_operation{};
};

} // namespace harmonia::core

#endif // HARMONIA_CORE_ERRORLATCH_HPP
