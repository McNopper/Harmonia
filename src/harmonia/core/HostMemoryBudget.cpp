#include "harmonia/core/HostMemoryBudget.hpp"

#include <cstdio>
#include <cstring>
#include <optional>
#include <string_view>

#include "harmonia/core/Env.hpp"
#include "harmonia/core/EnvBounds.hpp"
#include "harmonia/core/FrameThrottle.hpp"
#include "harmonia/core/Logger.hpp"

#if defined(_WIN32)
#include <windows.h>
#else
#include <cstdint>
#endif

namespace harmonia::core {

namespace {

#if !defined(_WIN32)
/// One `kB` line of /proc/meminfo, or nullopt when the file does not list @p key.
[[nodiscard]] std::optional<std::uint64_t> meminfoKb(const char* key) noexcept {
    std::FILE* file = std::fopen("/proc/meminfo", "r");
    if (file == nullptr) {
        return std::nullopt;
    }
    std::optional<std::uint64_t> value;
    char line[256];
    const std::size_t keyLength = std::strlen(key);
    while (std::fgets(line, sizeof(line), file) != nullptr) {
        if (std::strncmp(line, key, keyLength) != 0) {
            continue;
        }
        unsigned long long kb = 0;
        if (std::sscanf(line + keyLength, " %llu kB", &kb) == 1) {
            value = static_cast<std::uint64_t>(kb) * 1024ULL;
        }
        break;
    }
    std::fclose(file);
    return value;
}
#endif

} // namespace

HostCommit queryHostCommit() noexcept {
    HostCommit out{};
#if defined(_WIN32)
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (GlobalMemoryStatusEx(&status) != 0) {
        out.availableBytes = status.ullAvailPageFile;
        out.limitBytes = status.ullTotalPageFile;
        out.known = true;
    }
#else
    // The kernel lists CommitLimit and Committed_As; newer ones also CommitAvailable.
    const auto limit = meminfoKb("CommitLimit:");
    const auto available = meminfoKb("CommitAvailable:");
    const auto committed = meminfoKb("Committed_AS:");
    if (limit.has_value() && (available.has_value() || committed.has_value())) {
        const std::uint64_t used = committed.value_or(0);
        out.availableBytes = available.has_value() ? *available : (*limit > used ? *limit - used : 0ULL);
        out.limitBytes = *limit;
        out.known = true;
    }
#endif
    return out;
}

HostBudgetVerdict evaluateHostBudget(const HostCommit& commit, const HostBudgetPolicy& policy) noexcept {
    if (!commit.known) {
        return HostBudgetVerdict::Ok;
    }
    if (hostCommitUnderFloor(commit, policy)) {
        return HostBudgetVerdict::Refuse;
    }
    if (commit.availableBytes < policy.budgetBytes) {
        return policy.refuseOverBudget ? HostBudgetVerdict::Refuse : HostBudgetVerdict::Warn;
    }
    return HostBudgetVerdict::Ok;
}

bool hostCommitUnderFloor(const HostCommit& commit, const HostBudgetPolicy& policy) noexcept {
    return commit.known && commit.availableBytes < policy.floorBytes;
}

const HostBudgetPolicy& hostBudgetPolicy() noexcept {
    static const HostBudgetPolicy cached = []() noexcept {
        HostBudgetPolicy policy{};
        try {
            // The budget is resolved by the machine profile (HARMONIA_HOST_BUDGET_MIB, else
            // the default; the `shared` profile keeps the warning on).
            policy.budgetBytes = machineProfile().hostBudgetBytes;
            policy.floorBytes =
                envMiB("HARMONIA_HOST_COMMIT_FLOOR_MIB", kDefaultHostCommitFloorMiB) * env_bounds::kBytesPerMiB;
            policy.refuseOverBudget = getEnvString("HARMONIA_FAIL_OVER_HOST_BUDGET") == std::optional<std::string>{"1"};
        } catch (...) {
            // The environment could not be read (an allocation failed): the defaults.
            policy = HostBudgetPolicy{};
        }
        return policy;
    }();
    return cached;
}

int logHostMemoryExhausted() noexcept {
    const HostCommit commit = queryHostCommit();
    const HostBudgetPolicy& policy = hostBudgetPolicy();
    char line[512];
    std::snprintf(line,
                  sizeof(line),
                  "host memory exhausted (std::bad_alloc): host commit available %.0f MiB of %.0f MiB, budget of a "
                  "scene load %.0f MiB, floor %.0f MiB - free commit on the machine or set "
                  "HARMONIA_FAIL_OVER_HOST_BUDGET=1 so the load is refused before it can throw",
                  static_cast<double>(commit.availableBytes) / env_bounds::kBytesPerMiBF,
                  static_cast<double>(commit.limitBytes) / env_bounds::kBytesPerMiBF,
                  static_cast<double>(policy.budgetBytes) / env_bounds::kBytesPerMiBF,
                  static_cast<double>(policy.floorBytes) / env_bounds::kBytesPerMiBF);
    try {
        Logger::error("{}", std::string_view{line});
    } catch (...) {
        // The logger allocates; after a failed allocation it may not be able to.
        std::fputs("[HARMONIA][ERROR] ", stderr);
        std::fputs(line, stderr);
        std::fputc('\n', stderr);
        std::fflush(stderr);
    }
    return kHostMemoryExhaustedExitCode;
}

} // namespace harmonia::core
