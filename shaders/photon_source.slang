// Renderer-independent infinite-environment photon source sampling.
// Direction toward the environment is sampled by the caller's existing environment CDF.
// This helper samples the perpendicular scene bounding disk and applies its area/pdf Jacobian.
import common;
import math;

struct EnvironmentPhotonSample {
    float3 origin;
    float3 direction;
    float3 weight;
};

/// Sample a ray from an infinite environment through a sphere enclosing the scene.
/// towardEnvironment points from the scene toward the sampled environment direction. The
/// photon travels along -towardEnvironment. A uniform disk of radius boundsRadius covers the
/// scene's projected area for that direction; starting two radii above its center places every
/// origin outside the bounding sphere. If pdfOmega is the solid-angle density of
/// towardEnvironment, SampleLe's position/direction densities give weight
/// radiance / (pdfPosition * pdfOmega) = radiance * diskArea / pdfOmega (PBRT-v4
/// UniformInfiniteLight::SampleLe).
bool sampleEnvironmentPhoton(float3 boundsCenter, float boundsRadius,
    float3 towardEnvironment, float pdfOmega, float3 radiance, float2 diskSample,
    out EnvironmentPhotonSample sample) {
    sample.origin = boundsCenter;
    sample.direction = 0.0.xxx;
    sample.weight = 0.0.xxx;
    if (!(boundsRadius > 0.0) || !isfinite(boundsRadius) || !(pdfOmega > 0.0) ||
        !isfinite(pdfOmega) || !all(isfinite(boundsCenter)) || !all(isfinite(radiance))) {
        return false;
    }
    float3 forward = -normalize(towardEnvironment);
    float3x3 frame = buildFrameFromZ(forward);
    float2 disk = sampleDisk(diskSample) * boundsRadius;
    sample.origin = boundsCenter - forward * (2.0 * boundsRadius) +
        frame[0] * disk.x + frame[1] * disk.y;
    sample.direction = forward;
    float diskArea = kPi * boundsRadius * boundsRadius;
    sample.weight = radiance * (diskArea / pdfOmega);
    return all(isfinite(sample.origin)) && all(isfinite(sample.direction)) && all(isfinite(sample.weight));
}
