#ifndef HARMONIA_CORE_HOSTMEMORYBUDGET_HPP
#define HARMONIA_CORE_HOSTMEMORYBUDGET_HPP

#include <cstdint>

namespace harmonia::core {

/// HARMONIA_HOST_BUDGET_MIB when it is not set: the measured Playground ceiling, rounded up.
inline constexpr std::uint64_t kDefaultHostBudgetMiB = 12288ULL;
/// HARMONIA_HOST_COMMIT_FLOOR_MIB when it is not set.
inline constexpr std::uint64_t kDefaultHostCommitFloorMiB = 2048ULL;

/// The host (system) memory commit of the machine, as the OS reports it.
struct HostCommit {
    std::uint64_t availableBytes = 0; ///< commit the system can still satisfy
    std::uint64_t limitBytes = 0;     ///< the system's commit limit
    bool known = false;               ///< false where the OS reports no commit charge
};

/// Windows: `GlobalMemoryStatusEx` (`ullAvailPageFile`, `ullTotalPageFile`). Linux:
/// `/proc/meminfo` (`CommitAvailable`, or `CommitLimit` minus `Committed_AS` where the
/// kernel does not list it). Both queries are cheap and allocate nothing.
[[nodiscard]] HostCommit queryHostCommit() noexcept;

/// The host-commit guard of a scene load.
///   - `budgetBytes` (HARMONIA_HOST_BUDGET_MIB, default 12288): the commit a large scene
///     load is expected to need (the measured Playground ceiling, rounded up). Before the
///     load, less available commit than this is reported, or refused when `refuseOverBudget`.
///   - `floorBytes` (HARMONIA_HOST_COMMIT_FLOOR_MIB, default 2048): the commit that must
///     remain available. Under the floor a load never starts and stops where it is: the
///     next large allocation would throw.
///   - `refuseOverBudget` (HARMONIA_FAIL_OVER_HOST_BUDGET=1, default off): refuse a load
///     that has less than the budget available instead of warning.
struct HostBudgetPolicy {
    std::uint64_t budgetBytes = kDefaultHostBudgetMiB * 1024ULL * 1024ULL;
    std::uint64_t floorBytes = kDefaultHostCommitFloorMiB * 1024ULL * 1024ULL;
    bool refuseOverBudget = false;
};

enum class HostBudgetVerdict {
    Ok,     ///< enough commit for the budget and above the floor
    Warn,   ///< under the budget (reported, the load continues), above the floor
    Refuse, ///< under the floor, or under the budget with HARMONIA_FAIL_OVER_HOST_BUDGET=1
};

/// Pure decision of the pre-load check. A commit charge the OS does not report is Ok:
/// there is nothing to compare against.
[[nodiscard]] HostBudgetVerdict evaluateHostBudget(const HostCommit& commit, const HostBudgetPolicy& policy) noexcept;

/// The floor check of the load itself: true when the commit under the floor must stop it.
[[nodiscard]] bool hostCommitUnderFloor(const HostCommit& commit, const HostBudgetPolicy& policy) noexcept;

/// The policy as the three variables configure it, read once per process.
[[nodiscard]] const HostBudgetPolicy& hostBudgetPolicy() noexcept;

/// The exit code of both renderers when the host ran out of memory (their `main`
/// catches `std::bad_alloc`); documented in their READMEs next to the other exit codes.
inline constexpr int kHostMemoryExhaustedExitCode = 3;

/// The one line of the `std::bad_alloc` handler: `[TAG][ERROR] host memory exhausted`
/// with the commit numbers the OS reports. Allocations can still fail inside a handler,
/// so the line is composed without allocating and falls back to the raw stderr line when
/// the logger cannot run. Returns kHostMemoryExhaustedExitCode.
int logHostMemoryExhausted() noexcept;

} // namespace harmonia::core

#endif // HARMONIA_CORE_HOSTMEMORYBUDGET_HPP
