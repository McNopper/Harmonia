#ifndef HARMONIA_CORE_FRAMETHROTTLE_HPP
#define HARMONIA_CORE_FRAMETHROTTLE_HPP

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>

namespace harmonia::core {

/// True when HARMONIA_GPU_THROTTLE_PROFILE selects a desktop-courteous profile
/// ("courteous" or "desktop"); "server" / "full" / unset keeps full-speed defaults.
[[nodiscard]] inline bool isCourteousGpuProfile(const std::optional<std::string>& raw) noexcept {
    return raw.has_value() && (*raw == "courteous" || *raw == "desktop");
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

} // namespace harmonia::core

#endif // HARMONIA_CORE_FRAMETHROTTLE_HPP
