#ifndef HARMONIA_CORE_COMMANDPOOL_HPP
#define HARMONIA_CORE_COMMANDPOOL_HPP

#include <cstdint>
#include <expected>

#include "harmonia/DeviceContext.hpp"
#include "harmonia/core/OneShot.hpp"
#include "harmonia/core/VulkanHandle.hpp"

namespace harmonia::core {

class CommandPool {
  public:
    [[nodiscard]] static std::expected<CommandPool, VkResult> create(const DeviceContext& ctx,
                                                                     std::uint32_t queueFamily);

    CommandPool() = default;
    CommandPool(const CommandPool&) = delete;
    CommandPool& operator=(const CommandPool&) = delete;
    CommandPool(CommandPool&&) noexcept = default;
    CommandPool& operator=(CommandPool&&) noexcept = default;
    ~CommandPool() noexcept = default;

    [[nodiscard]] std::expected<VkCommandBuffer, VkResult> allocate() const;
    void free(VkCommandBuffer cmd) const noexcept;

    [[nodiscard]] std::expected<VkCommandBuffer, VkResult> beginOneShot() const;
    /// End, submit and wait for @p cmd: bounded by @p timeoutNs (the one-shot bound,
    /// HARMONIA_ONE_SHOT_TIMEOUT_S, by default). VK_TIMEOUT leaves the submission in flight.
    VkResult endOneShot(VkCommandBuffer cmd, std::uint64_t timeoutNs = oneShotTimeoutNs()) const noexcept;

    [[nodiscard]] VkCommandPool handle() const noexcept { return m_pool; }

  private:
    VkDevice m_device = VK_NULL_HANDLE;
    harmonia::core::UniqueCommandPool m_pool;
    VkQueue m_queue = VK_NULL_HANDLE;
};

} // namespace harmonia::core

#endif // HARMONIA_CORE_COMMANDPOOL_HPP
