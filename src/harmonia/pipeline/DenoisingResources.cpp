#include "harmonia/pipeline/DenoisingResources.hpp"

#include <cmath>

namespace harmonia::pipeline {
namespace {

[[nodiscard]] bool finite3(const sm::float3& value) noexcept {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

[[nodiscard]] bool nonnegative3(const sm::float3& value) noexcept {
    return value.x >= 0.0F && value.y >= 0.0F && value.z >= 0.0F;
}

[[nodiscard]] bool unit3(const sm::float3& value, float maximum = 1.0F) noexcept {
    return nonnegative3(value) && value.x <= maximum && value.y <= maximum && value.z <= maximum;
}

[[nodiscard]] bool zero3(const sm::float3& value) noexcept {
    return value.x == 0.0F && value.y == 0.0F && value.z == 0.0F;
}

[[nodiscard]] bool validSignal(const DenoisingSignal& signal) noexcept {
    const bool validCoverage = signal.coverage == DenoisingSignalCoverage::None ||
                               signal.coverage == DenoisingSignalCoverage::RealPath ||
                               signal.coverage == DenoisingSignalCoverage::SkippedLobe;
    if (!validCoverage || !finite3(signal.radiance) || !nonnegative3(signal.radiance) ||
        !std::isfinite(signal.hitDistance) || signal.hitDistance < 0.0F || signal.hitDistance > 65504.0F) {
        return false;
    }
    if (signal.coverage != DenoisingSignalCoverage::RealPath &&
        (!zero3(signal.radiance) || signal.hitDistance != 0.0F)) {
        return false;
    }
    return true;
}

[[nodiscard]] bool emptySignal(const DenoisingSignal& signal) noexcept {
    return signal.coverage == DenoisingSignalCoverage::None && zero3(signal.radiance) && signal.hitDistance == 0.0F;
}

} // namespace

std::uint32_t validateDenoisingFrame(const DenoisingFrame& frame) noexcept {
    const bool validPolicy = frame.unsupportedTransport == NrdUnsupportedTransportPolicy::Error ||
                             frame.unsupportedTransport == NrdUnsupportedTransportPolicy::Preserve;
    return finite3(frame.cameraPosition) && std::isfinite(frame.exposure) && frame.exposure > 0.0F &&
                   std::isfinite(frame.denoisingRange) && frame.denoisingRange > 0.0F && validPolicy
               ? 0U
               : static_cast<std::uint32_t>(DenoisingError::InvalidFrame);
}

sm::float3
makeDenoisingMotion(const sm::float2& currentUv, const sm::float2& previousUv, float viewZ, float viewZPrev) noexcept {
    return {previousUv.x - currentUv.x, previousUv.y - currentUv.y, viewZPrev - viewZ};
}

std::uint32_t packDenoisingScopeCoverage(const DenoisingPixel& pixel) noexcept {
    return static_cast<std::uint32_t>(pixel.scope) | (static_cast<std::uint32_t>(pixel.diffuse.coverage) << 8U) |
           (static_cast<std::uint32_t>(pixel.specular.coverage) << 12U) | ((pixel.materialId & 0x3U) << 16U);
}

std::uint32_t validateDenoisingPixel(const DenoisingPixel& pixel, const DenoisingFrame& frame) noexcept {
    if (const std::uint32_t frameError = validateDenoisingFrame(frame); frameError != 0U) {
        return frameError;
    }
    if (pixel.scope != DenoisingScope::Supported && pixel.scope != DenoisingScope::Background &&
        pixel.scope != DenoisingScope::Unsupported) {
        return static_cast<std::uint32_t>(DenoisingError::InvalidScope);
    }

    std::uint32_t errors = 0;
    const bool supported = pixel.scope == DenoisingScope::Supported;
    if (!finite3(pixel.signedWorldNormal) ||
        (supported && std::fabs(sm::length(pixel.signedWorldNormal) - 1.0F) > 1.0e-3F)) {
        errors |= static_cast<std::uint32_t>(DenoisingError::InvalidNormal);
    }
    if (!std::isfinite(pixel.linearRoughness) ||
        (supported && (pixel.linearRoughness < 0.0F || pixel.linearRoughness > 1.0F))) {
        errors |= static_cast<std::uint32_t>(DenoisingError::InvalidRoughness);
    }
    const float absoluteViewZ = std::fabs(pixel.viewZ);
    const bool validViewZ = std::isfinite(pixel.viewZ) &&
                            (supported ? absoluteViewZ < frame.denoisingRange : absoluteViewZ >= frame.denoisingRange);
    if (!validViewZ) {
        errors |= static_cast<std::uint32_t>(DenoisingError::InvalidViewZ);
    }
    if (!finite3(pixel.motion)) {
        errors |= static_cast<std::uint32_t>(DenoisingError::InvalidMotion);
    }

    const sm::float3 viewDirection = frame.cameraPosition - pixel.worldPosition;
    if (!finite3(pixel.worldPosition) || !finite3(pixel.albedo) || !finite3(pixel.rf0) ||
        (supported && (!unit3(pixel.albedo) || !unit3(pixel.rf0) || pixel.materialId > 3U ||
                       sm::length(viewDirection) <= 1.0e-12F))) {
        errors |= static_cast<std::uint32_t>(DenoisingError::InvalidMaterial);
    }
    if (!validSignal(pixel.diffuse) || !validSignal(pixel.specular) ||
        (!supported && (!emptySignal(pixel.diffuse) || !emptySignal(pixel.specular)))) {
        errors |= static_cast<std::uint32_t>(DenoisingError::InvalidSignal);
    }

    if (!finite3(pixel.primaryEmission) || !finite3(pixel.unfiltered) || !finite3(pixel.background) ||
        !finite3(pixel.unsupported) || !nonnegative3(pixel.primaryEmission) || !nonnegative3(pixel.unfiltered) ||
        !nonnegative3(pixel.background) || !nonnegative3(pixel.unsupported)) {
        errors |= static_cast<std::uint32_t>(DenoisingError::InvalidOwnership);
    }
    if ((supported && (!zero3(pixel.background) || !zero3(pixel.unsupported))) ||
        (pixel.scope == DenoisingScope::Background &&
         (!zero3(pixel.primaryEmission) || !zero3(pixel.unfiltered) || !zero3(pixel.unsupported))) ||
        (pixel.scope == DenoisingScope::Unsupported &&
         (!zero3(pixel.primaryEmission) || !zero3(pixel.unfiltered) || !zero3(pixel.background)))) {
        errors |= static_cast<std::uint32_t>(DenoisingError::InvalidOwnership);
    }
    if (pixel.scope == DenoisingScope::Unsupported &&
        frame.unsupportedTransport == NrdUnsupportedTransportPolicy::Error) {
        errors |= static_cast<std::uint32_t>(DenoisingError::UnsupportedTransport);
    }
    return errors;
}

} // namespace harmonia::pipeline
