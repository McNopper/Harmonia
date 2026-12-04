// Supported transport domain, shared by SMS proposal and ordinary-PT ownership.
// This is deliberately not equivalent to BSDFSample.isDelta (dispersion and
// medium-entry conventions also use that flag). Never classify by solve success.
import common;
import math;
import bsdf;
import medium_walk;
__exported import sms_solver;

bool smsUntexturedOpaqueCaster(GpuMaterial mat) {
    return mat.opacityFlagsPad.x == 1.0 && all(mat.textureIndices == kNoTexture.xxxx) &&
        all(mat.textureIndices2 == kNoTexture.xxxx) && all(mat.textureIndices3 == kNoTexture.xxxx) &&
        all(mat.textureIndices4 == kNoTexture.xxxx);
}

bool smsNonEmissive(GpuMaterial mat) {
    return mat.emissionColorLum.w <= 0.0 || all(mat.emissionColorLum.xyz <= 0.0.xxx);
}

bool smsEmitterMaterial(GpuMaterial mat) {
    return smsUntexturedOpaqueCaster(mat) && mat.coatColorWeight.w == 0.0 && !smsNonEmissive(mat);
}

float smsEmitterSelectionMass(float current, float previous) {
    if (!isfinite(current) || !isfinite(previous) || previous < 0.0 || current > 1.0 || current <= previous) return 0.0;
    return current - previous;
}

float smsEmitterArea(GpuEmissiveTriangle light) {
    return light.kind_pad.x == kEmissiveTriangle ? light.v0_area.w :
        4.0*kPi*light.v0_area.w*light.v0_area.w;
}

bool smsProposableEmitter(GpuEmissiveTriangle light, GpuMaterial mat, float mass) {
    float area = smsEmitterArea(light);
    float pdf = mass / area;
    return light.kind_pad.x <= kEmissiveSphere && smsEmitterMaterial(mat) &&
        mass > 0.0 && isfinite(mass) && area > 0.0 && isfinite(area) && pdf > 0.0 && isfinite(pdf);
}

bool smsLegacyMirror(GpuMaterial mat) {
    return smsUntexturedOpaqueCaster(mat) && smsNonEmissive(mat) && uint(mat.opacityFlagsPad.y) == 3u;
}

bool smsPureAbsorption(GpuMaterial mat) {
    return mat.transmissionParams.x > 1.0e-4 && all(mat.transmissionScatter.xyz == 0.0.xxx);
}

bool smsSmoothGlass(GpuMaterial mat) {
    return smsUntexturedOpaqueCaster(mat) && smsNonEmissive(mat) && uint(mat.opacityFlagsPad.y) == 2u &&
        mat.specularRoughAnisoIor.x < kSmoothDielectricRoughness && mat.transmissionParams.z <= 0.0 &&
        mat.opacityFlagsPad.w <= 0.5 && mat.baseColorWeight.w >= 1.0e-6 &&
        mat.coatColorWeight.w == 0.0 && mat.fuzzColorWeight.w == 0.0 &&
        (mat.transmissionParams.x <= 1.0e-4 || smsPureAbsorption(mat)) && smsGlassEta(mat) > 1.0;
}

bool smsReflectionCaster(GpuMaterial mat) { return smsLegacyMirror(mat) || smsSmoothGlass(mat); }

bool smsOpaqueReceiver(GpuMaterial mat) {
    return mat.opacityFlagsPad.x == 1.0 && uint(mat.opacityFlagsPad.y) != 3u &&
        uint(mat.opacityFlagsPad.y) != 2u && mat.transmissionColorWeight.w == 0.0 &&
        mat.subsurfaceColorWeight.w == 0.0 && smsNonEmissive(mat);
}

float smsGlassEta(GpuMaterial mat) {
    return openpbrModulatedEta(max(mat.specularRoughAnisoIor.z, 1.01),
        max(mat.specularColorWeight.w, 0.0), max(mat.coatRoughAnisoIorDark.z, 1.01),
        saturate(mat.coatColorWeight.w));
}

float3 smsDeltaResponse(GpuMaterial mat, float3 wo, float3 normal, uint event, float etaTOverI) {
    // Exactly sampleBSDF's pre-lobe zero-event support, not a new optical cutoff.
    bool mediumExit = event == kSmsTransmission && etaTOverI < 1.0 && smsPureAbsorption(mat);
    if (!mediumExit && abs(dot(wo, normal)) <= kBsdfGrazingCosine) return 0.0.xxx;
    if (smsLegacyMirror(mat)) return saturate3(mat.baseColorWeight.xyz + mat.specularColorWeight.xyz);
    if (!smsSmoothGlass(mat)) return 0.0.xxx;
    float eta = event == kSmsReflection ? smsGlassEta(mat) : etaTOverI;
    float F = fresnelDielectric(abs(dot(normal,wo)), eta);
    float3 tint = mat.transmissionParams.x > 1.0e-4 ? 1.0.xxx : saturate3(mat.transmissionColorWeight.xyz);
    return event == kSmsReflection ? F.xxx : (1.0 - F) * transmissionRadianceScale(eta) * tint;
}

bool smsVolumeBoundarySupported(GpuMaterial mat, float3 sigmaT, float eta) {
    // This exact predicate is shared by PT emitter ownership and compute projection.
    // Albedo/g belong to the collision prefix; extinction/eta own boundary transport.
    if (!smsUntexturedOpaqueCaster(mat) || !smsNonEmissive(mat) ||
        mat.subsurfaceColorWeight.w <= 0.0 || mat.transmissionColorWeight.w > 0.0 ||
        mat.coatColorWeight.w != 0.0 || mat.fuzzColorWeight.w != 0.0 || mat.opacityFlagsPad.w > 0.5)
        return false;
    MediumState state;
    bool hasMedium, supported;
    return mediumParametersForMaterial(mat, hasMedium, supported, state) && hasMedium && supported &&
        all(state.sigmaT == sigmaT) && state.eta == eta;
}

float smsVolumeExitResponse(float cosI, float etaTOverI) {
    // Unlike the legacy air-relative wrapper, this explicit form handles a real
    // interior->exterior crossing without inventing TIR for a valid exit.
    float F = fresnelDielectricBetween(cosI, 1.0 / etaTOverI, 1.0);
    return (1.0 - F) * transmissionRadianceScale(etaTOverI);
}

// One already-solved non-grazing volume connection. collisionPrefix owns the
// camera distance sampling and sigma_s exactly once; cosForward is measured from
// the incident photon travel direction to the camera continuation. LeOverPdf is
// emitted radiance divided by the emitter area-selection density.
float3 smsVolumeSingleBoundaryRadiance(float3 collisionPrefix, float cosForward, float g,
    float3 sigmaT, float distance, float cosBoundary, float etaTOverI,
    float geometric, float3 LeOverPdf) {
    float phase = evalHenyeyGreenstein(cosForward, g);
    float response = smsVolumeExitResponse(cosBoundary, etaTOverI);
    float3 transmittance = exp(-max(sigmaT, 1.0e-6.xxx) * distance);
    return collisionPrefix * phase * response * transmittance * geometric * LeOverPdf;
}
