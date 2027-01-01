// Unit tests — the CPU headroom cap (core/HostThreads.hpp) and its application to
// OpenImageIO (scene/Texture.cpp): the default formula, the parser, the configured value of
// a process without HARMONIA_CPU_THREADS, and the thread count the image library reports.
// Pure CPU: nothing here touches Vulkan.

#include <cstdint>
#include <gtest/gtest.h>
#include <optional>
#include <string>
#include <thread>

#include "harmonia/core/FrameThrottle.hpp"
#include "harmonia/core/HostThreads.hpp"
#include "harmonia/scene/Texture.hpp"

namespace {

[[nodiscard]] std::optional<std::string> text(const char* raw) {
    return raw == nullptr ? std::nullopt : std::optional<std::string>{raw};
}

} // namespace

TEST(HostThreadsDefault, HalfTheMachineAndAtMostEight) {
    using harmonia::core::defaultHostThreads;
    // An unknown count, or a machine of one to three logical CPUs: one thread.
    EXPECT_EQ(defaultHostThreads(0U), 1U);
    EXPECT_EQ(defaultHostThreads(1U), 1U);
    EXPECT_EQ(defaultHostThreads(2U), 1U);
    EXPECT_EQ(defaultHostThreads(3U), 1U);
    // Half of the machine from four logical CPUs on.
    EXPECT_EQ(defaultHostThreads(4U), 2U);
    EXPECT_EQ(defaultHostThreads(6U), 3U);
    EXPECT_EQ(defaultHostThreads(15U), 7U);
    EXPECT_EQ(defaultHostThreads(16U), 8U);
    // The cap: this machine (20 logical CPUs) and anything larger.
    EXPECT_EQ(defaultHostThreads(20U), 8U);
    EXPECT_EQ(defaultHostThreads(64U), 8U);
    EXPECT_EQ(harmonia::core::kHostThreadsCap, 8U);
}

TEST(HostThreadsParser, WholeNumbersBetweenOneAndTheCapAreValid) {
    using harmonia::core::parseHostThreads;
    EXPECT_EQ(parseHostThreads(text("1"), 8U).value, 1U);
    EXPECT_TRUE(parseHostThreads(text("1"), 8U).valid);
    EXPECT_EQ(parseHostThreads(text("3"), 8U).value, 3U);
    EXPECT_EQ(parseHostThreads(text("32"), 8U).value, 32U) << "an explicit value may exceed the default cap";
    EXPECT_EQ(parseHostThreads(text("1024"), 8U).value, 1024U);
    EXPECT_TRUE(parseHostThreads(text("1024"), 8U).valid);
}

TEST(HostThreadsParser, AnythingElseKeepsTheFallbackAndIsReported) {
    using harmonia::core::parseHostThreads;
    // Unset and empty: nothing was asked for (valid == false, silently).
    EXPECT_EQ(parseHostThreads(std::nullopt, 7U).value, 7U);
    EXPECT_FALSE(parseHostThreads(std::nullopt, 7U).valid);
    EXPECT_EQ(parseHostThreads(text(""), 7U).value, 7U);
    EXPECT_FALSE(parseHostThreads(text(""), 7U).valid);
    // Set but not a whole number in range: the fallback stays and valid == false.
    for (const char* raw : {"0", "1025", "-1", "+4", "1.5", "4 threads", "abc", " 4", "4 ", "99999999999999999999"}) {
        const auto parsed = parseHostThreads(text(raw), 7U);
        EXPECT_FALSE(parsed.valid) << raw;
        EXPECT_EQ(parsed.value, 7U) << raw;
    }
}

TEST(HostThreads, AProcessWithoutTheVariableUsesTheMachinesDefaultCap) {
    // HARMONIA_CPU_THREADS is not set in a test environment: the machine profile resolves
    // the default cap, the same value the tidy tool derives from the CPU count.
    const unsigned threads = harmonia::core::hostThreads();
    EXPECT_EQ(threads, harmonia::core::defaultHostThreads(std::thread::hardware_concurrency()));
    EXPECT_GE(threads, harmonia::core::kMinHostThreads);
    EXPECT_LE(threads, harmonia::core::kHostThreadsCap);
    EXPECT_EQ(harmonia::core::machineProfile().cpuThreads, threads);
    EXPECT_EQ(harmonia::core::machineProfile().sourceOf(harmonia::core::ProfileField::CpuThreads),
              harmonia::core::ProfileSource::Default);
}

TEST(ImageIoThreads, TheImageLibraryReportsTheConfiguredCap) {
    // The cap is applied through OIIO's global "threads" attribute and reads back from it.
    harmonia::scene::configureImageIoThreads(3U);
    EXPECT_EQ(harmonia::scene::imageIoThreads(), 3U);
    harmonia::scene::configureImageIoThreads(1U);
    EXPECT_EQ(harmonia::scene::imageIoThreads(), 1U);
    // Never below one thread.
    harmonia::scene::configureImageIoThreads(0U);
    EXPECT_EQ(harmonia::scene::imageIoThreads(), 1U);
    // Back to the machine's cap, as App::bootstrap leaves it.
    harmonia::scene::configureImageIoThreads(harmonia::core::hostThreads());
    EXPECT_EQ(harmonia::scene::imageIoThreads(), harmonia::core::hostThreads());
}
