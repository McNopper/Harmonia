// Unit tests — the warm-entry retry policy of the pipeline binary cache
// (core/PipelineBinaryCache.hpp, A27): the decision table of EntryRetry and the loop of
// useEntryWithRetry with the failure injected through the attempt. Pure CPU: no device, no
// cache file.

#include <cstdint>
#include <gtest/gtest.h>
#include <tuple>
#include <vector>

#include "harmonia/core/PipelineBinaryCache.hpp"

namespace {

using harmonia::core::EntryAttempt;
using harmonia::core::EntryDecision;
using harmonia::core::EntryRetry;
using harmonia::core::useEntryWithRetry;

} // namespace

TEST(EntryRetryDecision, AMissingCorruptOrRefusedEntryIsRecapturedAtOnce) {
    EntryRetry retry;
    EXPECT_FALSE(retry.retried());
    EXPECT_EQ(retry.decide(EntryAttempt::Loaded), EntryDecision::UseEntry);
    EXPECT_EQ(retry.decide(EntryAttempt::Missing), EntryDecision::Recapture) << "a plain miss";
    EXPECT_EQ(retry.decide(EntryAttempt::Corrupt), EntryDecision::Recapture) << "proven by our own parser";
    EXPECT_EQ(retry.decide(EntryAttempt::CompileRequired), EntryDecision::Recapture) << "proven by the driver";
    EXPECT_EQ(retry.decide(EntryAttempt::Fatal), EntryDecision::Stop) << "a timeout keeps the entry";
    EXPECT_FALSE(retry.retried()) << "none of these is a retry";
}

TEST(EntryRetryDecision, OneDriverFailureRetriesAndTheSecondDeletes) {
    EntryRetry retry;
    EXPECT_EQ(retry.decide(EntryAttempt::DriverRejected), EntryDecision::RetrySameEntry)
        << "one transient vkCreatePipelineBinariesKHR failure never deletes the warm entry";
    EXPECT_TRUE(retry.retried());
    EXPECT_EQ(retry.decide(EntryAttempt::DriverRejected), EntryDecision::Recapture)
        << "the driver rejected the same entry twice: it is deleted";
    // The other outcomes keep their meaning after the retry was spent.
    EntryRetry spent;
    EXPECT_EQ(spent.decide(EntryAttempt::DriverRejected), EntryDecision::RetrySameEntry);
    EXPECT_EQ(spent.decide(EntryAttempt::Missing), EntryDecision::Recapture);
    EXPECT_EQ(spent.decide(EntryAttempt::Fatal), EntryDecision::Stop);
}

TEST(UseEntryWithRetry, TheFailureIsInjectedThroughTheAttempt) {
    const auto run = [](std::vector<EntryAttempt> failures) {
        std::size_t calls = 0;
        EntryRetry retry;
        const auto result = useEntryWithRetry(retry, [&]() -> std::expected<int, EntryAttempt> {
            const std::size_t index = calls++;
            if (index < failures.size()) {
                return std::unexpected(failures[index]);
            }
            return 42;
        });
        return std::tuple{result.has_value(), calls, retry.retried()};
    };

    // A warm entry that the driver rejects once: the same entry is read again and used.
    auto [recovered, calls, retried] = run({EntryAttempt::DriverRejected});
    EXPECT_TRUE(recovered);
    EXPECT_EQ(calls, 2U);
    EXPECT_TRUE(retried);
    // Rejected twice: two attempts, then recapture; never a third.
    auto [twiceOk, twiceCalls, twiceRetried] = run({EntryAttempt::DriverRejected, EntryAttempt::DriverRejected});
    EXPECT_FALSE(twiceOk);
    EXPECT_EQ(twiceCalls, 2U);
    EXPECT_TRUE(twiceRetried);
    // A missing or corrupt entry is not retried.
    EXPECT_EQ(std::get<1>(run({EntryAttempt::Missing})), 1U);
    EXPECT_EQ(std::get<1>(run({EntryAttempt::Corrupt})), 1U);
    EXPECT_EQ(std::get<1>(run({EntryAttempt::CompileRequired})), 1U);
    EXPECT_EQ(std::get<1>(run({EntryAttempt::Fatal})), 1U);
    EXPECT_EQ(std::get<1>(run({})), 1U) << "a hit on the first attempt";
    // The retry re-reads the same entry: a corrupt read on the second attempt recaptures.
    auto [secondCorruptOk, secondCorruptCalls, secondCorruptRetried] =
        run({EntryAttempt::DriverRejected, EntryAttempt::Corrupt});
    EXPECT_FALSE(secondCorruptOk);
    EXPECT_EQ(secondCorruptCalls, 2U);
    EXPECT_TRUE(secondCorruptRetried);
}
