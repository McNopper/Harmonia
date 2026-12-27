// One-shot completion is bounded (core/OneShot.hpp): a submission that never retires -
// the stuck-dispatch shape of the GI-kernel codegen cliff (Theia/PLAN.md codegen-cliff
// entry) - must report VK_TIMEOUT instead of blocking the host forever. The test
// constructs exactly that: a submit that waits on a timeline semaphore nobody signals.
// The bounded wait fails closed promptly; the test then signals the semaphore so the
// queue drains and teardown is clean (a real stuck wave has no such recovery - process
// teardown retires the device there, and the caller treats the timeout as fatal).

#include <volk/volk.h>

#include <cstdint>
#include <gtest/gtest.h>
#include <span>

#include "fixtures/VulkanTestFixture.hpp"
#include "harmonia/core/CommandPool.hpp"
#include "harmonia/core/OneShot.hpp"

TEST_F(VulkanFixture, StuckOneShotSubmissionTimesOutInsteadOfHanging) {
    const harmonia::DeviceContext& ctx = deviceCtx();

    // The gate the submission waits on: value 1 is never signalled before the test's end.
    VkSemaphore stuck = VK_NULL_HANDLE;
    ASSERT_EQ(harmonia::core::createTimelineSemaphore(ctx.device, &stuck), VK_SUCCESS);
    VkSemaphore done = VK_NULL_HANDLE;
    ASSERT_EQ(harmonia::core::createTimelineSemaphore(ctx.device, &done), VK_SUCCESS);

    const VkSemaphoreSubmitInfo waitForStuck{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .pNext = nullptr,
        .semaphore = stuck,
        .value = 1, // never reached until the test signals it
        .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .deviceIndex = 0,
    };

    auto cmd = commandPool().beginOneShot();
    ASSERT_TRUE(cmd.has_value());
    ASSERT_EQ(vkEndCommandBuffer(*cmd), VK_SUCCESS);
    ASSERT_EQ(harmonia::core::submitOneShot(
                  ctx.graphicsQueue, *cmd, done, 1, std::span<const VkSemaphoreSubmitInfo>{&waitForStuck, 1}),
              VK_SUCCESS);

    // The bounded wait must report VK_TIMEOUT (100 ms budget) - never hang.
    EXPECT_EQ(harmonia::core::waitTimelineSemaphore(ctx.device, done, 1, 100'000'000ULL), VK_TIMEOUT)
        << "a submission that cannot retire must fail the wait closed, not block the host";

    // Recovery for teardown: signal the gate and let the queued work complete.
    const std::uint64_t one = 1;
    const VkSemaphoreSignalInfo signal{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO,
        .pNext = nullptr,
        .semaphore = stuck,
        .value = one,
    };
    ASSERT_EQ(vkSignalSemaphore(ctx.device, &signal), VK_SUCCESS);
    EXPECT_EQ(harmonia::core::waitTimelineSemaphore(ctx.device, done, 1), VK_SUCCESS);

    vkDestroySemaphore(ctx.device, stuck, nullptr);
    vkDestroySemaphore(ctx.device, done, nullptr);
}
