#include "harmonia/vulkan_init/DeviceFault.hpp"

#include <volk/volk.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <vector>

#include "harmonia/core/Logger.hpp"

namespace harmonia::vulkan_init {

namespace {

/// Defensive allocation ceiling for the vendor binary blob: a sane driver reports
/// at most a few MiB; anything past 1 GiB is garbage and must not be allocated.
constexpr VkDeviceSize kMaxVendorBinarySize = 1ULL << 30;
/// VK_KHR_device_fault returns whole fault reports into a fixed-capacity array
/// (pFaultCounts is in/out: capacity in, retrieved out). VkPhysicalDeviceFaultPropertiesKHR
/// bounds the pending reports (maxDeviceFaultCount is 1 on the reference driver);
/// an implementation with more reports than this capacity answers VK_INCOMPLETE,
/// which the retrieval path logs. Eight reports cost about 5 KiB of stack.
constexpr std::uint32_t kMaxFaultReports = 8U;

[[nodiscard]] const char* faultAddressTypeLabel(VkDeviceFaultAddressTypeKHR type) noexcept {
    switch (type) {
    case VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_KHR:
        return "read-invalid";
    case VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_KHR:
        return "write-invalid";
    case VK_DEVICE_FAULT_ADDRESS_TYPE_EXECUTE_INVALID_KHR:
        return "execute-invalid";
    case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_UNKNOWN_KHR:
        return "instruction-pointer-unknown";
    case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_INVALID_KHR:
        return "instruction-pointer-invalid";
    case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_KHR:
        return "instruction-pointer-fault";
    case VK_DEVICE_FAULT_ADDRESS_TYPE_NONE_KHR:
        return "none";
    default:
        return "unknown";
    }
}

/// A report's flags decoded for the log — which optional fields of
/// VkDeviceFaultInfoKHR are valid (MEMORY_ADDRESS gates faultAddressInfo,
/// INSTRUCTION_ADDRESS gates instructionAddressInfo, VENDOR gates vendorInfo).
[[nodiscard]] std::string faultFlagsLabel(VkDeviceFaultFlagsKHR flags) noexcept {
    std::string label;
    const auto append = [&label](const char* name) {
        if (!label.empty()) {
            label += "|";
        }
        label += name;
    };
    if ((flags & VK_DEVICE_FAULT_FLAG_DEVICE_LOST_KHR) != 0) {
        append("device-lost");
    }
    if ((flags & VK_DEVICE_FAULT_FLAG_MEMORY_ADDRESS_KHR) != 0) {
        append("memory-address");
    }
    if ((flags & VK_DEVICE_FAULT_FLAG_INSTRUCTION_ADDRESS_KHR) != 0) {
        append("instruction-address");
    }
    if ((flags & VK_DEVICE_FAULT_FLAG_VENDOR_KHR) != 0) {
        append("vendor");
    }
    if ((flags & VK_DEVICE_FAULT_FLAG_WATCHDOG_TIMEOUT_KHR) != 0) {
        append("watchdog-timeout");
    }
    if ((flags & VK_DEVICE_FAULT_FLAG_OVERFLOW_KHR) != 0) {
        append("overflow");
    }
    return label.empty() ? std::string{"none"} : label;
}

[[nodiscard]] std::string nullTerminated(const char (&field)[VK_MAX_DESCRIPTION_SIZE]) noexcept {
    const char* end = field;
    while (end < field + VK_MAX_DESCRIPTION_SIZE && *end != '\0') {
        ++end;
    }
    return std::string{field, end};
}

/// Dump the raw vendor binary fault blob for vendor-tool analysis. Errors are
/// logged, never thrown — the surrounding device-lost handling must not be masked.
void dumpVendorBinary(const void* data, VkDeviceSize size) noexcept {
    if (data == nullptr || size == 0) {
        return;
    }
    const auto timestamp = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count());
    std::error_code ec;
    const std::filesystem::path directory = std::filesystem::current_path(ec);
    if (ec) {
        core::Logger::error("DeviceFault: cannot resolve a dump directory ({}) — vendor binary blob not written",
                            ec.message());
        return;
    }
    const std::filesystem::path path = directory / deviceFaultFileName(timestamp);

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        core::Logger::error("DeviceFault: failed to open '{}' for the vendor binary fault blob", path.string());
        return;
    }
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    out.close();
    if (!out) {
        core::Logger::error("DeviceFault: short write on '{}' — vendor binary blob may be incomplete", path.string());
        return;
    }
    core::Logger::error("DeviceFault: raw vendor binary fault blob ({} bytes) dumped to '{}' for vendor tool analysis",
                        static_cast<std::uint64_t>(size),
                        path.string());
}

/// Retrieve and dump the vendor binary fault blob via `vkGetDeviceFaultDebugInfoKHR`
/// (the KHR API moved the blob out of the fault reports): size query with
/// pVendorBinaryData == nullptr, then the real call. Errors are logged, never
/// thrown — the surrounding device-lost handling must not be masked.
void dumpVendorBinaryBlob(VkDevice device) noexcept {
    if (vkGetDeviceFaultDebugInfoKHR == nullptr) {
        return;
    }
    VkDeviceFaultDebugInfoKHR debug{};
    debug.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_DEBUG_INFO_KHR;
    // Size query: an implementation with a blob answers VK_INCOMPLETE or
    // VK_ERROR_NOT_ENOUGH_SPACE_KHR and fills vendorBinarySize; VK_SUCCESS with
    // size 0 means no blob accompanies this fault.
    VkResult result = vkGetDeviceFaultDebugInfoKHR(device, &debug);
    if (result != VK_SUCCESS && result != VK_INCOMPLETE && result != VK_ERROR_NOT_ENOUGH_SPACE_KHR) {
        core::Logger::error("DeviceFault: vendor binary size query failed (VkResult {})", static_cast<int>(result));
        return;
    }
    if (debug.vendorBinarySize == 0) {
        return;
    }
    if (debug.vendorBinarySize > kMaxVendorBinarySize) {
        core::Logger::warn("DeviceFault: implausible vendorBinarySize {} — skipping the binary dump",
                           debug.vendorBinarySize);
        return;
    }
    std::vector<std::uint8_t> vendorBinary(debug.vendorBinarySize);
    debug.pVendorBinaryData = vendorBinary.data();
    result = vkGetDeviceFaultDebugInfoKHR(device, &debug);
    if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
        core::Logger::error("DeviceFault: vendor binary retrieval failed (VkResult {})", static_cast<int>(result));
        return;
    }
    dumpVendorBinary(vendorBinary.data(), debug.vendorBinarySize);
}

} // namespace

std::string deviceFaultFileName(std::uint64_t epochMillis) noexcept {
    return std::format("device_fault_{}.bin", epochMillis);
}

void reportDeviceFault(const DeviceContext& ctx) noexcept {
    // Diagnosability only: without the enabled extension (or a loaded entry point)
    // there is nothing to retrieve — the caller's device-lost error path continues.
    if (!ctx.deviceFaultSupported || ctx.device == VK_NULL_HANDLE || vkGetDeviceFaultReportsKHR == nullptr) {
        return;
    }

    // VK_KHR_device_fault retrieves whole fault reports (description, flags, one
    // fault and one instruction address, one vendor entry each) instead of the EXT
    // extension's caller-sized arrays. pFaultCounts is in/out: capacity in,
    // retrieved out. The device is in an undefined state, so the retrieval stays
    // bounded and must never make the situation worse.
    std::array<VkDeviceFaultInfoKHR, kMaxFaultReports> reports{};
    for (VkDeviceFaultInfoKHR& report : reports) {
        report.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_KHR;
    }
    std::uint32_t reportCount = kMaxFaultReports;
    // Timeout 0: never block in the device-lost path; VK_TIMEOUT means no report.
    const VkResult result = vkGetDeviceFaultReportsKHR(ctx.device, 0, &reportCount, reports.data());
    if (result == VK_TIMEOUT || (result == VK_SUCCESS && reportCount == 0)) {
        core::Logger::error("DeviceFault: no fault report available — device lost without a fault record");
        return;
    }
    if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
        core::Logger::error("DeviceFault: fault report retrieval failed (VkResult {})", static_cast<int>(result));
        return;
    }
    if (result == VK_INCOMPLETE) {
        core::Logger::warn("DeviceFault: more fault reports pending than the {} retrieved", reportCount);
    }
    reportCount = std::min(reportCount, kMaxFaultReports);

    for (std::uint32_t i = 0; i < reportCount; ++i) {
        const VkDeviceFaultInfoKHR& report = reports[i];
        core::Logger::error("DeviceFault: device-lost fault {}/{} (group {}, flags {}): '{}'",
                            i + 1,
                            reportCount,
                            static_cast<std::uint64_t>(report.groupId),
                            faultFlagsLabel(report.flags),
                            nullTerminated(report.description));
        if ((report.flags & VK_DEVICE_FAULT_FLAG_MEMORY_ADDRESS_KHR) != 0) {
            core::Logger::error("DeviceFault: fault address {} 0x{:016X} (precision {:#x})",
                                faultAddressTypeLabel(report.faultAddressInfo.addressType),
                                static_cast<std::uint64_t>(report.faultAddressInfo.reportedAddress),
                                static_cast<std::uint64_t>(report.faultAddressInfo.addressPrecision));
        }
        if ((report.flags & VK_DEVICE_FAULT_FLAG_INSTRUCTION_ADDRESS_KHR) != 0) {
            core::Logger::error("DeviceFault: instruction address {} 0x{:016X} (precision {:#x})",
                                faultAddressTypeLabel(report.instructionAddressInfo.addressType),
                                static_cast<std::uint64_t>(report.instructionAddressInfo.reportedAddress),
                                static_cast<std::uint64_t>(report.instructionAddressInfo.addressPrecision));
        }
        if ((report.flags & VK_DEVICE_FAULT_FLAG_VENDOR_KHR) != 0) {
            core::Logger::error("DeviceFault: vendor fault code 0x{:016X} data 0x{:016X}: '{}'",
                                static_cast<std::uint64_t>(report.vendorInfo.vendorFaultCode),
                                static_cast<std::uint64_t>(report.vendorInfo.vendorFaultData),
                                nullTerminated(report.vendorInfo.description));
        }
    }

    // VK16: with VK_EXT_device_address_binding_report enabled at device creation, the
    // implementation's address binding records accompany the fault — the reported fault
    // addresses can be correlated with the bind/unbind events logged by the dedicated
    // debug messenger (named resources make the correlation actionable).
    if (ctx.addressBindingReportSupported) {
        core::Logger::error("DeviceFault: address binding records accompany the fault — correlate the fault "
                            "addresses above with the binding-event log (VK_EXT_device_address_binding_report "
                            "was enabled at device creation)");
    }

    dumpVendorBinaryBlob(ctx.device);
}

} // namespace harmonia::vulkan_init
