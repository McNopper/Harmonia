#ifndef HARMONIA_CORE_FRAMETHROTTLE_HPP
#define HARMONIA_CORE_FRAMETHROTTLE_HPP

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include "harmonia/core/Env.hpp"
#include "harmonia/core/HostMemoryBudget.hpp"
#include "harmonia/core/HostThreads.hpp"
#include "harmonia/core/Logger.hpp"
#include "harmonia/core/MemoryBudget.hpp"

namespace harmonia::core {

/// The machine profiles `HARMONIA_GPU_THROTTLE_PROFILE` selects.
enum class GpuThrottleProfile : std::uint8_t {
    Off,       ///< `server`, `full` or unset: full speed
    Courteous, ///< `courteous` / `desktop`: low GPU priority and an 80 percent duty cycle for captures
    Shared,    ///< `shared`: a machine other people and agents work on (MachineProfile)
};

[[nodiscard]] constexpr std::string_view gpuThrottleProfileName(GpuThrottleProfile profile) noexcept {
    switch (profile) {
    case GpuThrottleProfile::Off:
        return "off";
    case GpuThrottleProfile::Courteous:
        return "courteous";
    case GpuThrottleProfile::Shared:
        return "shared";
    }
    return "off";
}

/// Parse the profile name: `server` and `full` are the full-speed default, `courteous` and
/// `desktop` the desktop-courteous profile, `shared` the shared-machine profile. Unset or
/// empty input is `Off`, silently; anything else is `Off` too and is reported through
/// valid == false.
[[nodiscard]] inline env_bounds::Parsed<GpuThrottleProfile>
parseGpuThrottleProfile(const std::optional<std::string>& raw) noexcept {
    if (!raw.has_value() || raw->empty()) {
        return {.value = GpuThrottleProfile::Off, .valid = false};
    }
    if (*raw == "server" || *raw == "full") {
        return {.value = GpuThrottleProfile::Off, .valid = true};
    }
    if (*raw == "courteous" || *raw == "desktop") {
        return {.value = GpuThrottleProfile::Courteous, .valid = true};
    }
    if (*raw == "shared") {
        return {.value = GpuThrottleProfile::Shared, .valid = true};
    }
    return {.value = GpuThrottleProfile::Off, .valid = false};
}

/// Parse a duty-cycle percent in [1, 100] from an env string. Values outside the range are
/// clamped (documented); non-numeric or non-finite values fall back to @p fallback.
[[nodiscard]] inline double parseThrottleDutyPercent(const std::optional<std::string>& raw, double fallback) noexcept {
    if (!raw.has_value() || raw->empty()) {
        return fallback;
    }
    char* end = nullptr;
    const double value = std::strtod(raw->c_str(), &end);
    if (end == raw->c_str() || *end != '\0' || !std::isfinite(value)) {
        return fallback;
    }
    return std::clamp(value, 1.0, 100.0);
}

/// Parse a positive millisecond duration from an env string, clamped to [minMs, maxAllowedMs].
[[nodiscard]] inline double
parseThrottleMs(const std::optional<std::string>& raw, double fallback, double minMs, double maxAllowedMs) noexcept {
    if (!raw.has_value() || raw->empty()) {
        return fallback;
    }
    char* end = nullptr;
    const double value = std::strtod(raw->c_str(), &end);
    if (end == raw->c_str() || *end != '\0' || !std::isfinite(value)) {
        return fallback;
    }
    return std::clamp(value, minMs, maxAllowedMs);
}

/// Idle sleep in milliseconds after a frame whose measured work (GPU completion) took
/// @p frameWorkMs milliseconds, to sustain @p dutyPercent busy percent within a per-frame
/// cap of @p maxSleepMs. Pure function: duty >= 100 or non-positive work/cap gives 0 sleep.
[[nodiscard]] inline double
computeDutyCycleSleepMs(double frameWorkMs, double dutyPercent, double maxSleepMs) noexcept {
    if (!std::isfinite(frameWorkMs) || frameWorkMs <= 0.0 || !std::isfinite(maxSleepMs) || maxSleepMs <= 0.0) {
        return 0.0;
    }
    const double duty = std::clamp(dutyPercent, 1.0, 100.0);
    if (duty >= 100.0) {
        return 0.0;
    }
    const double idleMs = frameWorkMs * (100.0 - duty) / duty;
    return std::clamp(idleMs, 0.0, maxSleepMs);
}

// ---------------------------------------------------------------------------
// The machine profile
// ---------------------------------------------------------------------------

/// The duty-cycle target a profile gives a capture: 80 percent under `courteous` and
/// `shared`; at full speed nothing sleeps (100).
[[nodiscard]] constexpr double profileCaptureDutyPercent(GpuThrottleProfile profile) noexcept {
    return profile == GpuThrottleProfile::Off ? 100.0 : 80.0;
}

/// Where one value of a resolved machine profile came from.
enum class ProfileSource : std::uint8_t {
    Default,  ///< the built-in default: no profile and no variable
    Profile,  ///< the selected machine profile
    Variable, ///< the explicit HARMONIA_* variable, which always wins over the profile
};

/// The fields of a machine profile that a variable or the profile can set, in the order of
/// the start-up line.
enum class ProfileField : std::uint8_t {
    LowGpuPriority,
    BackgroundCpuClass,
    DutyPercent,
    BudgetGuardScope,
    ForeignPressureWarn,
    CpuThreads,
    HostBudget,
    Count
};

inline constexpr std::size_t kProfileFieldCount = static_cast<std::size_t>(ProfileField::Count);

[[nodiscard]] constexpr std::size_t fieldIndex(ProfileField field) noexcept {
    return static_cast<std::size_t>(field);
}

/// The `HARMONIA_*` variable behind a field; empty for the one without a variable.
[[nodiscard]] constexpr std::string_view profileVariableName(ProfileField field) noexcept {
    switch (field) {
    case ProfileField::LowGpuPriority:
        return "HARMONIA_GPU_LOW_PRIORITY";
    case ProfileField::BackgroundCpuClass:
        return {};
    case ProfileField::DutyPercent:
        return "HARMONIA_THROTTLE_DUTY_PCT";
    case ProfileField::BudgetGuardScope:
        return "HARMONIA_BUDGET_GUARD_SCOPE";
    case ProfileField::ForeignPressureWarn:
        return "HARMONIA_FOREIGN_PRESSURE_WARN_MIB";
    case ProfileField::CpuThreads:
        return "HARMONIA_CPU_THREADS";
    case ProfileField::HostBudget:
        return "HARMONIA_HOST_BUDGET_MIB";
    case ProfileField::Count:
        return {};
    }
    return {};
}

/// True when @p raw is a variable that is set to something.
[[nodiscard]] constexpr bool variableIsSet(const std::optional<std::string>& raw) noexcept {
    return raw.has_value() && !raw->empty();
}

/// One resolved machine profile: everything a process does to leave the machine usable for
/// other people, processes and agents. None of it changes an image: priorities, process
/// classes and thread counts touch no pixel, the duty cycle sleeps only after a frame
/// completed, and the guards refuse or warn.
///
/// `HARMONIA_GPU_THROTTLE_PROFILE=shared` selects the shared-machine profile: the courteous
/// GPU priority (queue priority and WDDM class), the below-normal CPU class also in the
/// interactive window, the budget guard everywhere, the foreign-pressure warning, the
/// thread cap and the host-commit warning. Every explicit variable wins over the profile.
struct MachineProfile {
    GpuThrottleProfile profile = GpuThrottleProfile::Off;
    /// Low global queue priority and per-queue priority 0.0 for the whole process lifetime,
    /// and, on Windows, the below-normal WDDM process GPU class: for a capture always when
    /// this is set, for the interactive window under `shared`.
    bool lowGpuPriority = false;
    /// The below-normal CPU process class in the interactive window (a capture always has it).
    bool backgroundCpuClass = false;
    /// The duty-cycle target of a capture in percent (100: no sleep).
    double dutyPercent = 100.0;
    /// Where the device-memory budget guard runs.
    BudgetGuardScope budgetGuardScope = BudgetGuardScope::Capture;
    /// The device-local budget other processes must leave to this one; 0 switches the
    /// foreign-pressure warning off.
    std::uint64_t foreignPressureWarnBytes = kDefaultForeignPressureWarnMiB * env_bounds::kBytesPerMiB;
    /// The worker-thread cap of the process.
    unsigned cpuThreads = kMinHostThreads;
    /// The host commit a large scene load expects; below it the load warns.
    std::uint64_t hostBudgetBytes = kDefaultHostBudgetMiB * env_bounds::kBytesPerMiB;

    /// The source of every field, indexed by ProfileField.
    std::array<ProfileSource, kProfileFieldCount> source{};
    /// The fields whose variable was set but not valid: the profile's or the default value
    /// stays, and `machineProfile()` reports the variable once.
    std::array<bool, kProfileFieldCount> invalidVariable{};

    [[nodiscard]] constexpr ProfileSource sourceOf(ProfileField field) const noexcept {
        return source[fieldIndex(field)];
    }
};

/// What the resolver reads: the selected profile, the raw text of every variable and the
/// machine's logical CPU count. The resolver is pure, so the profile x variable matrix is
/// tested without an environment.
struct MachineProfileInputs {
    GpuThrottleProfile profile = GpuThrottleProfile::Off;
    std::optional<std::string> lowGpuPriority;         ///< HARMONIA_GPU_LOW_PRIORITY
    std::optional<std::string> dutyPercent;            ///< HARMONIA_THROTTLE_DUTY_PCT
    std::optional<std::string> budgetGuardScope;       ///< HARMONIA_BUDGET_GUARD_SCOPE
    std::optional<std::string> foreignPressureWarnMiB; ///< HARMONIA_FOREIGN_PRESSURE_WARN_MIB
    std::optional<std::string> cpuThreads;             ///< HARMONIA_CPU_THREADS
    std::optional<std::string> hostBudgetMiB;          ///< HARMONIA_HOST_BUDGET_MIB
    unsigned hardwareConcurrency = 0U;                 ///< std::thread::hardware_concurrency()
};

/// Resolve the machine profile. The profile sets the defaults, every valid variable wins,
/// and a variable that is set but not valid keeps what the profile or the default gave and
/// is recorded in `invalidVariable` (HARMONIA_THROTTLE_DUTY_PCT is documented as ignored
/// when it does not parse, so it is not recorded). Pure.
[[nodiscard]] inline MachineProfile resolveMachineProfile(const MachineProfileInputs& inputs) noexcept {
    using Source = ProfileSource;
    using Field = ProfileField;
    MachineProfile out{};
    out.profile = inputs.profile;
    const bool courteous = inputs.profile != GpuThrottleProfile::Off;
    const auto cameFrom = [&](Field field, Source value) { out.source[fieldIndex(field)] = value; };
    const auto invalid = [&](Field field, bool value) { out.invalidVariable[fieldIndex(field)] = value; };

    // The profile alone decides the CPU class of the window: `shared` lowers it.
    out.backgroundCpuClass = inputs.profile == GpuThrottleProfile::Shared;
    cameFrom(Field::BackgroundCpuClass, out.backgroundCpuClass ? Source::Profile : Source::Default);

    // HARMONIA_GPU_LOW_PRIORITY: 1 or 0; the profile's low priority otherwise.
    if (inputs.lowGpuPriority == std::optional<std::string>{"1"}) {
        out.lowGpuPriority = true;
        cameFrom(Field::LowGpuPriority, Source::Variable);
    } else if (inputs.lowGpuPriority == std::optional<std::string>{"0"}) {
        out.lowGpuPriority = false;
        cameFrom(Field::LowGpuPriority, Source::Variable);
    } else {
        out.lowGpuPriority = courteous;
        cameFrom(Field::LowGpuPriority, courteous ? Source::Profile : Source::Default);
        invalid(Field::LowGpuPriority, variableIsSet(inputs.lowGpuPriority));
    }

    // HARMONIA_THROTTLE_DUTY_PCT: a number in [1, 100] (clamped); ignored when it does not parse.
    const double duty = parseThrottleDutyPercent(inputs.dutyPercent, -1.0);
    if (duty >= 0.0) {
        out.dutyPercent = duty;
        cameFrom(Field::DutyPercent, Source::Variable);
    } else {
        out.dutyPercent = profileCaptureDutyPercent(inputs.profile);
        cameFrom(Field::DutyPercent, courteous ? Source::Profile : Source::Default);
    }

    // HARMONIA_BUDGET_GUARD_SCOPE: off, capture or always; `shared` gives always.
    const env_bounds::Parsed<BudgetGuardScope> scope = parseBudgetGuardScope(inputs.budgetGuardScope);
    if (scope.valid) {
        out.budgetGuardScope = scope.value;
        cameFrom(Field::BudgetGuardScope, Source::Variable);
    } else if (inputs.profile == GpuThrottleProfile::Shared) {
        out.budgetGuardScope = BudgetGuardScope::Always;
        cameFrom(Field::BudgetGuardScope, Source::Profile);
    } else {
        out.budgetGuardScope = BudgetGuardScope::Capture;
        cameFrom(Field::BudgetGuardScope, Source::Default);
    }
    invalid(Field::BudgetGuardScope, variableIsSet(inputs.budgetGuardScope) && !scope.valid);

    // HARMONIA_FOREIGN_PRESSURE_WARN_MIB: whole MiB, 0 switches the warning off.
    const env_bounds::Parsed<std::uint64_t> warn =
        env_bounds::parseMiB(inputs.foreignPressureWarnMiB, kDefaultForeignPressureWarnMiB);
    out.foreignPressureWarnBytes = warn.value * env_bounds::kBytesPerMiB;
    cameFrom(Field::ForeignPressureWarn, warn.valid ? Source::Variable : Source::Default);
    invalid(Field::ForeignPressureWarn, variableIsSet(inputs.foreignPressureWarnMiB) && !warn.valid);

    // HARMONIA_CPU_THREADS: the explicit cap, else the machine's default cap.
    const env_bounds::Parsed<unsigned> threads =
        parseHostThreads(inputs.cpuThreads, defaultHostThreads(inputs.hardwareConcurrency));
    out.cpuThreads = threads.value;
    cameFrom(Field::CpuThreads, threads.valid ? Source::Variable : Source::Default);
    invalid(Field::CpuThreads, variableIsSet(inputs.cpuThreads) && !threads.valid);

    // HARMONIA_HOST_BUDGET_MIB: the host-commit warning's budget.
    const env_bounds::Parsed<std::uint64_t> budget = env_bounds::parseMiB(inputs.hostBudgetMiB, kDefaultHostBudgetMiB);
    out.hostBudgetBytes = budget.value * env_bounds::kBytesPerMiB;
    cameFrom(Field::HostBudget, budget.valid ? Source::Variable : Source::Default);
    invalid(Field::HostBudget, variableIsSet(inputs.hostBudgetMiB) && !budget.valid);

    return out;
}

/// The one start-up line of a selected machine profile: its name and every value with its
/// source (`profile`, `default`, or the name of the variable that set it).
[[nodiscard]] inline std::string describeMachineProfile(const MachineProfile& resolved) {
    const auto entry = [&](ProfileField field, std::string_view value) -> std::string {
        std::string_view by = "default";
        switch (resolved.sourceOf(field)) {
        case ProfileSource::Profile:
            by = "profile";
            break;
        case ProfileSource::Variable:
            by = profileVariableName(field);
            break;
        case ProfileSource::Default:
            break;
        }
        return std::string{value} + " (" + std::string{by} + ")";
    };
    return std::format(
        "Machine profile '{}' (HARMONIA_GPU_THROTTLE_PROFILE): gpu_low_priority={}, "
        "cpu_background_class={}, capture_duty_pct={}, budget_guard_scope={}, "
        "foreign_pressure_warn_mib={}, cpu_threads={}, host_budget_mib={}",
        gpuThrottleProfileName(resolved.profile),
        entry(ProfileField::LowGpuPriority, resolved.lowGpuPriority ? "true" : "false"),
        entry(ProfileField::BackgroundCpuClass, resolved.backgroundCpuClass ? "true" : "false"),
        entry(ProfileField::DutyPercent, std::format("{:g}", resolved.dutyPercent)),
        entry(ProfileField::BudgetGuardScope, budgetGuardScopeName(resolved.budgetGuardScope)),
        entry(ProfileField::ForeignPressureWarn,
              std::to_string(resolved.foreignPressureWarnBytes / env_bounds::kBytesPerMiB)),
        entry(ProfileField::CpuThreads, std::to_string(resolved.cpuThreads)),
        entry(ProfileField::HostBudget, std::to_string(resolved.hostBudgetBytes / env_bounds::kBytesPerMiB)));
}

namespace machine_profile_detail {

/// Reports every variable that was set but not valid, one line each; the kept value stays.
inline void reportInvalidVariables(const MachineProfileInputs& inputs, const MachineProfile& resolved) {
    const auto invalid = [&](ProfileField field) { return resolved.invalidVariable[fieldIndex(field)]; };
    if (invalid(ProfileField::LowGpuPriority)) {
        Logger::warn("HARMONIA_GPU_LOW_PRIORITY: '{}' is neither 0 nor 1 - keeping {}",
                     *inputs.lowGpuPriority,
                     resolved.lowGpuPriority ? "the low GPU priority of the profile" : "normal GPU priority");
    }
    if (invalid(ProfileField::BudgetGuardScope)) {
        Logger::warn("HARMONIA_BUDGET_GUARD_SCOPE: '{}' is not one of off, capture, always - keeping {}",
                     *inputs.budgetGuardScope,
                     budgetGuardScopeName(resolved.budgetGuardScope));
    }
    if (invalid(ProfileField::ForeignPressureWarn)) {
        Logger::warn("HARMONIA_FOREIGN_PRESSURE_WARN_MIB: '{}' is not a whole number of MiB - keeping the default "
                     "of {} MiB",
                     *inputs.foreignPressureWarnMiB,
                     kDefaultForeignPressureWarnMiB);
    }
    if (invalid(ProfileField::CpuThreads)) {
        Logger::warn("HARMONIA_CPU_THREADS: '{}' is not a whole number between {} and {} - keeping the default of {}",
                     *inputs.cpuThreads,
                     kMinHostThreads,
                     kMaxHostThreads,
                     resolved.cpuThreads);
    }
    if (invalid(ProfileField::HostBudget)) {
        Logger::warn("HARMONIA_HOST_BUDGET_MIB: '{}' is not a whole number of MiB - keeping the default of {} MiB",
                     *inputs.hostBudgetMiB,
                     kDefaultHostBudgetMiB);
    }
}

/// Reads the variables of the profile once and resolves them. A profile name that is not
/// known is reported here too.
[[nodiscard]] inline MachineProfile read() {
    MachineProfileInputs inputs;
    const auto rawProfile = getEnvString("HARMONIA_GPU_THROTTLE_PROFILE");
    const env_bounds::Parsed<GpuThrottleProfile> profile = parseGpuThrottleProfile(rawProfile);
    if (variableIsSet(rawProfile) && !profile.valid) {
        Logger::warn("HARMONIA_GPU_THROTTLE_PROFILE: '{}' is not one of server, full, courteous, desktop, shared - "
                     "keeping the default of full speed",
                     *rawProfile);
    }
    inputs.profile = profile.value;
    inputs.lowGpuPriority = getEnvString("HARMONIA_GPU_LOW_PRIORITY");
    inputs.dutyPercent = getEnvString("HARMONIA_THROTTLE_DUTY_PCT");
    inputs.budgetGuardScope = getEnvString("HARMONIA_BUDGET_GUARD_SCOPE");
    inputs.foreignPressureWarnMiB = getEnvString("HARMONIA_FOREIGN_PRESSURE_WARN_MIB");
    inputs.cpuThreads = getEnvString("HARMONIA_CPU_THREADS");
    inputs.hostBudgetMiB = getEnvString("HARMONIA_HOST_BUDGET_MIB");
    inputs.hardwareConcurrency = std::thread::hardware_concurrency();
    const MachineProfile resolved = resolveMachineProfile(inputs);
    reportInvalidVariables(inputs, resolved);
    return resolved;
}

} // namespace machine_profile_detail

/// The machine profile of this process, resolved once: `HARMONIA_GPU_THROTTLE_PROFILE` and
/// the six variables of `MachineProfileInputs`, every invalid value reported once. When the
/// environment cannot be read (an allocation failed) the defaults of an unknown machine
/// apply; the allocation failure itself surfaces through the renderer's `std::bad_alloc`
/// handler.
[[nodiscard]] inline const MachineProfile& machineProfile() noexcept {
    static const MachineProfile cached = []() noexcept {
        try {
            return machine_profile_detail::read();
        } catch (...) {
            MachineProfileInputs defaults;
            defaults.hardwareConcurrency = std::thread::hardware_concurrency();
            return resolveMachineProfile(defaults);
        }
    }();
    return cached;
}

} // namespace harmonia::core

#endif // HARMONIA_CORE_FRAMETHROTTLE_HPP
