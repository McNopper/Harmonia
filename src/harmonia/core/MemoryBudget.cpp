#include "harmonia/core/MemoryBudget.hpp"

#include <string>

#include "harmonia/core/Env.hpp"
#include "harmonia/core/Logger.hpp"

namespace harmonia::core {

namespace {

/// The advisory thresholds of the capture: above 80 percent of the budget, or less
/// than 1.5 GiB of it left.
constexpr std::uint64_t kAdvisoryHeadroomBytes = 3ULL * 1024ULL * 1024ULL * 1024ULL / 2ULL;
constexpr std::uint64_t kDefaultForeignPressureWarnMiB = 1536ULL;

[[nodiscard]] std::string capSuffix(std::uint64_t capBytes) {
    return capBytes > 0U
               ? std::string(" (configured cap ") + std::to_string(capBytes / env_bounds::kBytesPerMiB) + " MiB)"
               : std::string{};
}

} // namespace

DeviceHeapBudgets queryDeviceHeapBudgets(const DeviceContext& ctx) noexcept {
    DeviceHeapBudgets out{};
    if (!ctx.memoryBudgetSupported || ctx.physicalDevice == VK_NULL_HANDLE) {
        return out;
    }
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budgetProps{};
    budgetProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
    VkPhysicalDeviceMemoryProperties2 memProps2{};
    memProps2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
    memProps2.pNext = &budgetProps;
    vkGetPhysicalDeviceMemoryProperties2(ctx.physicalDevice, &memProps2);
    for (std::uint32_t heap = 0; heap < memProps2.memoryProperties.memoryHeapCount; ++heap) {
        const VkMemoryHeap& hp = memProps2.memoryProperties.memoryHeaps[heap];
        if ((hp.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0U && budgetProps.heapBudget[heap] > 0U &&
            out.count < out.heaps.size()) {
            out.heaps[out.count++] = HeapBudget{
                .heap = heap, .usageBytes = budgetProps.heapUsage[heap], .budgetBytes = budgetProps.heapBudget[heap]};
            out.known = true;
        }
    }
    return out;
}

BudgetGuardScope budgetGuardScope() noexcept {
    static const BudgetGuardScope cached = []() noexcept {
        try {
            const auto raw = getEnvString("HARMONIA_BUDGET_GUARD_SCOPE");
            const env_bounds::Parsed<BudgetGuardScope> parsed = parseBudgetGuardScope(raw);
            if (raw.has_value() && !raw->empty() && !parsed.valid) {
                Logger::warn("HARMONIA_BUDGET_GUARD_SCOPE: '{}' is not one of off, capture, always - keeping the "
                             "default of capture",
                             *raw);
            }
            return parsed.value;
        } catch (...) {
            return BudgetGuardScope::Capture; // the environment could not be read: the default
        }
    }();
    return cached;
}

const BudgetGuardPolicy& budgetGuardPolicy() noexcept {
    static const BudgetGuardPolicy cached = []() noexcept {
        BudgetGuardPolicy policy{};
        try {
            policy.refuseOverOsBudget = getEnvString("HARMONIA_FAIL_OVER_BUDGET") == std::optional<std::string>{"1"};
            // A cap of 0 (unset, or not a whole number) is no cap.
            policy.capBytes = envMiB("HARMONIA_MAX_DEVICE_MEMORY_MIB", 0U) * env_bounds::kBytesPerMiB;
        } catch (...) {
            policy = BudgetGuardPolicy{}; // the environment could not be read: the defaults
        }
        return policy;
    }();
    return cached;
}

BudgetVerdict evaluateBudget(std::uint64_t usageBytes,
                             std::uint64_t budgetBytes,
                             std::uint64_t capBytes,
                             bool refuseOverOsBudget) noexcept {
    const bool overOsBudget = refuseOverOsBudget && budgetBytes > 0U && usageBytes > budgetBytes;
    const bool overCap = capBytes > 0U && usageBytes > capBytes;
    if (overOsBudget || overCap) {
        return BudgetVerdict::Refuse;
    }
    if (budgetBytes > 0U) {
        const std::uint64_t headroom = usageBytes >= budgetBytes ? 0U : budgetBytes - usageBytes;
        if (usageBytes * 5U > budgetBytes * 4U || headroom < kAdvisoryHeadroomBytes) {
            return BudgetVerdict::Warn;
        }
    }
    return BudgetVerdict::Ok;
}

BudgetCheck checkDeviceBudget(const DeviceContext& ctx, const BudgetGuardPolicy& policy) noexcept {
    BudgetCheck check{};
    const DeviceHeapBudgets heaps = queryDeviceHeapBudgets(ctx);
    const HeapBudget* largest = heaps.largest();
    if (largest == nullptr) {
        return check;
    }
    check.known = true;
    check.heap = *largest;
    check.split = splitHeapUsage(largest->usageBytes, ownHeapBytes(ctx, largest->heap));
    check.verdict =
        evaluateBudget(largest->usageBytes, largest->budgetBytes, policy.capBytes, policy.refuseOverOsBudget);
    return check;
}

std::uint64_t ownHeapBytes(const DeviceContext& ctx, std::uint32_t heap) noexcept {
    if (ctx.allocator == VK_NULL_HANDLE || heap >= VK_MAX_MEMORY_HEAPS) {
        return 0U;
    }
    VmaTotalStatistics stats{};
    vmaCalculateStatistics(ctx.allocator, &stats);
    return stats.memoryHeap[heap].statistics.blockBytes;
}

std::uint64_t foreignPressureWarnBytes() noexcept {
    static const std::uint64_t cached = []() noexcept {
        try {
            return envMiB("HARMONIA_FOREIGN_PRESSURE_WARN_MIB", kDefaultForeignPressureWarnMiB) *
                   env_bounds::kBytesPerMiB;
        } catch (...) {
            return kDefaultForeignPressureWarnMiB * env_bounds::kBytesPerMiB; // the environment could not be read
        }
    }();
    return cached;
}

std::optional<HeapPressure> queryForeignPressure(const DeviceContext& ctx) noexcept {
    const std::uint64_t warnBytes = foreignPressureWarnBytes();
    if (warnBytes == 0U) {
        return std::nullopt;
    }
    std::optional<HeapPressure> worst;
    const DeviceHeapBudgets heaps = queryDeviceHeapBudgets(ctx);
    for (std::uint32_t i = 0; i < heaps.count; ++i) {
        const HeapBudget& heap = heaps.heaps[i];
        const std::uint32_t level = foreignPressureLevel(heap.budgetBytes, heap.usageBytes, warnBytes);
        if (level == 0U || (worst.has_value() && level <= worst->level)) {
            continue;
        }
        worst = HeapPressure{
            .heap = heap, .split = splitHeapUsage(heap.usageBytes, ownHeapBytes(ctx, heap.heap)), .level = level};
    }
    return worst;
}

void logForeignPressure(const HeapPressure& pressure, std::string_view when) {
    const HeapBudget& heap = pressure.heap;
    const double usage = static_cast<double>(heap.usageBytes);
    const double budget = static_cast<double>(heap.budgetBytes);
    const char* levelName = pressure.level == 1U ? "pressure" : pressure.level == 2U ? "critical" : "exhausted";
    Logger::warn("memory pressure: device-local heap {} {} - own {:.0f} MiB, foreign {:.0f} MiB (other processes), "
                 "{:.0f} MiB of the {:.0f} MiB OS budget remain; level {} ({})",
                 heap.heap,
                 when,
                 static_cast<double>(pressure.split.ownBytes) / env_bounds::kBytesPerMiBF,
                 static_cast<double>(pressure.split.foreignBytes) / env_bounds::kBytesPerMiBF,
                 usage >= budget ? 0.0 : (budget - usage) / env_bounds::kBytesPerMiBF,
                 budget / env_bounds::kBytesPerMiBF,
                 pressure.level,
                 levelName);
}

void logBudgetRefusal(std::string_view phase, const BudgetCheck& check, const BudgetGuardPolicy& policy) {
    Logger::error("Memory budget guard tripped {}: device-local heap {} usage {:.2f} MiB (own {:.2f} MiB, foreign "
                  "{:.2f} MiB), OS budget {:.2f} MiB{} - refusing further GPU submissions (no swap, no crash, no "
                  "partial image). Reduce settings or close other GPU processes.",
                  phase,
                  check.heap.heap,
                  static_cast<double>(check.heap.usageBytes) / env_bounds::kBytesPerMiBF,
                  static_cast<double>(check.split.ownBytes) / env_bounds::kBytesPerMiBF,
                  static_cast<double>(check.split.foreignBytes) / env_bounds::kBytesPerMiBF,
                  static_cast<double>(check.heap.budgetBytes) / env_bounds::kBytesPerMiBF,
                  capSuffix(policy.capBytes));
}

void logBudgetAdvisory(const DeviceContext& ctx, const DeviceHeapBudgets& heaps) {
    for (std::uint32_t i = 0; i < heaps.count; ++i) {
        const HeapBudget& heap = heaps.heaps[i];
        if (evaluateBudget(heap.usageBytes, heap.budgetBytes, 0U, false) != BudgetVerdict::Warn) {
            continue;
        }
        const HeapSplit split = splitHeapUsage(heap.usageBytes, ownHeapBytes(ctx, heap.heap));
        const double usage = static_cast<double>(heap.usageBytes);
        const double budget = static_cast<double>(heap.budgetBytes);
        const double headroom = usage >= budget ? 0.0 : budget - usage;
        Logger::warn("GPU memory heap {} at {:.0f}% of budget ({} / {} MiB: own {} MiB, foreign {} MiB) before capture "
                     "- expect paging; interactive use may degrade",
                     heap.heap,
                     usage * 100.0 / budget,
                     usage / env_bounds::kBytesPerMiBF,
                     budget / env_bounds::kBytesPerMiBF,
                     static_cast<double>(split.ownBytes) / env_bounds::kBytesPerMiBF,
                     static_cast<double>(split.foreignBytes) / env_bounds::kBytesPerMiBF);
        Logger::info(
            "Memory budget advisory detail: usage {:.2f} MiB of OS budget {:.2f} MiB (free headroom {:.2f} MiB). "
            "Reduce resolution/geometry/settings or close other GPU apps to avoid swap paging, or set "
            "HARMONIA_FAIL_OVER_BUDGET=1 to refuse cleanly instead of rendering over budget.",
            usage / env_bounds::kBytesPerMiBF,
            budget / env_bounds::kBytesPerMiBF,
            headroom / env_bounds::kBytesPerMiBF);
    }
}

} // namespace harmonia::core
