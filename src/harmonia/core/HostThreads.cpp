#include "harmonia/core/HostThreads.hpp"

#include "harmonia/core/FrameThrottle.hpp"

namespace harmonia::core {

unsigned hostThreads() noexcept {
    // The machine profile resolves the variable once: HARMONIA_CPU_THREADS, else the
    // machine's default cap (an invalid value is reported there, once).
    return machineProfile().cpuThreads;
}

} // namespace harmonia::core
