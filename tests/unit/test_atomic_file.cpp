// Unit tests — the atomic file write (core/AtomicFile.hpp, C13): two writers replace one
// file concurrently while a reader reads it, and the reader sees only complete contents.
// Pure CPU: a temporary directory of the file system, no Vulkan.

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "harmonia/core/AtomicFile.hpp"

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

namespace fs = std::filesystem;
using harmonia::core::readFile;
using harmonia::core::writeFileAtomically;

constexpr std::size_t kPayloadBytes = 256U * 1024U;

/// A complete file of @p bytes, every byte the filler.
[[nodiscard]] std::vector<std::byte> payload(std::uint8_t filler) {
    return std::vector<std::byte>(kPayloadBytes, std::byte{filler});
}

/// A file read by a plain stream, as a reader that knows nothing of the atomic write does.
[[nodiscard]] std::vector<std::byte> readByStream(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const std::span<const std::byte> bytes = std::as_bytes(std::span<const char>{text});
    return std::vector<std::byte>{bytes.begin(), bytes.end()};
}

/// True when @p bytes are one complete payload: non-empty, one filler value throughout.
[[nodiscard]] bool isOnePayload(const std::vector<std::byte>& bytes) {
    if (bytes.empty()) {
        return false;
    }
    const std::byte first = bytes.front();
    for (const std::byte b : bytes) {
        if (b != first) {
            return false;
        }
    }
    return true;
}

/// The files of @p dir.
[[nodiscard]] std::vector<fs::path> filesIn(const fs::path& dir) {
    std::vector<fs::path> files;
    for (const auto& item : fs::directory_iterator(dir)) {
        files.push_back(item.path());
    }
    return files;
}

} // namespace

namespace {

/// The process id AtomicFile writes into a temporary file's name: GetCurrentProcessId on
/// Windows, getpid on POSIX - the same sources AtomicFile.hpp uses.
[[nodiscard]] long currentProcessId() {
#if defined(_WIN32)
    return static_cast<long>(::GetCurrentProcessId());
#else
    return static_cast<long>(::getpid());
#endif
}

} // namespace

TEST(AtomicFileWrite, ReplacesTheTargetAndLeavesNoTemporaryFile) {
    const fs::path dir = fs::temp_directory_path() / "harmonia.atomicFile.test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    ASSERT_TRUE(fs::create_directories(dir, ec)) << dir;
    const fs::path target = dir / "entry.pbinc";
    // The temporary name: the target, then the process id and a serial number, then .tmp.
    const std::string firstTemporary = harmonia::core::atomicTemporaryPath(target).filename().string();
    const std::string secondTemporary = harmonia::core::atomicTemporaryPath(target).filename().string();
    EXPECT_NE(firstTemporary, secondTemporary) << "every write has its own temporary file";
    EXPECT_EQ(firstTemporary.find("entry.pbinc."), 0U) << firstTemporary;
    EXPECT_EQ(firstTemporary.substr(firstTemporary.size() - 4), ".tmp") << firstTemporary;
    EXPECT_EQ(firstTemporary.substr(12, firstTemporary.find('.', 12) - 12), std::to_string(currentProcessId()))
        << firstTemporary;

    ASSERT_TRUE(writeFileAtomically(target, payload(1U)).has_value());
    const auto first = readFile(target);
    ASSERT_TRUE(first.has_value()) << first.error();
    EXPECT_EQ(first.value(), payload(1U));
    EXPECT_EQ(readByStream(target), payload(1U)) << "a plain stream reads the same bytes";
    ASSERT_TRUE(writeFileAtomically(target, payload(2U)).has_value());
    const auto second = readFile(target);
    ASSERT_TRUE(second.has_value()) << second.error();
    EXPECT_EQ(second.value(), payload(2U)) << "the second write replaces the first";
    // The directory holds the target and nothing else.
    EXPECT_EQ(filesIn(dir), std::vector<fs::path>{target});
    // A missing file is an error, not an empty read.
    EXPECT_FALSE(readFile(dir / "missing.pbinc").has_value());
    fs::remove_all(dir, ec);
}

TEST(AtomicFileWrite, ATargetInsideAMissingDirectoryFailsAndLeavesNothing) {
    const fs::path dir = fs::temp_directory_path() / "harmonia.atomicFile.test.missing";
    std::error_code ec;
    fs::remove_all(dir, ec);
    const fs::path target = dir / "sub" / "entry.pbinc";
    const auto written = writeFileAtomically(target, payload(3U));
    ASSERT_FALSE(written.has_value());
    EXPECT_FALSE(written.error().empty());
    EXPECT_FALSE(fs::exists(dir, ec)) << "nothing is created for a failed write";
}

TEST(AtomicFileWrite, TwoWritersNeverShowAReaderAPartialFile) {
    const fs::path dir = fs::temp_directory_path() / "harmonia.atomicFile.test.writers";
    std::error_code ec;
    fs::remove_all(dir, ec);
    ASSERT_TRUE(fs::create_directories(dir, ec)) << dir;
    const fs::path target = dir / "entry.pbinc";
    ASSERT_TRUE(writeFileAtomically(target, payload(7U)).has_value()) << "the file exists before the writers start";

    // Two writers with distinct contents, as two agents sharing one executable directory,
    // and a reader that keeps reading the target while they replace it. The reader reads
    // the way the pipeline cache does (core::readFile), so a replacement never waits for it.
    const std::vector<std::byte> a = payload(0xAAU);
    const std::vector<std::byte> b = payload(0x55U);
    constexpr int kIterations = 200;
    std::atomic<bool> stop{false};
    std::atomic<int> partialReads{0};
    std::atomic<int> reads{0};
    std::atomic<int> failedWrites{0};
    std::atomic<int> failedReads{0};

    const auto writer = [&](const std::vector<std::byte>& bytes) {
        for (int i = 0; i < kIterations; ++i) {
            if (const auto written = writeFileAtomically(target, bytes); !written) {
                ++failedWrites;
            }
        }
    };
    const auto reader = [&] {
        while (!stop.load(std::memory_order_acquire)) {
            const auto file = readFile(target);
            if (!file) {
                ++failedReads;
                continue;
            }
            ++reads;
            if (!isOnePayload(file.value())) {
                ++partialReads;
            }
        }
    };

    std::thread readerThread(reader);
    std::thread writerA(writer, std::cref(a));
    std::thread writerB(writer, std::cref(b));
    writerA.join();
    writerB.join();
    stop.store(true, std::memory_order_release);
    readerThread.join();

    EXPECT_EQ(failedWrites.load(), 0) << "every write of both writers succeeded while the file was read";
    EXPECT_EQ(failedReads.load(), 0) << "the target existed for every read: a rename is atomic";
    EXPECT_GT(reads.load(), 0);
    EXPECT_EQ(partialReads.load(), 0) << "a reader saw a partial file";
    const std::vector<std::byte> final = readFile(target).value();
    EXPECT_TRUE(isOnePayload(final));
    EXPECT_TRUE(final == a || final == b) << "the target is one of the two complete contents";
    // No temporary file of either writer is left behind.
    EXPECT_EQ(filesIn(dir), std::vector<fs::path>{target});
    fs::remove_all(dir, ec);
}

#if defined(_WIN32)
// A reader that denies deletion (an editor, a virus scanner) keeps the plain rename from
// replacing the file on Windows. The write then fails cleanly - reported, nothing partial,
// no temporary file left - and the target keeps its previous complete content; once the
// reader is gone, the same write succeeds. POSIX renames over an open reader, so this case
// exists on Windows only.
TEST(AtomicFileWrite, AReaderThatDeniesDeletionMakesTheWriteFailCleanly) {
    const fs::path dir = fs::temp_directory_path() / "harmonia.atomicFile.test.denied";
    std::error_code ec;
    fs::remove_all(dir, ec);
    ASSERT_TRUE(fs::create_directories(dir, ec)) << dir;
    const fs::path target = dir / "entry.pbinc";
    ASSERT_TRUE(writeFileAtomically(target, payload(4U)).has_value());

    std::ifstream denying(target, std::ios::binary); // FILE_SHARE_READ | FILE_SHARE_WRITE, no delete
    ASSERT_TRUE(denying.is_open());
    const auto written = writeFileAtomically(target, payload(9U));
    ASSERT_FALSE(written.has_value());
    EXPECT_NE(written.error().find("cannot rename"), std::string::npos) << written.error();
    denying.close();

    EXPECT_EQ(readByStream(target), payload(4U)) << "the previous complete content is untouched";
    EXPECT_EQ(filesIn(dir), std::vector<fs::path>{target}) << "the temporary file is gone";
    ASSERT_TRUE(writeFileAtomically(target, payload(9U)).has_value()) << "and the write succeeds afterwards";
    EXPECT_EQ(readByStream(target), payload(9U));
    fs::remove_all(dir, ec);
}
#endif
