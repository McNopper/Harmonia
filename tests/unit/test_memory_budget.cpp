// Unit tests — the device-memory budget decision (core/MemoryBudget.hpp): the pure
// verdict over usage, budget, cap and fail-over (with the receipt of the budget-guard
// run), the guard-scope parser, the own/foreign split and the pressure levels.
// Pure CPU: nothing here touches Vulkan.

#include <cstdint>
#include <gtest/gtest.h>
#include <optional>
#include <string>

#include "harmonia/core/MemoryBudget.hpp"

namespace {

constexpr std::uint64_t kMiB = 1024ULL * 1024ULL;
using harmonia::core::BudgetVerdict;

[[nodiscard]] std::optional<std::string> text(const char* raw) {
    return raw == nullptr ? std::nullopt : std::optional<std::string>{raw};
}

} // namespace

TEST(MemoryBudgetDecision, TheRecordedReceiptRefusesOverBudgetAndOverTheCap) {
    // memopt_verify: 11 175 MiB used of a 10 870 MiB OS budget, configured cap 1 726 MiB.
    EXPECT_EQ(harmonia::core::evaluateBudget(11'175U * kMiB, 10'870U * kMiB, 1'726U * kMiB, false),
              BudgetVerdict::Refuse);
    EXPECT_EQ(harmonia::core::evaluateBudget(11'175U * kMiB, 10'870U * kMiB, 1'726U * kMiB, true),
              BudgetVerdict::Refuse);
    // The cap alone refuses, far below the advisory thresholds.
    EXPECT_EQ(harmonia::core::evaluateBudget(100U * kMiB, 10'870U * kMiB, 50U * kMiB, false), BudgetVerdict::Refuse);
    // Over the OS budget refuses only with HARMONIA_FAIL_OVER_BUDGET=1.
    EXPECT_EQ(harmonia::core::evaluateBudget(11'175U * kMiB, 10'870U * kMiB, 0U, true), BudgetVerdict::Refuse);
    EXPECT_EQ(harmonia::core::evaluateBudget(11'175U * kMiB, 10'870U * kMiB, 0U, false), BudgetVerdict::Warn);
}

TEST(MemoryBudgetDecision, ADisarmedGuardOnlyWarns) {
    // Above 80 percent of the budget: the advisory.
    EXPECT_EQ(harmonia::core::evaluateBudget(9'500U * kMiB, 10'870U * kMiB, 0U, false), BudgetVerdict::Warn);
    EXPECT_EQ(harmonia::core::evaluateBudget(9'500U * kMiB, 10'870U * kMiB, 20'000U * kMiB, true), BudgetVerdict::Warn);
    // Under 80 percent but less than 1.5 GiB of headroom: the advisory too.
    EXPECT_EQ(harmonia::core::evaluateBudget(2'700U * kMiB, 4'000U * kMiB, 0U, false), BudgetVerdict::Warn);
    EXPECT_EQ(harmonia::core::evaluateBudget(2'400U * kMiB, 4'000U * kMiB, 0U, false), BudgetVerdict::Ok);
}

TEST(MemoryBudgetDecision, WithinTheThresholdsIsOk) {
    // The same receipt, before the capture: 2 350 MiB used, 9 876 MiB free.
    EXPECT_EQ(harmonia::core::evaluateBudget(2'350U * kMiB, 10'870U * kMiB, 0U, false), BudgetVerdict::Ok);
    EXPECT_EQ(harmonia::core::evaluateBudget(2'350U * kMiB, 10'870U * kMiB, 0U, true), BudgetVerdict::Ok);
    // Exactly 80 percent is not above them.
    EXPECT_EQ(harmonia::core::evaluateBudget(8'000U * kMiB, 10'000U * kMiB, 0U, false), BudgetVerdict::Ok);
    // Nothing to compare against.
    EXPECT_EQ(harmonia::core::evaluateBudget(11'175U * kMiB, 0U, 0U, true), BudgetVerdict::Ok);
}

TEST(MemoryBudgetScope, OffCaptureAndAlwaysParseAndEverythingElseIsTheDefault) {
    namespace harmonia_core = harmonia::core;
    using harmonia_core::BudgetGuardScope;
    EXPECT_EQ(harmonia_core::parseBudgetGuardScope(text("off")).value, BudgetGuardScope::Off);
    EXPECT_TRUE(harmonia_core::parseBudgetGuardScope(text("off")).valid);
    EXPECT_EQ(harmonia_core::parseBudgetGuardScope(text("capture")).value, BudgetGuardScope::Capture);
    EXPECT_EQ(harmonia_core::parseBudgetGuardScope(text("always")).value, BudgetGuardScope::Always);
    EXPECT_FALSE(harmonia_core::parseBudgetGuardScope(std::nullopt).valid);
    EXPECT_EQ(harmonia_core::parseBudgetGuardScope(std::nullopt).value, BudgetGuardScope::Capture);
    for (const char* raw : {"", "CAPTURE", "always ", "1", "true", "sometimes"}) {
        const auto parsed = harmonia_core::parseBudgetGuardScope(text(raw));
        EXPECT_FALSE(parsed.valid) << raw;
        EXPECT_EQ(parsed.value, BudgetGuardScope::Capture) << raw;
    }
    // Nothing set: today's behavior, the guard in captures only.
    EXPECT_EQ(harmonia_core::budgetGuardScope(), BudgetGuardScope::Capture);
}

TEST(MemoryBudgetSplit, OwnIsTheProcessAndForeignIsTheRest) {
    using harmonia::core::HeapSplit;
    EXPECT_EQ(harmonia::core::splitHeapUsage(1'000U, 300U), (HeapSplit{.ownBytes = 300U, .foreignBytes = 700U}));
    EXPECT_EQ(harmonia::core::splitHeapUsage(1'000U, 0U), (HeapSplit{.ownBytes = 0U, .foreignBytes = 1'000U}));
    EXPECT_EQ(harmonia::core::splitHeapUsage(1'000U, 1'000U), (HeapSplit{.ownBytes = 1'000U, .foreignBytes = 0U}));
    // A heap cannot hold more of this process than it holds in total: foreign never wraps.
    EXPECT_EQ(harmonia::core::splitHeapUsage(1'000U, 4'000U), (HeapSplit{.ownBytes = 1'000U, .foreignBytes = 0U}));
    EXPECT_EQ(harmonia::core::splitHeapUsage(0U, 0U), (HeapSplit{}));
}

TEST(MemoryBudgetPressure, LevelsFollowTheHeadroomLeftByOtherProcesses) {
    using harmonia::core::foreignPressureLevel;
    const std::uint64_t budget = 10'870U * kMiB;
    const std::uint64_t warn = 1'536U * kMiB; // HARMONIA_FOREIGN_PRESSURE_WARN_MIB
    EXPECT_EQ(foreignPressureLevel(budget, 2'350U * kMiB, warn), 0U);
    EXPECT_EQ(foreignPressureLevel(budget, budget - warn, warn), 0U);
    EXPECT_EQ(foreignPressureLevel(budget, budget - warn + 1U, warn), 1U);
    EXPECT_EQ(foreignPressureLevel(budget, budget - warn / 4U, warn), 1U);
    EXPECT_EQ(foreignPressureLevel(budget, budget - warn / 4U + 1U, warn), 2U);
    EXPECT_EQ(foreignPressureLevel(budget, budget - 1U, warn), 2U);
    EXPECT_EQ(foreignPressureLevel(budget, budget, warn), 3U);
    EXPECT_EQ(foreignPressureLevel(budget, budget + 305U * kMiB, warn), 3U);
    // Off: a threshold of 0, or no budget.
    EXPECT_EQ(foreignPressureLevel(budget, budget + 1U, 0U), 0U);
    EXPECT_EQ(foreignPressureLevel(0U, 1U, warn), 0U);
}

TEST(MemoryBudgetPressure, EveryLevelIsReportedOnce) {
    harmonia::core::ForeignPressureTracker tracker;
    EXPECT_FALSE(tracker.observe(0U));
    EXPECT_TRUE(tracker.observe(1U));
    EXPECT_FALSE(tracker.observe(1U));
    EXPECT_FALSE(tracker.observe(0U));
    EXPECT_TRUE(tracker.observe(2U));
    EXPECT_FALSE(tracker.observe(2U));
    EXPECT_TRUE(tracker.observe(3U));
    EXPECT_FALSE(tracker.observe(3U));
    EXPECT_FALSE(tracker.observe(1U));
    EXPECT_FALSE(tracker.observe(32U));
}

TEST(MemoryBudgetHeaps, TheGuardJudgesTheHeapWithTheLargestBudget) {
    harmonia::core::DeviceHeapBudgets heaps{};
    EXPECT_EQ(heaps.largest(), nullptr);
    heaps.heaps[0] = {.heap = 1U, .usageBytes = 100U, .budgetBytes = 1'000U};
    heaps.heaps[1] = {.heap = 0U, .usageBytes = 100U, .budgetBytes = 11'000U};
    heaps.count = 2U;
    heaps.known = true;
    ASSERT_NE(heaps.largest(), nullptr);
    EXPECT_EQ(heaps.largest()->heap, 0U);
    EXPECT_EQ(heaps.largest()->budgetBytes, 11'000U);
}
