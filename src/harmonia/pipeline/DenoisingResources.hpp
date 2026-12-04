#ifndef HARMONIA_PIPELINE_DENOISINGRESOURCES_HPP
#define HARMONIA_PIPELINE_DENOISINGRESOURCES_HPP

#include <cstdint>
#include <slang-math/slang-math.hpp>

namespace harmonia::core {
class Image;
} // namespace harmonia::core

namespace harmonia::pipeline {

/// Per-pixel ownership domain. Unsupported transport is never a supported NRD
/// surface; background also covers renderer miss/early-out paths.
enum class DenoisingScope : std::uint32_t {
    Supported = 0,
    Background = 1,
    Unsupported = 2,
};

/// Whether a signal has a real path or is an intentional zero from lobe selection.
/// RealPath hit distance is the first indirect, in-lobe distance, never primary
/// distance, a path-length sum, or a PDF-scaled value. Zero remains valid at contact.
enum class DenoisingSignalCoverage : std::uint32_t {
    None = 0,
    RealPath = 1,
    SkippedLobe = 2,
};

/// Explicit unsupported-transport policy; no backend/raw substitution is hidden.
enum class NrdUnsupportedTransportPolicy : std::uint32_t {
    Error = 0,
    Preserve = 1,
};

enum class DenoisingError : std::uint32_t {
    InvalidFrame = 1U << 0U,
    InvalidScope = 1U << 1U,
    InvalidNormal = 1U << 2U,
    InvalidRoughness = 1U << 3U,
    InvalidViewZ = 1U << 4U,
    InvalidMotion = 1U << 5U,
    InvalidMaterial = 1U << 6U,
    InvalidSignal = 1U << 7U,
    InvalidOwnership = 1U << 8U,
    UnsupportedTransport = 1U << 9U,
    InvalidFilterOutput = 1U << 10U,
    PackingRange = 1U << 11U,
};

struct DenoisingStatus {
    std::uint32_t errorBits = 0;
    std::uint32_t supportedPixels = 0;
    std::uint32_t backgroundPixels = 0;
    std::uint32_t unsupportedPixels = 0;

    [[nodiscard]] bool hasError() const noexcept { return errorBits != 0U; }
};

struct DenoisingFrame {
    sm::float3 cameraPosition{}; ///< world-space camera used to derive NRD V
    float exposure = 1.0F;       ///< applied once in composition, never to NRD inputs
    float denoisingRange = 500000.0F;
    NrdUnsupportedTransportPolicy unsupportedTransport = NrdUnsupportedTransportPolicy::Error;
};

struct DenoisingSignal {
    sm::float3 radiance{};    ///< positive unexposed indirect scene-linear radiance
    float hitDistance = 0.0F; ///< finite nonnegative first-indirect-hit distance
    DenoisingSignalCoverage coverage = DenoisingSignalCoverage::None;
};

/// CPU form of one physical pixel contract, used by validation and fixtures.
struct DenoisingPixel {
    sm::float3 signedWorldNormal{}; ///< resolved signed unit world-space normal
    float linearRoughness = 0.0F;
    float viewZ = 0.0F;  ///< finite signed linear view Z, not hardware depth/rayT
    sm::float3 motion{}; ///< xy=previousUV-currentUV, z=viewZPrev-viewZ
    sm::float3 worldPosition{};
    sm::float3 albedo{};
    sm::float3 rf0{};
    DenoisingSignal diffuse{};
    DenoisingSignal specular{};
    sm::float3 primaryEmission{}; ///< primary EDF only, unfiltered and outside NRD
    sm::float3 unfiltered{};      ///< direct/direct-ReSTIR and other explicit unfiltered ownership
    sm::float3 background{};      ///< complete owned background/early-out source
    sm::float3 unsupported{};     ///< complete unexposed source used only by explicit preserve
    DenoisingScope scope = DenoisingScope::Supported;
    std::uint32_t materialId = 0U; ///< NRD R10 material ID, 0..3
};

/// Physical renderer-facing resources. All images are full-resolution, in
/// GENERAL, with a valid view. Float color/vector images are RGBA32F unless a
/// different format is named. They contain physical data, never NRD-packed data.
struct DenoisingResources {
    const core::Image* signedWorldNormalRoughness = nullptr; ///< xyz=N, w=linear roughness
    const core::Image* viewZMotion = nullptr;                ///< x=viewZ, yzw=motion
    const core::Image* worldPosition = nullptr;
    const core::Image* albedo = nullptr;
    const core::Image* rf0 = nullptr;
    const core::Image* diffuse = nullptr; ///< xyz=radiance, w=hit distance
    const core::Image* specular = nullptr;
    const core::Image* primaryEmission = nullptr;
    const core::Image* unfiltered = nullptr;
    const core::Image* background = nullptr;
    const core::Image* unsupported = nullptr;
    /// R32_UINT: scope[7:0], diffuse coverage[11:8], specular coverage[15:12], material ID[17:16].
    const core::Image* scopeCoverage = nullptr;
};

struct NrdCompositionInputs {
    const core::Image* diffuse = nullptr; ///< RGBA16_SFLOAT ReLAX radiance output
    const core::Image* specular = nullptr;
};

/// NRD 2.5D convention: old = new + MV and viewZPrev = viewZ + MV.z.
[[nodiscard]] sm::float3
makeDenoisingMotion(const sm::float2& currentUv, const sm::float2& previousUv, float viewZ, float viewZPrev) noexcept;

[[nodiscard]] std::uint32_t packDenoisingScopeCoverage(const DenoisingPixel& pixel) noexcept;
[[nodiscard]] std::uint32_t validateDenoisingFrame(const DenoisingFrame& frame) noexcept;
[[nodiscard]] std::uint32_t validateDenoisingPixel(const DenoisingPixel& pixel, const DenoisingFrame& frame) noexcept;

} // namespace harmonia::pipeline

#endif // HARMONIA_PIPELINE_DENOISINGRESOURCES_HPP
