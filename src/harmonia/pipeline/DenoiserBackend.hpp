#ifndef HARMONIA_PIPELINE_DENOISERBACKEND_HPP
#define HARMONIA_PIPELINE_DENOISERBACKEND_HPP

#include <cstdint>

namespace harmonia::pipeline {

/// Shared presentation-denoiser selection consumed by Harmonia's application
/// host and, once their real NRD guide production exists, both renderers.
/// Selection is startup-only; changing it interactively is not supported.
enum class DenoiserBackend : std::uint8_t {
    ASVGF, ///< Existing Harmonia A-SVGF pass; the safe default during migration.
    NRD,   ///< NVIDIA Real-Time Denoisers; requires the production NRD adapter.
};

} // namespace harmonia::pipeline

#endif // HARMONIA_PIPELINE_DENOISERBACKEND_HPP
