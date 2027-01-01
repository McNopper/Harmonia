#ifndef HARMONIA_CORE_MEMORYBUDGET_HPP
#define HARMONIA_CORE_MEMORYBUDGET_HPP

#include <volk/volk.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "harmonia/DeviceContext.hpp"
#include "harmonia/core/EnvBounds.hpp"

namespace harmonia::core {

/// One device-local memory heap as `VK_EXT_memory_budget` reports it: everything on
/// the heap, this process and the other processes on the machine.
struct HeapBudget {
    std::uint32_t heap = 0;
    std::uint64_t usageBytes = 0;
    std::uint64_t budgetBytes = 0;
};

/// The device-local heaps of the device that have an OS budget.
struct DeviceHeapBudgets {
    std::array<HeapBudget, VK_MAX_MEMORY_HEAPS> heaps{};
    std::uint32_t count = 0; ///< the filled entries of heaps
    bool known = false;      ///< false without VK_EXT_memory_budget

    /// The heap with the largest budget: the heap the guard judges. Nullptr when unknown.
    [[nodiscard]] const HeapBudget* largest() const noexcept {
        const HeapBudget* best = nullptr;
        for (std::uint32_t i = 0; i < count; ++i) {
            if (best == nullptr || heaps[i].budgetBytes > best->budgetBytes) {
                best = &heaps[i];
            }
        }
        return best;
    }
};

[[nodiscard]] DeviceHeapBudgets queryDeviceHeapBudgets(const DeviceContext& ctx) noexcept;

/// The bytes this process has allocated on @p heap: the VMA blocks of the heap. The
/// share of the heap's usage that is not this is another process's.
[[nodiscard]] std::uint64_t ownHeapBytes(const DeviceContext& ctx, std::uint32_t heap) noexcept;

struct HeapSplit {
    std::uint64_t ownBytes = 0;     ///< this process (its VMA blocks)
    std::uint64_t foreignBytes = 0; ///< the other processes on the machine

    [[nodiscard]] constexpr bool operator==(const HeapSplit&) const noexcept = default;
};

/// Pure: own is the smaller of the two (a heap cannot hold more of this process than it
/// holds in total, however the two are sampled); foreign is the rest of the usage.
[[nodiscard]] constexpr HeapSplit splitHeapUsage(std::uint64_t usageBytes, std::uint64_t ownBytes) noexcept {
    const std::uint64_t own = ownBytes < usageBytes ? ownBytes : usageBytes;
    return {.ownBytes = own, .foreignBytes = usageBytes - own};
}

/// HARMONIA_FOREIGN_PRESSURE_WARN_MIB when it is not set (0 switches the warning off).
inline constexpr std::uint64_t kDefaultForeignPressureWarnMiB = 1536ULL;

/// Where the device-memory budget guard runs (`HARMONIA_BUDGET_GUARD_SCOPE`).
enum class BudgetGuardScope : std::uint8_t {
    Off,     ///< never
    Capture, ///< before and between the frames of an offscreen capture (the default, as before)
    Always,  ///< captures, the scene load and every 30 frames of the interactive window
};

/// Pure parser of the scope: `off`, `capture`, `always`. Unset or empty input is the
/// default `capture`, silently; anything else is reported through valid == false.
[[nodiscard]] inline env_bounds::Parsed<BudgetGuardScope>
parseBudgetGuardScope(const std::optional<std::string>& raw) noexcept {
    if (!raw.has_value() || raw->empty()) {
        return {.value = BudgetGuardScope::Capture, .valid = false};
    }
    if (*raw == "off") {
        return {.value = BudgetGuardScope::Off, .valid = true};
    }
    if (*raw == "capture") {
        return {.value = BudgetGuardScope::Capture, .valid = true};
    }
    if (*raw == "always") {
        return {.value = BudgetGuardScope::Always, .valid = true};
    }
    return {.value = BudgetGuardScope::Capture, .valid = false};
}

/// The token of a scope: `off`, `capture`, `always`.
[[nodiscard]] constexpr std::string_view budgetGuardScopeName(BudgetGuardScope scope) noexcept {
    switch (scope) {
    case BudgetGuardScope::Off:
        return "off";
    case BudgetGuardScope::Capture:
        return "capture";
    case BudgetGuardScope::Always:
        return "always";
    }
    return "capture";
}

/// The scope as HARMONIA_BUDGET_GUARD_SCOPE configures it, else the scope of the machine
/// profile (`shared`: always), else `capture`; read once per process by `machineProfile()`.
[[nodiscard]] BudgetGuardScope budgetGuardScope() noexcept;

/// The guard's thresholds: HARMONIA_FAIL_OVER_BUDGET=1 refuses over the OS budget,
/// HARMONIA_MAX_DEVICE_MEMORY_MIB=<MiB> refuses over the cap (0 = no cap). Without
/// either the guard is disarmed and the budget is reported only. Read once per process.
struct BudgetGuardPolicy {
    bool refuseOverOsBudget = false;
    std::uint64_t capBytes = 0;
};

[[nodiscard]] const BudgetGuardPolicy& budgetGuardPolicy() noexcept;

enum class BudgetVerdict : std::uint8_t {
    Ok,     ///< within the advisory thresholds, or nothing to compare against
    Warn,   ///< above 80 percent of the OS budget or under 1.5 GiB of headroom (the advisory)
    Refuse, ///< the guard is armed and the usage is over the OS budget or over the cap
};

/// Pure decision over one heap. The advisory thresholds are the capture advisory's
/// (ratio above 0.80, or headroom under 1.5 GiB); a budget of 0 is Ok.
[[nodiscard]] BudgetVerdict evaluateBudget(std::uint64_t usageBytes,
                                           std::uint64_t budgetBytes,
                                           std::uint64_t capBytes,
                                           bool refuseOverOsBudget) noexcept;

/// The result of judging the device's largest device-local heap.
struct BudgetCheck {
    BudgetVerdict verdict = BudgetVerdict::Ok;
    HeapBudget heap{};
    HeapSplit split{};
    bool known = false;
};

/// Query the heaps and judge the largest one under @p policy. Unknown without the extension.
[[nodiscard]] BudgetCheck checkDeviceBudget(const DeviceContext& ctx, const BudgetGuardPolicy& policy) noexcept;

/// The pressure other processes put on a heap, in levels: 0 none (at least @p warnBytes of
/// the budget remain), 1 pressure (less than @p warnBytes remain), 2 critical (less than a
/// quarter of it), 3 exhausted (the usage is at or over the budget). A warnBytes of 0 or a
/// budget of 0 disables the classification.
[[nodiscard]] constexpr std::uint32_t
foreignPressureLevel(std::uint64_t budgetBytes, std::uint64_t usageBytes, std::uint64_t warnBytes) noexcept {
    if (warnBytes == 0U || budgetBytes == 0U) {
        return 0U;
    }
    if (usageBytes >= budgetBytes) {
        return 3U;
    }
    const std::uint64_t headroom = budgetBytes - usageBytes;
    if (headroom < warnBytes / 4U) {
        return 2U;
    }
    return headroom < warnBytes ? 1U : 0U;
}

/// HARMONIA_FOREIGN_PRESSURE_WARN_MIB in bytes (default kDefaultForeignPressureWarnMiB MiB,
/// 0 = off), read once per process by `machineProfile()`.
[[nodiscard]] std::uint64_t foreignPressureWarnBytes() noexcept;

/// Reports each foreign-pressure level once per process.
class ForeignPressureTracker {
  public:
    /// True when @p level is a pressure level (1 and above) that was not reported yet.
    bool observe(std::uint32_t level) noexcept {
        if (level == 0U || level > 31U) {
            return false;
        }
        const std::uint32_t bit = 1U << level;
        if ((m_reported & bit) != 0U) {
            return false;
        }
        m_reported |= bit;
        return true;
    }

  private:
    std::uint32_t m_reported = 0U;
};

/// One device-local heap under foreign pressure, for the warning.
struct HeapPressure {
    HeapBudget heap{};
    HeapSplit split{};
    std::uint32_t level = 0;
};

/// The device-local heap under the highest foreign pressure, or nullopt when no heap is
/// (HARMONIA_FOREIGN_PRESSURE_WARN_MIB, default 1536 MiB).
[[nodiscard]] std::optional<HeapPressure> queryForeignPressure(const DeviceContext& ctx) noexcept;

/// The `memory pressure:` warning of one heap: the own/foreign split and what remains.
void logForeignPressure(const HeapPressure& pressure, std::string_view when);

/// The refusal of the guard: the numbers of @p check and of the policy, one ERROR line
/// with the `Memory budget guard tripped` prefix.
void logBudgetRefusal(std::string_view phase, const BudgetCheck& check, const BudgetGuardPolicy& policy);

/// The capture advisory: one WARNING line per heap above its thresholds, with the
/// own/foreign split, and the detail line that names the knobs.
void logBudgetAdvisory(const DeviceContext& ctx, const DeviceHeapBudgets& heaps);

} // namespace harmonia::core

#endif // HARMONIA_CORE_MEMORYBUDGET_HPP
