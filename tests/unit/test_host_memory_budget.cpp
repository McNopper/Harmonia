// Unit tests — the host-commit guard (core/HostMemoryBudget.hpp): the pure policy over
// the available commit, and the real system value of the machine the test runs on.
// Pure CPU: nothing here touches Vulkan.

#include <cstdint>
#include <gtest/gtest.h>
#include <iostream>

#include "harmonia/core/HostMemoryBudget.hpp"

namespace {

constexpr std::uint64_t kMiB = 1024ULL * 1024ULL;
using harmonia::core::HostBudgetVerdict;
using harmonia::core::HostCommit;

[[nodiscard]] HostCommit commit(std::uint64_t availableMiB) {
    return {.availableBytes = availableMiB * kMiB, .limitBytes = 36'864U * kMiB, .known = true};
}

} // namespace

TEST(HostBudgetPolicy, DefaultsAreTwelveGiBBudgetTwoGiBFloorAndWarn) {
    const harmonia::core::HostBudgetPolicy policy{};
    EXPECT_EQ(policy.budgetBytes, 12'288U * kMiB);
    EXPECT_EQ(policy.floorBytes, 2'048U * kMiB);
    EXPECT_FALSE(policy.refuseOverBudget);
    // The variables are unset in a test environment: the configured policy is the default.
    const harmonia::core::HostBudgetPolicy& configured = harmonia::core::hostBudgetPolicy();
    EXPECT_EQ(configured.budgetBytes, 12'288U * kMiB);
    EXPECT_EQ(configured.floorBytes, 2'048U * kMiB);
    EXPECT_FALSE(configured.refuseOverBudget);
}

TEST(HostBudgetDecision, EnoughCommitIsOk) {
    // The audit's snapshot: 14.7 GiB of commit available on an idle machine.
    EXPECT_EQ(harmonia::core::evaluateHostBudget(commit(15'000U), {}), HostBudgetVerdict::Ok);
    EXPECT_EQ(harmonia::core::evaluateHostBudget(commit(15'000U), {.refuseOverBudget = true}), HostBudgetVerdict::Ok);
    // Exactly the budget is not under it.
    EXPECT_EQ(harmonia::core::evaluateHostBudget(commit(12'288U), {}), HostBudgetVerdict::Ok);
}

TEST(HostBudgetDecision, UnderTheBudgetWarnsOrRefuses) {
    EXPECT_EQ(harmonia::core::evaluateHostBudget(commit(12'287U), {}), HostBudgetVerdict::Warn);
    EXPECT_EQ(harmonia::core::evaluateHostBudget(commit(10'000U), {}), HostBudgetVerdict::Warn);
    EXPECT_EQ(harmonia::core::evaluateHostBudget(commit(10'000U), {.refuseOverBudget = true}),
              HostBudgetVerdict::Refuse);
    EXPECT_EQ(harmonia::core::evaluateHostBudget(commit(2'100U), {.refuseOverBudget = true}),
              HostBudgetVerdict::Refuse);
}

TEST(HostBudgetDecision, UnderTheFloorRefusesEvenWhileWarnOnly) {
    EXPECT_EQ(harmonia::core::evaluateHostBudget(commit(2'047U), {}), HostBudgetVerdict::Refuse);
    EXPECT_EQ(harmonia::core::evaluateHostBudget(commit(0U), {}), HostBudgetVerdict::Refuse);
    EXPECT_EQ(harmonia::core::evaluateHostBudget(commit(2'047U), {.refuseOverBudget = true}),
              HostBudgetVerdict::Refuse);
    // The floor check of the load itself: exactly the floor is still above it.
    EXPECT_TRUE(harmonia::core::hostCommitUnderFloor(commit(2'047U), {}));
    EXPECT_FALSE(harmonia::core::hostCommitUnderFloor(commit(2'048U), {}));
    // A raised floor refuses a load that the default lets through.
    const harmonia::core::HostBudgetPolicy raised{.budgetBytes = 1'024U * kMiB, .floorBytes = 8'192U * kMiB};
    EXPECT_EQ(harmonia::core::evaluateHostBudget(commit(5'000U), raised), HostBudgetVerdict::Refuse);
}

TEST(HostBudgetDecision, AnUnreportedCommitIsOk) {
    const HostCommit unknown{};
    EXPECT_EQ(harmonia::core::evaluateHostBudget(unknown, {.refuseOverBudget = true}), HostBudgetVerdict::Ok);
    EXPECT_FALSE(harmonia::core::hostCommitUnderFloor(unknown, {}));
}

TEST(HostCommit, TheSystemReportsItsCommitCharge) {
    // The real value of this machine (Windows: GlobalMemoryStatusEx, Linux: /proc/meminfo).
    const HostCommit commitNow = harmonia::core::queryHostCommit();
    std::cout << "host commit: available " << commitNow.availableBytes / kMiB << " MiB of "
              << commitNow.limitBytes / kMiB << " MiB\n";
    ASSERT_TRUE(commitNow.known) << "the operating system reports no commit charge";
    EXPECT_GT(commitNow.limitBytes, 0U);
    EXPECT_LE(commitNow.availableBytes, commitNow.limitBytes);
    // The machine this suite runs on has more commit than the floor; the load guard is armed.
    EXPECT_GT(commitNow.availableBytes, harmonia::core::HostBudgetPolicy{}.floorBytes);
}

TEST(HostMemoryExhausted, TheHandlerReportsOnceAndReturnsTheExitCode) {
    // 3, not the command-line error code 2: a host allocation failure is told apart from a bad argument.
    EXPECT_EQ(harmonia::core::kHostMemoryExhaustedExitCode, 3);
    // Prints the one ERROR line of the renderer's std::bad_alloc handler.
    EXPECT_EQ(harmonia::core::logHostMemoryExhausted(), harmonia::core::kHostMemoryExhaustedExitCode);
}
