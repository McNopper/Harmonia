// Shared physical-input validation for NRD packing and composition. Renderers
// supply real data; this module never invents production guides or signals.

#include "NRD.hlsli"

[[vk::binding(0, 0)]] RWTexture2D<float4> gNrdPhysicalNormalRoughness;
[[vk::binding(1, 0)]] RWTexture2D<float4> gNrdPhysicalViewZMotion;
[[vk::binding(2, 0)]] RWTexture2D<float4> gNrdPhysicalWorldPosition;
[[vk::binding(3, 0)]] RWTexture2D<float4> gNrdPhysicalAlbedo;
[[vk::binding(4, 0)]] RWTexture2D<float4> gNrdPhysicalRf0;
[[vk::binding(5, 0)]] RWTexture2D<float4> gNrdPhysicalDiffuse;
[[vk::binding(6, 0)]] RWTexture2D<float4> gNrdPhysicalSpecular;
[[vk::binding(7, 0)]] RWTexture2D<float4> gNrdPhysicalPrimaryEmission;
[[vk::binding(8, 0)]] RWTexture2D<float4> gNrdPhysicalUnfiltered;
[[vk::binding(9, 0)]] RWTexture2D<float4> gNrdPhysicalBackground;
[[vk::binding(10, 0)]] RWTexture2D<float4> gNrdPhysicalUnsupported;
[[vk::binding(11, 0)]] RWTexture2D<uint> gNrdPhysicalScopeCoverage;
[[vk::binding(12, 0)]] RWStructuredBuffer<uint> gNrdStatus;

static const uint kNrdScopeSupported = 0u;
static const uint kNrdScopeBackground = 1u;
static const uint kNrdScopeUnsupported = 2u;
static const uint kNrdCoverageNone = 0u;
static const uint kNrdCoverageRealPath = 1u;
static const uint kNrdCoverageSkippedLobe = 2u;
static const uint kNrdPolicyError = 0u;
static const uint kNrdPolicyPreserve = 1u;

static const uint kNrdErrorInvalidFrame = 1u << 0u;
static const uint kNrdErrorInvalidScope = 1u << 1u;
static const uint kNrdErrorInvalidNormal = 1u << 2u;
static const uint kNrdErrorInvalidRoughness = 1u << 3u;
static const uint kNrdErrorInvalidViewZ = 1u << 4u;
static const uint kNrdErrorInvalidMotion = 1u << 5u;
static const uint kNrdErrorInvalidMaterial = 1u << 6u;
static const uint kNrdErrorInvalidSignal = 1u << 7u;
static const uint kNrdErrorInvalidOwnership = 1u << 8u;
static const uint kNrdErrorUnsupportedTransport = 1u << 9u;
static const uint kNrdErrorInvalidFilterOutput = 1u << 10u;
static const uint kNrdErrorPackingRange = 1u << 11u;

struct NrdPhysicalPixel {
    float3 signedWorldNormal;
    float linearRoughness;
    float viewZ;
    float3 motion;
    float3 worldPosition;
    float3 albedo;
    float3 rf0;
    float3 diffuseRadiance;
    float diffuseHitDistance;
    uint diffuseCoverage;
    float3 specularRadiance;
    float specularHitDistance;
    uint specularCoverage;
    float3 primaryEmission;
    float3 unfiltered;
    float3 background;
    float3 unsupported;
    uint scope;
    uint materialId;
};

NrdPhysicalPixel loadNrdPhysicalPixel(uint2 pixel) {
    NrdPhysicalPixel p;
    const float4 normal = gNrdPhysicalNormalRoughness[pixel];
    p.signedWorldNormal = normal.xyz;
    p.linearRoughness = normal.w;
    const float4 viewMotion = gNrdPhysicalViewZMotion[pixel];
    p.viewZ = viewMotion.x;
    p.motion = viewMotion.yzw;
    p.worldPosition = gNrdPhysicalWorldPosition[pixel].xyz;
    p.albedo = gNrdPhysicalAlbedo[pixel].xyz;
    p.rf0 = gNrdPhysicalRf0[pixel].xyz;
    const float4 diffuse = gNrdPhysicalDiffuse[pixel];
    p.diffuseRadiance = diffuse.xyz;
    p.diffuseHitDistance = diffuse.w;
    const float4 specular = gNrdPhysicalSpecular[pixel];
    p.specularRadiance = specular.xyz;
    p.specularHitDistance = specular.w;
    p.primaryEmission = gNrdPhysicalPrimaryEmission[pixel].xyz;
    p.unfiltered = gNrdPhysicalUnfiltered[pixel].xyz;
    p.background = gNrdPhysicalBackground[pixel].xyz;
    p.unsupported = gNrdPhysicalUnsupported[pixel].xyz;
    const uint packed = gNrdPhysicalScopeCoverage[pixel];
    p.scope = packed & 0xffu;
    p.diffuseCoverage = (packed >> 8u) & 0xfu;
    p.specularCoverage = (packed >> 12u) & 0xfu;
    p.materialId = (packed >> 16u) & 0x3u;
    return p;
}

bool nrdFinite3(float3 value) { return all(isfinite(value)); }
bool nrdNonnegative3(float3 value) { return all(value >= 0.0.xxx); }
bool nrdUnit3(float3 value) { return nrdNonnegative3(value) && all(value <= 1.0.xxx); }
bool nrdZero3(float3 value) { return all(value == 0.0.xxx); }

bool nrdValidSignal(float3 radiance, float hitDistance, uint coverage) {
    const bool validCoverage = coverage == kNrdCoverageNone || coverage == kNrdCoverageRealPath || coverage == kNrdCoverageSkippedLobe;
    if (!validCoverage || !nrdFinite3(radiance) || !nrdNonnegative3(radiance) || !isfinite(hitDistance) ||
        hitDistance < 0.0 || hitDistance > 65504.0) {
        return false;
    }
    if (coverage != kNrdCoverageRealPath && (!nrdZero3(radiance) || hitDistance != 0.0)) {
        return false;
    }
    return true;
}

bool nrdEmptySignal(float3 radiance, float hitDistance, uint coverage) {
    return coverage == kNrdCoverageNone && nrdZero3(radiance) && hitDistance == 0.0;
}

uint validateNrdPhysicalPixel(NrdPhysicalPixel p, float3 cameraPosition, float exposure, float range, uint policy) {
    const bool validPolicy = policy == kNrdPolicyError || policy == kNrdPolicyPreserve;
    if (!nrdFinite3(cameraPosition) || !isfinite(exposure) || exposure <= 0.0 || !isfinite(range) || range <= 0.0 ||
        !validPolicy) {
        return kNrdErrorInvalidFrame;
    }
    if (p.scope != kNrdScopeSupported && p.scope != kNrdScopeBackground && p.scope != kNrdScopeUnsupported) {
        return kNrdErrorInvalidScope;
    }

    uint errors = 0u;
    const bool supported = p.scope == kNrdScopeSupported;
    if (!nrdFinite3(p.signedWorldNormal) || (supported && abs(length(p.signedWorldNormal) - 1.0) > 1.0e-3)) {
        errors |= kNrdErrorInvalidNormal;
    }
    if (!isfinite(p.linearRoughness) || (supported && (p.linearRoughness < 0.0 || p.linearRoughness > 1.0))) {
        errors |= kNrdErrorInvalidRoughness;
    }
    const float absoluteViewZ = abs(p.viewZ);
    const bool validViewZ = isfinite(p.viewZ) && (supported ? absoluteViewZ < range : absoluteViewZ >= range);
    if (!validViewZ) {
        errors |= kNrdErrorInvalidViewZ;
    }
    if (!nrdFinite3(p.motion)) {
        errors |= kNrdErrorInvalidMotion;
    }

    const float3 viewDirection = cameraPosition - p.worldPosition;
    if (!nrdFinite3(p.worldPosition) || !nrdFinite3(p.albedo) || !nrdFinite3(p.rf0) ||
        (supported && (!nrdUnit3(p.albedo) || !nrdUnit3(p.rf0) || p.materialId > 3u || length(viewDirection) <= 1.0e-12))) {
        errors |= kNrdErrorInvalidMaterial;
    }
    if (!nrdValidSignal(p.diffuseRadiance, p.diffuseHitDistance, p.diffuseCoverage) ||
        !nrdValidSignal(p.specularRadiance, p.specularHitDistance, p.specularCoverage) ||
        (!supported && (!nrdEmptySignal(p.diffuseRadiance, p.diffuseHitDistance, p.diffuseCoverage) ||
                        !nrdEmptySignal(p.specularRadiance, p.specularHitDistance, p.specularCoverage)))) {
        errors |= kNrdErrorInvalidSignal;
    }

    if (!nrdFinite3(p.primaryEmission) || !nrdFinite3(p.unfiltered) || !nrdFinite3(p.background) ||
        !nrdFinite3(p.unsupported) || !nrdNonnegative3(p.primaryEmission) || !nrdNonnegative3(p.unfiltered) ||
        !nrdNonnegative3(p.background) || !nrdNonnegative3(p.unsupported)) {
        errors |= kNrdErrorInvalidOwnership;
    }
    if ((supported && (!nrdZero3(p.background) || !nrdZero3(p.unsupported))) ||
        (p.scope == kNrdScopeBackground &&
         (!nrdZero3(p.primaryEmission) || !nrdZero3(p.unfiltered) || !nrdZero3(p.unsupported))) ||
        (p.scope == kNrdScopeUnsupported &&
         (!nrdZero3(p.primaryEmission) || !nrdZero3(p.unfiltered) || !nrdZero3(p.background)))) {
        errors |= kNrdErrorInvalidOwnership;
    }
    if (p.scope == kNrdScopeUnsupported && policy == kNrdPolicyError) {
        errors |= kNrdErrorUnsupportedTransport;
    }
    return errors;
}

void nrdStatusError(uint errors) {
    if (errors != 0u) {
        uint ignored;
        InterlockedOr(gNrdStatus[0], errors, ignored);
    }
}

void nrdRecordScope(uint scope) {
    uint index = 0u;
    if (scope == kNrdScopeSupported) {
        index = 1u;
    } else if (scope == kNrdScopeBackground) {
        index = 2u;
    } else if (scope == kNrdScopeUnsupported) {
        index = 3u;
    } else {
        return;
    }
    uint ignored;
    InterlockedAdd(gNrdStatus[index], 1u, ignored);
}

float3 nrdViewDirection(float3 cameraPosition, float3 worldPosition) {
    return normalize(cameraPosition - worldPosition);
}

void nrdMaterialFactors(NrdPhysicalPixel p, float3 cameraPosition, out float3 diffFactor, out float3 specFactor) {
    NRD_MaterialFactors(p.signedWorldNormal,
                        nrdViewDirection(cameraPosition, p.worldPosition),
                        p.albedo,
                        p.rf0,
                        p.linearRoughness,
                        diffFactor,
                        specFactor);
}

bool nrdValidFactors(float3 diffFactor, float3 specFactor) {
    return nrdFinite3(diffFactor) && nrdFinite3(specFactor) && all(diffFactor > 0.0.xxx) && all(specFactor > 0.0.xxx);
}

bool nrdSafeDemodulated(float3 radiance) {
    return nrdFinite3(radiance) && nrdNonnegative3(radiance) && all(radiance <= 250.0.xxx);
}
