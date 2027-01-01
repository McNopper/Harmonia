#ifndef HARMONIA_CORE_ENVBOUNDS_HPP
#define HARMONIA_CORE_ENVBOUNDS_HPP

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>

#include "harmonia/core/Env.hpp"
#include "harmonia/core/Logger.hpp"

namespace harmonia::core {

/// The environment-controlled bounds and limits of the engine: the bounded waits in
/// seconds (`HARMONIA_*_TIMEOUT_S`, `HARMONIA_*_DEADLINE_S`) and the memory amounts
/// in MiB (`HARMONIA_*_MIB`). A value is used only when it is a finite number inside
/// the documented range; anything else keeps the default and is reported once.
namespace env_bounds {

/// Every wait bound in seconds lies in this range: a bound below one second fails
/// legitimate work (the fastest one-shot submissions take a few milliseconds, a
/// pipeline creation hundreds), and a day is longer than any unattended run.
inline constexpr double kMinSeconds = 1.0;
inline constexpr double kMaxSeconds = 86400.0;

inline constexpr std::uint64_t kBytesPerMiB = 1024ULL * 1024ULL;
inline constexpr double kBytesPerMiBF = 1048576.0;

/// A parsed amount: `value` is the parsed number, or the fallback when `valid` is false.
template <typename T> struct Parsed {
    T value{};
    bool valid = false;
};

/// Parse a wait bound in seconds. Unset or empty input keeps @p fallbackSeconds
/// silently (nothing was asked for); a non-numeric, non-finite or out-of-range value
/// keeps it too and is reported through valid == false, so the caller can warn once.
[[nodiscard]] inline Parsed<double> parseSeconds(const std::optional<std::string>& raw,
                                                 double fallbackSeconds) noexcept {
    if (!raw.has_value() || raw->empty()) {
        return {.value = fallbackSeconds, .valid = false};
    }
    char* end = nullptr;
    const double value = std::strtod(raw->c_str(), &end);
    if (end == raw->c_str() || *end != '\0' || !std::isfinite(value) || value < kMinSeconds || value > kMaxSeconds) {
        return {.value = fallbackSeconds, .valid = false};
    }
    return {.value = value, .valid = true};
}

/// Parse a memory amount in MiB: whole MiB only, no sign, no unit, no fraction.
/// Unset or empty input keeps @p fallbackMiB silently. An amount whose bytes would
/// not fit in 64 bits is not a value.
[[nodiscard]] inline Parsed<std::uint64_t> parseMiB(const std::optional<std::string>& raw,
                                                    std::uint64_t fallbackMiB) noexcept {
    if (!raw.has_value() || raw->empty()) {
        return {.value = fallbackMiB, .valid = false};
    }
    constexpr std::uint64_t kMaxMiB = std::numeric_limits<std::uint64_t>::max() / kBytesPerMiB;
    std::uint64_t value = 0;
    for (const char c : *raw) {
        const std::uint64_t digit = c >= '0' && c <= '9' ? static_cast<std::uint64_t>(c - '0') : 99ULL;
        if (digit > 9ULL || value > kMaxMiB / 10ULL || (value == kMaxMiB / 10ULL && digit > kMaxMiB % 10ULL)) {
            return {.value = fallbackMiB, .valid = false};
        }
        value = value * 10ULL + digit;
    }
    return {.value = value, .valid = true};
}

[[nodiscard]] constexpr std::uint64_t secondsToNs(double seconds) noexcept {
    return static_cast<std::uint64_t>(seconds * 1.0e9);
}

[[nodiscard]] constexpr std::chrono::milliseconds secondsToMs(double seconds) noexcept {
    return std::chrono::milliseconds(static_cast<std::chrono::milliseconds::rep>(seconds * 1000.0));
}

} // namespace env_bounds

/// The seconds of the environment variable @p name, or @p fallbackSeconds. A value
/// that is set but not a finite number of seconds in [env_bounds::kMinSeconds,
/// env_bounds::kMaxSeconds] keeps the default and is reported with one warning per
/// call; the accessors built on it therefore read each variable once per process.
[[nodiscard]] inline double envSeconds(const char* name, double fallbackSeconds) {
    const auto raw = getEnvString(name);
    const env_bounds::Parsed<double> parsed = env_bounds::parseSeconds(raw, fallbackSeconds);
    if (raw.has_value() && !raw->empty() && !parsed.valid) {
        Logger::warn("{}: '{}' is not a finite number of seconds between {} and {} - keeping the default of {} s",
                     name,
                     *raw,
                     env_bounds::kMinSeconds,
                     env_bounds::kMaxSeconds,
                     fallbackSeconds);
    }
    return parsed.value;
}

/// The whole MiB of the environment variable @p name, or @p fallbackMiB. A value that
/// is set but not a whole number of MiB keeps the default and is reported with one
/// warning per call; the callers read each variable once per process.
[[nodiscard]] inline std::uint64_t envMiB(const char* name, std::uint64_t fallbackMiB) {
    const auto raw = getEnvString(name);
    const env_bounds::Parsed<std::uint64_t> parsed = env_bounds::parseMiB(raw, fallbackMiB);
    if (raw.has_value() && !raw->empty() && !parsed.valid) {
        Logger::warn("{}: '{}' is not a whole number of MiB - keeping the default of {} MiB", name, *raw, fallbackMiB);
    }
    return parsed.value;
}

/// Define an accessor that reads its environment value once per process. The first
/// call parses and caches; a later change of the environment is not seen and an
/// invalid value is reported once. Reading the environment allocates: when that
/// allocation fails the documented default is used (the allocation failure itself
/// stops the process through the renderer's `std::bad_alloc` handler).
#define HARMONIA_CORE_ENV_ONCE(type, Name, read, fallback) \
    [[nodiscard]] inline type Name() noexcept {            \
        static const type cached = []() noexcept {         \
            try {                                          \
                return static_cast<type>(read);            \
            } catch (...) {                                \
                return static_cast<type>(fallback);        \
            }                                              \
        }();                                               \
        return cached;                                     \
    }

} // namespace harmonia::core

#endif // HARMONIA_CORE_ENVBOUNDS_HPP
