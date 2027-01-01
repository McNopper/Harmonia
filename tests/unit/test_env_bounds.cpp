// Unit tests — the environment-controlled bounds (core/EnvBounds.hpp, core/OneShot.hpp):
// the seconds and MiB parsers, and the defaults of the four bounded waits when no
// variable is set. Pure CPU: nothing here touches Vulkan.

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <gtest/gtest.h>
#include <limits>
#include <optional>
#include <string>

#include "harmonia/app/IFrameCompletion.hpp"
#include "harmonia/core/OneShot.hpp"

namespace {

[[nodiscard]] std::optional<std::string> seconds(const char* raw) {
    return raw == nullptr ? std::nullopt : std::optional<std::string>{raw};
}

[[nodiscard]] std::optional<std::string> mib(const char* raw) {
    return raw == nullptr ? std::nullopt : std::optional<std::string>{raw};
}

/// Sets one environment variable for a scope and removes it afterwards.
class ScopedEnv {
  public:
    ScopedEnv(const char* name, const char* value) : m_name(name) {
#ifdef _WIN32
        m_result = _putenv_s(name, value);
#else
        m_result = setenv(name, value, 1);
#endif
    }
    ~ScopedEnv() {
#ifdef _WIN32
        static_cast<void>(_putenv_s(m_name, ""));
#else
        unsetenv(m_name);
#endif
    }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;
    int m_result = 0;

  private:
    const char* m_name;
};

} // namespace

TEST(EnvSecondsParser, UnsetAndEmptyKeepTheDefaultSilently) {
    const auto unset = harmonia::core::env_bounds::parseSeconds(std::nullopt, 60.0);
    EXPECT_FALSE(unset.valid);
    EXPECT_EQ(unset.value, 60.0);
    const auto empty = harmonia::core::env_bounds::parseSeconds(seconds(""), 60.0);
    EXPECT_FALSE(empty.valid);
    EXPECT_EQ(empty.value, 60.0);
}

TEST(EnvSecondsParser, FinitePositiveNumbersInsideTheRangeAreTaken) {
    for (const char* raw : {"1", "60", "1200", "0.5e1", "86400", " 30"}) {
        const auto parsed = harmonia::core::env_bounds::parseSeconds(seconds(raw), 60.0);
        EXPECT_TRUE(parsed.valid) << raw;
    }
    EXPECT_EQ(harmonia::core::env_bounds::parseSeconds(seconds("1200"), 60.0).value, 1200.0);
    EXPECT_EQ(harmonia::core::env_bounds::parseSeconds(seconds("2.5"), 60.0).value, 2.5);
}

TEST(EnvSecondsParser, EverythingElseKeepsTheDefault) {
    for (const char* raw : {"abc", "60s", "sixty", "nan", "inf", "-inf", "1e400", "0", "-5", "0.5", "86400.5", "1,5"}) {
        const auto parsed = harmonia::core::env_bounds::parseSeconds(seconds(raw), 60.0);
        EXPECT_FALSE(parsed.valid) << raw;
        EXPECT_EQ(parsed.value, 60.0) << raw;
    }
}

TEST(EnvSecondsParser, TheRangeIsOneSecondToOneDay) {
    EXPECT_TRUE(harmonia::core::env_bounds::parseSeconds(seconds("1"), 60.0).valid);
    EXPECT_FALSE(harmonia::core::env_bounds::parseSeconds(seconds("0.999"), 60.0).valid);
    EXPECT_TRUE(harmonia::core::env_bounds::parseSeconds(seconds("86400"), 60.0).valid);
    EXPECT_FALSE(harmonia::core::env_bounds::parseSeconds(seconds("86401"), 60.0).valid);
}

TEST(EnvMiBParser, WholeMiBAreTakenAndEverythingElseKeepsTheDefault) {
    namespace env_bounds = harmonia::core::env_bounds;
    EXPECT_EQ(env_bounds::parseMiB(mib("12288"), 1U).value, 12288U);
    EXPECT_TRUE(env_bounds::parseMiB(mib("12288"), 1U).valid);
    EXPECT_EQ(env_bounds::parseMiB(mib("0"), 1U).value, 0U);
    EXPECT_TRUE(env_bounds::parseMiB(mib("0"), 1U).valid);
    EXPECT_FALSE(env_bounds::parseMiB(std::nullopt, 7U).valid);
    EXPECT_EQ(env_bounds::parseMiB(std::nullopt, 7U).value, 7U);
    for (const char* raw : {"", "-5", "1.5", "1 MiB", "0x10", " 4", "17592186044416", "99999999999999999999999"}) {
        const auto parsed = env_bounds::parseMiB(mib(raw), 7U);
        EXPECT_FALSE(parsed.valid) << raw;
        EXPECT_EQ(parsed.value, 7U) << raw;
    }
    // The largest amount whose bytes still fit in 64 bits: (2^64 - 1) / 2^20 MiB.
    const auto huge = env_bounds::parseMiB(mib("17592186044415"), 7U);
    EXPECT_TRUE(huge.valid);
    EXPECT_EQ(huge.value, 17'592'186'044'415ULL);
}

TEST(EnvSecondsReader, ReadsTheVariableAndKeepsTheDefaultForAnInvalidValue) {
    // A variable of its own, so the cached accessors of the engine are not involved.
    {
        const ScopedEnv set("HARMONIA_TEST_BOUNDS_S", "7");
        ASSERT_EQ(set.m_result, 0);
        EXPECT_EQ(harmonia::core::envSeconds("HARMONIA_TEST_BOUNDS_S", 60.0), 7.0);
    }
    {
        const ScopedEnv set("HARMONIA_TEST_BOUNDS_S", "soon");
        ASSERT_EQ(set.m_result, 0);
        // Prints the one warning of an invalid value; the default stays.
        EXPECT_EQ(harmonia::core::envSeconds("HARMONIA_TEST_BOUNDS_S", 60.0), 60.0);
    }
    EXPECT_EQ(harmonia::core::envSeconds("HARMONIA_TEST_BOUNDS_S", 60.0), 60.0);
}

TEST(EnvBounds, TheFourBoundedWaitsDefaultToTheirDocumentedValues) {
    // The variables are unset in a test environment; the accessors read them once.
    EXPECT_EQ(harmonia::core::kCompletionWaitTimeoutNs, 60'000'000'000ULL);
    EXPECT_EQ(harmonia::core::kCreationWaitTimeoutNs, 1200'000'000'000ULL);
    EXPECT_EQ(harmonia::core::oneShotTimeoutNs(), harmonia::core::kCompletionWaitTimeoutNs);
    EXPECT_EQ(harmonia::core::pipelineCreateTimeoutNs(), harmonia::core::kCreationWaitTimeoutNs);
    EXPECT_EQ(harmonia::core::quiesceTimeout(), std::chrono::seconds{60});
    EXPECT_EQ(harmonia::app::drainDeadline(), std::chrono::seconds{60});
}

TEST(EnvBounds, TheCreationBoundKeepsMarginOverAFreshDriverJit) {
    // A26: a fresh theia.gi creation measured 512 s. The default must stay well above it.
    EXPECT_GT(harmonia::core::kCreationWaitTimeoutNs, 512ULL * 1'000'000'000ULL * 2ULL);
}
