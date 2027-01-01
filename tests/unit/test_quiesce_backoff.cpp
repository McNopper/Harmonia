// Unit tests — the bounded quiescence retry (core/OneShot.hpp, QuiesceBackoff and
// retryUntilQuiescent). Pure CPU: an injected idle function plays vkDeviceWaitIdle and
// an injected pause function records the pauses, so the policy runs without a device
// and without sleeping.

#include <array>
#include <chrono>
#include <cstdint>
#include <gtest/gtest.h>
#include <vector>

#include "harmonia/core/OneShot.hpp"

namespace {

using namespace std::chrono_literals;

/// A scripted vkDeviceWaitIdle: the results in order, then the last one forever.
class ScriptedIdle {
  public:
    ScriptedIdle(std::initializer_list<VkResult> results) : m_results(results) {}

    VkResult operator()() noexcept {
        ++m_calls;
        const std::size_t index = m_calls - 1U < m_results.size() ? m_calls - 1U : m_results.size() - 1U;
        return m_results[index];
    }

    std::uint64_t m_calls = 0;

  private:
    std::vector<VkResult> m_results;
};

/// Records the pauses and charges them back unchanged (the real pause sleeps).
class RecordingPause {
  public:
    std::chrono::milliseconds operator()(std::chrono::milliseconds pauseFor) noexcept {
        if (m_count < m_pauses.size()) {
            m_pauses[m_count] = pauseFor;
        }
        ++m_count;
        m_charged += pauseFor;
        return pauseFor;
    }

    std::array<std::chrono::milliseconds, 16> m_pauses{};
    std::uint64_t m_count = 0;
    std::chrono::milliseconds m_charged{0};
};

} // namespace

TEST(QuiesceBackoff, DefaultPolicyIsOneMillisecondDoublingToOneHundredForSixtySeconds) {
    const harmonia::core::QuiesceBackoff policy{};
    EXPECT_EQ(policy.initialPause, 1ms);
    EXPECT_EQ(policy.maxPause, 100ms);
    EXPECT_EQ(policy.budget, 60s);
    // The environment-configured policy: the documented budget unless the variable is set.
    EXPECT_EQ(harmonia::core::QuiesceBackoff::fromEnvironment().initialPause, 1ms);
    EXPECT_EQ(harmonia::core::QuiesceBackoff::fromEnvironment().maxPause, 100ms);
    EXPECT_EQ(harmonia::core::QuiesceBackoff::fromEnvironment().budget, harmonia::core::quiesceTimeout());
}

TEST(QuiesceBackoff, PausesDoubleFromOneMillisecondToOneHundred) {
    ScriptedIdle idle{VK_ERROR_OUT_OF_HOST_MEMORY};
    RecordingPause pause;
    const harmonia::core::QuiesceBackoff policy{.initialPause = 1ms, .maxPause = 100ms, .budget = 1000ms};
    EXPECT_EQ(harmonia::core::retryUntilQuiescent(policy, std::ref(idle), std::ref(pause)),
              VK_ERROR_OUT_OF_HOST_MEMORY);
    ASSERT_GE(pause.m_count, 11U);
    const std::array<std::chrono::milliseconds, 11> expected{
        1ms, 2ms, 4ms, 8ms, 16ms, 32ms, 64ms, 100ms, 100ms, 100ms, 100ms};
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_EQ(pause.m_pauses[i], expected[i]) << "pause " << i;
    }
    // The last pause is cut to what is left of the budget: never more than the budget.
    EXPECT_LE(pause.m_charged, 1000ms);
    EXPECT_EQ(pause.m_charged, 1000ms);
    EXPECT_EQ(idle.m_calls, pause.m_count + 1U);
}

TEST(QuiesceBackoff, APersistentErrorStopsAtTheBudgetWithTheLastError) {
    ScriptedIdle idle{VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY};
    RecordingPause pause;
    const harmonia::core::QuiesceBackoff policy{};
    const VkResult result = harmonia::core::retryUntilQuiescent(policy, std::ref(idle), std::ref(pause));
    EXPECT_EQ(result, VK_ERROR_OUT_OF_DEVICE_MEMORY) << "the last error, not the first";
    EXPECT_EQ(pause.m_charged, 60s);
    // 7 doubling pauses (127 ms), 598 pauses of 100 ms and one of the remaining 73 ms:
    // 606 pauses and one idle call per pause plus the one that sees the used-up budget.
    EXPECT_EQ(idle.m_calls, 607U);
}

TEST(QuiesceBackoff, ATransientErrorIsRetriedUntilTheDeviceIsIdle) {
    ScriptedIdle idle{VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_UNKNOWN, VK_SUCCESS};
    RecordingPause pause;
    const harmonia::core::QuiesceBackoff policy{};
    EXPECT_EQ(harmonia::core::retryUntilQuiescent(policy, std::ref(idle), std::ref(pause)), VK_SUCCESS);
    EXPECT_EQ(idle.m_calls, 4U);
    ASSERT_EQ(pause.m_count, 3U);
    EXPECT_EQ(pause.m_pauses[0], 1ms);
    EXPECT_EQ(pause.m_pauses[1], 2ms);
    EXPECT_EQ(pause.m_pauses[2], 4ms);
}

TEST(QuiesceBackoff, ADeviceLossEndsTheRetryAtOnce) {
    ScriptedIdle idle{VK_ERROR_DEVICE_LOST};
    RecordingPause pause;
    EXPECT_EQ(harmonia::core::retryUntilQuiescent(harmonia::core::QuiesceBackoff{}, std::ref(idle), std::ref(pause)),
              VK_ERROR_DEVICE_LOST);
    EXPECT_EQ(idle.m_calls, 1U);
    EXPECT_EQ(pause.m_count, 0U);
}

TEST(QuiesceBackoff, AnIdleDeviceCostsNoPause) {
    ScriptedIdle idle{VK_SUCCESS};
    RecordingPause pause;
    EXPECT_EQ(harmonia::core::retryUntilQuiescent(harmonia::core::QuiesceBackoff{}, std::ref(idle), std::ref(pause)),
              VK_SUCCESS);
    EXPECT_EQ(idle.m_calls, 1U);
    EXPECT_EQ(pause.m_count, 0U);
}
