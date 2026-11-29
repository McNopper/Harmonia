// Renderer-independent photon source sampling: infinite-environment disk sampling, area/cosine
// emitters, and analytic point/spot/rect/directional sources with explicit selection densities.
// Environment direction is sampled by the caller's existing environment CDF.
import common;
import math;
import photon_types;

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

float3 photonUniformSphere(float2 xi) {
    float z = 1.0 - 2.0 * xi.x;
    float phi = 2.0 * kPi * xi.y;
    float r = safeSqrt(1.0 - z * z);
    return float3(r * cos(phi), r * sin(phi), z);
}

float3 photonTriangleBarycentric(float2 xi) {
    float root = sqrt(xi.x);
    return float3(1.0 - root, root * (1.0 - xi.y), root * xi.y);
}

bool photonValidSource(EnvironmentPhotonSample sample) {
    return all(isfinite(sample.origin)) && all(isfinite(sample.direction)) && all(isfinite(sample.weight));
}

/// Uniform area + cosine-direction sampling of one emissive triangle. The selection density
/// includes both source-category and per-triangle selection. Cosine direction/pdf cancels.
bool sampleTrianglePhoton(GpuEmissiveTriangle triangle, float3 barycentric, float2 directionSample,
    float3 radiance, float selectionPdf, out EnvironmentPhotonSample sample) {
    sample.origin = 0.0.xxx;
    sample.direction = 0.0.xxx;
    sample.weight = 0.0.xxx;
    float area = triangle.v0_area.w;
    if (!(area > 0.0) || !(selectionPdf > 0.0)) return false;
    float3 normal = normalize(triangle.normal_emitB.xyz);
    float3 position = triangle.v0_area.xyz + triangle.edge1_emitR.xyz * barycentric.y +
        triangle.edge2_emitG.xyz * barycentric.z;
    float3 local = sampleCosineHemisphere(directionSample);
    float3x3 frame = buildFrameFromZ(normal);
    sample.origin = numericalRayOrigin(position, normal, normal, kRayEpsilon);
    sample.direction = normalize(frame[0] * local.x + frame[1] * local.y + normal * local.z);
    sample.weight = radiance * (area * kPi / selectionPdf);
    return photonValidSource(sample);
}

/// Uniform area + cosine-direction sampling of a uniformly scaled analytic sphere emitter.
bool sampleSpherePhoton(GpuEmissiveTriangle sphere, float2 positionSample, float2 directionSample,
    float3 radiance, float selectionPdf, out EnvironmentPhotonSample sample) {
    sample.origin = 0.0.xxx;
    sample.direction = 0.0.xxx;
    sample.weight = 0.0.xxx;
    float radius = sphere.v0_area.w;
    if (!(radius > 0.0) || !(selectionPdf > 0.0)) return false;
    float3 normal = photonUniformSphere(positionSample);
    float3 local = sampleCosineHemisphere(directionSample);
    float3x3 frame = buildFrameFromZ(normal);
    sample.origin = numericalRayOrigin(sphere.v0_area.xyz + normal * radius, normal, normal, kRayEpsilon);
    sample.direction = normalize(frame[0] * local.x + frame[1] * local.y + normal * local.z);
    float area = 4.0 * kPi * radius * radius;
    sample.weight = radiance * (area * kPi / selectionPdf);
    return photonValidSource(sample);
}

bool sampleEmissivePhoton(GpuEmissiveTriangle emitter, float2 positionSample, float2 directionSample,
    float3 radiance, float selectionPdf, out EnvironmentPhotonSample sample) {
    if (emitter.kind_pad.x == kEmissiveSphere)
        return sampleSpherePhoton(emitter, positionSample, directionSample, radiance, selectionPdf, sample);
    return sampleTrianglePhoton(emitter, photonTriangleBarycentric(positionSample), directionSample,
        radiance, selectionPdf, sample);
}

/// Analytic point/spot/rect/directional source. Range-limited point/spot and sky sources are
/// rejected by the host, not silently ignored here. Rect orientation uses the existing roll slot.
bool sampleAnalyticPhoton(GpuLight light, float2 positionSample, float2 directionSample,
    float3 boundsCenter, float boundsRadius, float selectionPdf, out EnvironmentPhotonSample sample) {
    sample.origin = 0.0.xxx;
    sample.direction = 0.0.xxx;
    sample.weight = 0.0.xxx;
    if (!(selectionPdf > 0.0) || !(boundsRadius > 0.0)) return false;
    uint type = asuint(light.typeF);
    if (type == kLightPoint || type == kLightSpot) {
        sample.origin = light.position;
        sample.direction = photonUniformSphere(directionSample);
        sample.weight = light.color * (light.intensity * 4.0 * kPi / selectionPdf);
        if (type == kLightSpot) {
            float cosA = dot(sample.direction, normalize(light.direction));
            float spot = saturate((cosA - light.cosOuter) / max(light.cosInner - light.cosOuter, 1.0e-4));
            sample.weight *= spot;
        }
    } else if (type == kLightRect) {
        float3 normal = normalize(light.direction);
        float3 up = abs(normal.y) < 0.99 ? float3(0, 1, 0) : float3(1, 0, 0);
        float3 tangent0 = normalize(cross(up, normal));
        float3 bitangent0 = cross(normal, tangent0);
        float roll = light.cosInner;
        float3 tangent = cos(roll) * tangent0 + sin(roll) * bitangent0;
        float3 bitangent = cross(normal, tangent);
        float2 disk = positionSample * 2.0 - 1.0;
        float3 surfacePosition = light.position + tangent * (disk.x * light.halfWidth) +
            bitangent * (disk.y * light.halfHeight);
        sample.origin = numericalRayOrigin(surfacePosition, normal, normal, kRayEpsilon);
        float3 local = sampleCosineHemisphere(directionSample);
        sample.direction = normalize(tangent * local.x + bitangent * local.y + normal * local.z);
        float area = 4.0 * light.halfWidth * light.halfHeight;
        sample.weight = light.color * (light.intensity * area * kPi / selectionPdf);
    } else if (type == kLightDirectional) {
        sample.direction = normalize(light.direction);
        float3x3 frame = buildFrameFromZ(sample.direction);
        float2 disk = sampleDisk(positionSample) * boundsRadius;
        sample.origin = boundsCenter - sample.direction * (2.0 * boundsRadius) +
            frame[0] * disk.x + frame[1] * disk.y;
        float area = kPi * boundsRadius * boundsRadius;
        sample.weight = light.color * (light.intensity * area / selectionPdf);
    } else {
        return false;
    }
    return photonValidSource(sample);
}

/// Select from the same normalized emitter CDF used by NEE and return its probability.
uint photonSelectCdf(float* cdf, uint count, float xi, out float probability) {
    if (count == 0u) {
        probability = 0.0;
        return kPhotonInvalidIndex;
    }
    uint lo = 0u;
    uint hi = count - 1u;
    while (lo < hi) {
        uint mid = (lo + hi) / 2u;
        if (cdf[mid] < xi) lo = mid + 1u;
        else hi = mid;
    }
    probability = lo == 0u ? cdf[0] : cdf[lo] - cdf[lo - 1u];
    if (probability <= 0.0) probability = 1.0 / float(count);
    return lo;
}
