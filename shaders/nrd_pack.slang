// Real shared NRD packing entry. No non-finite input is sanitized into a valid
// signal; validation/status reaches the host after GPU retirement.

import nrd_contract;

struct NrdPackPush {
    float cameraPositionX;
    float cameraPositionY;
    float cameraPositionZ;
    float exposure;
    float denoisingRange;
    uint unsupportedPolicy;
};
[[vk::push_constant]] NrdPackPush gNrdPack;

[[vk::binding(13, 0)]] RWTexture2D<float4> gPackedNormalRoughness;
[[vk::binding(14, 0)]] RWTexture2D<float4> gPackedMotion;
[[vk::binding(15, 0)]] RWTexture2D<float> gPackedViewZ;
[[vk::binding(16, 0)]] RWTexture2D<float4> gPackedDiffuse;
[[vk::binding(17, 0)]] RWTexture2D<float4> gPackedSpecular;

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID) {
    const uint2 pixel = dispatchThreadID.xy;
    uint width;
    uint height;
    gNrdPhysicalNormalRoughness.GetDimensions(width, height);
    if (pixel.x >= width || pixel.y >= height) {
        return;
    }

    const NrdPhysicalPixel p = loadNrdPhysicalPixel(pixel);
    const float3 cameraPosition = float3(gNrdPack.cameraPositionX, gNrdPack.cameraPositionY, gNrdPack.cameraPositionZ);
    uint errors = validateNrdPhysicalPixel(p, cameraPosition, gNrdPack.exposure, gNrdPack.denoisingRange, gNrdPack.unsupportedPolicy);
    nrdRecordScope(p.scope);

    // Non-supported pixels are fully initialized and skipped by out-of-range
    // viewZ. Invalid input gets an out-of-range sentinel and a host error.
    if (errors != 0u || p.scope != kNrdScopeSupported) {
        gPackedNormalRoughness[pixel] = 0.0.xxxx;
        gPackedMotion[pixel] = 0.0.xxxx;
        gPackedViewZ[pixel] = errors != 0u ? gNrdPack.denoisingRange : p.viewZ;
        gPackedDiffuse[pixel] = 0.0.xxxx;
        gPackedSpecular[pixel] = 0.0.xxxx;
        nrdStatusError(errors);
        return;
    }

    float3 diffFactor;
    float3 specFactor;
    nrdMaterialFactors(p, cameraPosition, diffFactor, specFactor);
    if (!nrdValidFactors(diffFactor, specFactor)) {
        errors |= kNrdErrorInvalidMaterial;
    }
    const float3 demodDiffuse = p.diffuseRadiance / diffFactor;
    const float3 demodSpecular = p.specularRadiance / specFactor;
    if (!nrdSafeDemodulated(demodDiffuse) || !nrdSafeDemodulated(demodSpecular)) {
        errors |= kNrdErrorPackingRange;
    }
    if (errors != 0u) {
        gPackedNormalRoughness[pixel] = 0.0.xxxx;
        gPackedMotion[pixel] = 0.0.xxxx;
        gPackedViewZ[pixel] = gNrdPack.denoisingRange;
        gPackedDiffuse[pixel] = 0.0.xxxx;
        gPackedSpecular[pixel] = 0.0.xxxx;
        nrdStatusError(errors);
        return;
    }

    gPackedNormalRoughness[pixel] = NRD_FrontEnd_PackNormalAndRoughness(p.signedWorldNormal, p.linearRoughness, float(p.materialId));
    gPackedMotion[pixel] = float4(p.motion, 0.0);
    gPackedViewZ[pixel] = p.viewZ;
    // Validation above is the error path; do not let NRD's optional sanitizer
    // conceal invalid input or clamp the production signal.
    gPackedDiffuse[pixel] = RELAX_FrontEnd_PackRadianceAndHitDist(demodDiffuse, p.diffuseHitDistance, false);
    gPackedSpecular[pixel] = RELAX_FrontEnd_PackRadianceAndHitDist(demodSpecular, p.specularHitDistance, false);
}
