// Shared scene-linear ReLAX composition. Raw HDR/reference images are neither
// read nor written by this entry.

import nrd_contract;

struct NrdComposePush {
    float cameraPositionX;
    float cameraPositionY;
    float cameraPositionZ;
    float exposure;
    float denoisingRange;
    uint unsupportedPolicy;
};
[[vk::push_constant]] NrdComposePush gNrdCompose;

[[vk::binding(13, 0)]] RWTexture2D<float4> gComposedOutput;
[[vk::binding(14, 0)]] RWTexture2D<float4> gNrdDiffuseOutput;
[[vk::binding(15, 0)]] RWTexture2D<float4> gNrdSpecularOutput;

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
    const float3 cameraPosition = float3(gNrdCompose.cameraPositionX, gNrdCompose.cameraPositionY, gNrdCompose.cameraPositionZ);
    const uint errors = validateNrdPhysicalPixel(p, cameraPosition, gNrdCompose.exposure, gNrdCompose.denoisingRange, gNrdCompose.unsupportedPolicy);
    nrdRecordScope(p.scope);
    if (errors != 0u) {
        gComposedOutput[pixel] = 0.0.xxxx;
        nrdStatusError(errors);
        return;
    }

    // NRD does not write out-of-range outputs. Preserve only the explicitly
    // owned source and never read the synthetic/real NRD output slots here.
    if (p.scope == kNrdScopeBackground) {
        gComposedOutput[pixel] = float4(p.background * gNrdCompose.exposure, 0.0);
        return;
    }
    if (p.scope == kNrdScopeUnsupported) {
        // Validation has already enforced explicit preserve; error policy never
        // reaches this branch with a success receipt.
        gComposedOutput[pixel] = float4(p.unsupported * gNrdCompose.exposure, 0.0);
        return;
    }

    const float4 diffuse = RELAX_BackEnd_UnpackRadiance(gNrdDiffuseOutput[pixel]);
    const float4 specular = RELAX_BackEnd_UnpackRadiance(gNrdSpecularOutput[pixel]);
    if (!all(isfinite(diffuse)) || !all(isfinite(specular)) || !nrdNonnegative3(diffuse.xyz) ||
        !nrdNonnegative3(specular.xyz)) {
        gComposedOutput[pixel] = 0.0.xxxx;
        nrdStatusError(kNrdErrorInvalidFilterOutput);
        return;
    }

    float3 diffFactor;
    float3 specFactor;
    nrdMaterialFactors(p, cameraPosition, diffFactor, specFactor);
    if (!nrdValidFactors(diffFactor, specFactor)) {
        gComposedOutput[pixel] = 0.0.xxxx;
        nrdStatusError(kNrdErrorInvalidMaterial);
        return;
    }

    // Direct/direct-ReSTIR lighting and primary EDF stay unfiltered. Secondary
    // EDF remains inside the indirect signal that transported it. Exposure is
    // applied exactly once after material remodulation.
    const float3 composed = gNrdCompose.exposure *
                            (p.unfiltered + p.primaryEmission + diffuse.xyz * diffFactor + specular.xyz * specFactor);
    if (!nrdFinite3(composed)) {
        gComposedOutput[pixel] = 0.0.xxxx;
        nrdStatusError(kNrdErrorInvalidFilterOutput);
        return;
    }
    gComposedOutput[pixel] = float4(composed, 0.0);
}
