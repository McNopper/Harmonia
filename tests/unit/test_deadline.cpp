// Unit tests - the deadline arithmetic of the bounded frame drain (core/Deadline.hpp,
// app/IFrameCompletion.hpp). Pure CPU: the clock is passed in, and the one drain case
// here needs no command pool because an expired deadline fails before any work.

#include <chrono>
#include <cstdint>
#include <gtest/gtest.h>

#include "harmonia/app/IFrameCompletion.hpp"
#include "harmonia/core/CommandPool.hpp"
#include "harmonia/core/Deadline.hpp"

namespace {

using namespace std::chrono_literals;
using Clock = harmonia::core::Deadline::Clock;
using TimePoint = harmonia::core::Deadline::TimePoint;

/// A producer that is asked whether it is ready; the test reads the count.
class CountingCompletion final : public harmonia::app::IFrameCompletion {
  public:
    std::expected<bool, VkResult> ready() noexcept override {
        ++readyCalls;
        return false;
    }
    VkResult recordContinuation(VkCommandBuffer) noexcept override {
        ++continuations;
        return VK_SUCCESS;
    }
    std::uint64_t readyCalls = 0;
    std::uint64_t continuations = 0;
};

} // namespace

TEST(Deadline, ExpiresAtTheStartPlusTheBudget) {
    const TimePoint start = TimePoint{5s};
    const harmonia::core::Deadline deadline{start, 60s};
    EXPECT_EQ(deadline.budget(), 60s);
    EXPECT_EQ(deadline.point(), TimePoint{65s});
    EXPECT_FALSE(deadline.expired(TimePoint{5s}));
    EXPECT_FALSE(deadline.expired(TimePoint{64s + 999ms}));
    EXPECT_TRUE(deadline.expired(TimePoint{65s}));
    EXPECT_TRUE(deadline.expired(TimePoint{90s}));
}

TEST(Deadline, RemainingIsTheTimeLeftAndZeroAfterwards) {
    const harmonia::core::Deadline deadline{TimePoint{5s}, 60s};
    EXPECT_EQ(deadline.remaining(TimePoint{5s}), 60s);
    EXPECT_EQ(deadline.remaining(TimePoint{60s}), 5s);
    EXPECT_EQ(deadline.remaining(TimePoint{65s}), Clock::duration::zero());
    EXPECT_EQ(deadline.remaining(TimePoint{70s}), Clock::duration::zero());
}

TEST(Deadline, FromNowStartsAtTheGivenInstant) {
    const harmonia::core::Deadline deadline = harmonia::core::Deadline::fromNow(1500ms, TimePoint{10s});
    EXPECT_EQ(deadline.point(), TimePoint{11s + 500ms});
    EXPECT_EQ(deadline.remaining(TimePoint{10s}), 1500ms);
}

TEST(DrainDeadline, TheDrainFailsAProducerThatNeverReportsReadyBeforeTheDeadline) {
    // The drain deadline itself is HARMONIA_DRAIN_DEADLINE_S (60 s by default).
    EXPECT_EQ(harmonia::app::drainDeadline(), 60s);
    CountingCompletion work;
    const harmonia::core::CommandPool noPool; // never reached: the deadline is checked first
    // A deadline that is already used up fails the frame before the producer is asked.
    const harmonia::core::Deadline expired{Clock::now() - 61s, 60s};
    ASSERT_TRUE(expired.expired());
    EXPECT_EQ(harmonia::app::drainFrameWork(work, noPool, expired), VK_TIMEOUT);
    EXPECT_EQ(work.readyCalls, 0U);
    EXPECT_EQ(work.continuations, 0U);
    // A zero budget is used up at the instant it starts.
    const harmonia::core::Deadline immediate{Clock::now(), Clock::duration::zero()};
    EXPECT_EQ(harmonia::app::drainFrameWork(work, noPool, immediate), VK_TIMEOUT);
    EXPECT_EQ(work.readyCalls, 0U);
}
