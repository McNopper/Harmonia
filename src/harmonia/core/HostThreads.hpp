#ifndef HARMONIA_CORE_HOSTTHREADS_HPP
#define HARMONIA_CORE_HOSTTHREADS_HPP

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>

#include "harmonia/core/EnvBounds.hpp"

namespace harmonia::core {

/// The CPU headroom of one process of the family (`HARMONIA_CPU_THREADS`): the number of
/// worker threads its libraries may use on a machine other people and agents work on.
///   - default: `max(1, min(logical CPUs / 2, 8))` — half of the machine, never more than
///     `kHostThreadsCap`, so a build or another agent keeps the other half;
///   - `HARMONIA_CPU_THREADS=<n>`: a whole number between `kMinHostThreads` and
///     `kMaxHostThreads`; anything else keeps the default and is reported once;
///   - the `shared` machine profile (`core/FrameThrottle.hpp`) resolves the same cap, and an
///     explicit value wins there too (`core::hostThreads()`).
/// Today the cap is applied to OpenImageIO's worker threads
/// (`scene::configureImageIoThreads`) and is the default of `tools/check_tidy.py`; mesh and
/// texture decoding are serial, so the cap changes no decoded pixel.
inline constexpr unsigned kHostThreadsCap = 8U;
inline constexpr unsigned kMinHostThreads = 1U;
inline constexpr unsigned kMaxHostThreads = 1024U;

/// The default cap for a machine with @p hardwareConcurrency logical CPUs. An unknown count
/// (0) is one thread.
[[nodiscard]] constexpr unsigned defaultHostThreads(unsigned hardwareConcurrency) noexcept {
    if (hardwareConcurrency == 0U) {
        return kMinHostThreads;
    }
    return std::max(kMinHostThreads, std::min(hardwareConcurrency / 2U, kHostThreadsCap));
}

/// Parse `HARMONIA_CPU_THREADS` as `core/EnvBounds.hpp` parses its amounts: a whole number in
/// [kMinHostThreads, kMaxHostThreads]. Unset or empty input keeps @p fallback silently; a value
/// outside the range, with a sign, a unit or a fraction, keeps it too and is reported through
/// valid == false.
[[nodiscard]] inline env_bounds::Parsed<unsigned> parseHostThreads(const std::optional<std::string>& raw,
                                                                   unsigned fallback) noexcept {
    if (!raw.has_value() || raw->empty()) {
        return {.value = fallback, .valid = false};
    }
    unsigned value = 0U;
    for (const char c : *raw) {
        const unsigned digit = c >= '0' && c <= '9' ? static_cast<unsigned>(c - '0') : 99U;
        // A non-digit, or a number that already exceeds the range before its last digit.
        if (digit > 9U || value > kMaxHostThreads) {
            return {.value = fallback, .valid = false};
        }
        value = value * 10U + digit;
    }
    if (value < kMinHostThreads || value > kMaxHostThreads) {
        return {.value = fallback, .valid = false};
    }
    return {.value = value, .valid = true};
}

/// The thread cap of this process as `HARMONIA_CPU_THREADS` and the machine profile resolve
/// it, read once per process (an invalid value is reported once).
[[nodiscard]] unsigned hostThreads() noexcept;

} // namespace harmonia::core

#endif // HARMONIA_CORE_HOSTTHREADS_HPP
