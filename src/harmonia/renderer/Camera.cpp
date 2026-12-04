#include "harmonia/renderer/Camera.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <slang-math/slang-math.hpp>
#include <utility>

namespace harmonia::renderer {

float Camera::PhysicalCamera::ev100() const noexcept {
    // EV100 = log2(N² × t_inv × 100 / ISO)
    return std::log2f((aperture * aperture) * shutterSpeedHz * 100.0f / iso);
}

float Camera::PhysicalCamera::exposure() const noexcept {
    // Exposure multiplier matching Cycles' film_exposure convention (unity at EV100=0):
    // 1 / 2^EV100. The photographic 1.2 calibration constant is deliberately NOT applied -
    // it desynchronized the reference EXR from Cycles' film_exposure by 1/1.2 at EV100=0.
    return 1.0f / std::exp2f(ev100());
}

Camera::Camera() noexcept : Camera(Params{}) {}

std::pair<float, float> Camera::nearFarFromDistance(float camDist) noexcept {
    return {std::max(0.001f, camDist * 0.01f), std::max(10.0f, camDist * 1000.0f)};
}

Camera::Camera(const Params& params) noexcept : m_params(params) {
    if (m_params.focusDist <= 0.0f) {
        m_params.focusDist = sm::length(m_params.target - m_params.position);
    }
}

void Camera::setAspect(float aspect) noexcept {
    m_params.aspectRatio = std::max(aspect, 0.001f);
}

void Camera::setPosition(sm::float3 pos) noexcept {
    m_params.position = pos;
    if (m_params.focusDist <= 0.0f) {
        m_params.focusDist = sm::length(m_params.target - m_params.position);
    }
}

void Camera::setTarget(sm::float3 target) noexcept {
    m_params.target = target;
    if (m_params.focusDist <= 0.0f) {
        m_params.focusDist = sm::length(m_params.target - m_params.position);
    }
}

void Camera::setUp(sm::float3 up) noexcept {
    m_params.up = up;
}

void Camera::setNearFar(float nearPlane, float farPlane) noexcept {
    m_params.nearPlane = nearPlane;
    m_params.farPlane = farPlane;
}

void Camera::setPhysicalCamera(const PhysicalCamera& physical) noexcept {
    m_params.physical = physical;
}

CameraData Camera::getCameraData(std::uint32_t frameIndex, std::uint32_t maxDepth) const noexcept {
    const float aspect = std::max(m_params.aspectRatio, 0.001f);
    const float fovY = sm::radians(m_params.vfovDeg);
    const float zNear = std::max(m_params.nearPlane, 0.001f);
    const float zFar = std::max(m_params.farPlane, zNear + 0.001f);

    return CameraData{
        .invView = sm::inverseLookAt(m_params.position, m_params.target, m_params.up),
        .invProj = sm::inversePerspective(fovY, aspect, zNear, zFar),
        .position = sm::float4(m_params.position, 1.0f),
        .lensRadius = std::max(m_params.lensRadius, 0.0f),
        .focusDistance =
            m_params.focusDist > 0.0f ? m_params.focusDist : sm::length(m_params.target - m_params.position),
        .frameIndex = frameIndex,
        .maxDepth = maxDepth,
        .exposure = m_params.physical.exposure(),
        ._padCam = {},
    };
}

sm::float4x4 Camera::viewMatrix() const noexcept {
    return sm::lookAt(m_params.position, m_params.target, m_params.up);
}

sm::float4x4 Camera::projectionMatrix() const noexcept {
    return sm::perspective(sm::radians(m_params.vfovDeg),
                           std::max(m_params.aspectRatio, 0.001f),
                           std::max(m_params.nearPlane, 0.001f),
                           std::max(m_params.farPlane, m_params.nearPlane + 0.001f));
}

} // namespace harmonia::renderer
