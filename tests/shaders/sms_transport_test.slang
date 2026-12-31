import common;
import math;
import bsdf;
import sms_transport;
import medium_walk;
struct Probe { float4 settings; uint4 modes; };
struct ProbePush { Probe* inputs; float4* outputs; uint count, pad; };
[[vk::push_constant]] ProbePush pc;

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.count) return;
    Probe input = pc.inputs[id.x];
    if (input.modes.x == 3u) {
        float3 prefix = 0.2.xxx;
        if (input.modes.y != 0u) prefix *= exp(-0.6);
        bool indexMatched = input.modes.z != 0u;
        float eta = indexMatched ? 1.0 : 2.0 / 3.0;
        float geometric = indexMatched ? 0.25 : 0.16;
        float3 value = smsVolumeSingleBoundaryRadiance(prefix, 1.0, 0.5,
            0.3.xxx, 1.0, 1.0, eta, geometric, 7.0.xxx);
        pc.outputs[id.x] = float4(value, 0.0);
        return;
    }
    if (input.modes.x == 4u) {
        float response = smsVolumeExitResponse(input.settings.y, 2.0 / 3.0);
        pc.outputs[id.x] = float4(response, 0, 0, 0);
        return;
    }
    GpuMaterial mat = {};
    mat.baseColorWeight = float4(1,1,1,input.settings.x);
    mat.specularColorWeight = float4(1,1,1,1);
    mat.specularRoughAnisoIor = float4(0,0,1.5,0);
    mat.transmissionColorWeight = float4(1,1,1,1);
    // Every map slot unbound: a zero-initialized GpuMaterial binds texture 0 in the slots 16-40,
    // and any bound slot makes a caster textured (smsUntexturedOpaqueCaster reads all twelve groups).
    unbindAllTextureSlots(mat);
    mat.opacityFlagsPad = float4(1,input.modes.x == 1u ? 3.0 : 2.0,0,0);
    if (input.modes.x == 6u) {
        // Shared smooth-glass ownership boundary: settings.z is roughness around r^4=2e-10.
        mat.specularRoughAnisoIor.x = input.settings.z;
        const float3 n = float3(0,0,1), t = float3(1,0,0), b = float3(0,1,0);
        RngState rng = makeRngState(123u,0u);
        const BSDFSample sampled = sampleBSDF(mat,n,n,t,b,n,t,b,false,rng);
        pc.outputs[id.x] = float4(smsSmoothGlass(mat) ? 1.0 : 0.0,
            isDeltaTransmission(mat) ? 1.0 : 0.0, sampled.isDelta ? 1.0 : 0.0, smsGlassEta(mat));
        return;
    }
    if (input.modes.x == 7u) {
        // modes.y = the map slot a texture is bound to (41 or more: none, the bind is ignored).
        bindTextureSlot(mat, input.modes.y, 0u);
        pc.outputs[id.x] = float4(smsUntexturedOpaqueCaster(mat) ? 1.0 : 0.0,
            smsSmoothGlass(mat) ? 1.0 : 0.0, hasAnyTextureSlot(mat) ? 1.0 : 0.0, 0.0);
        return;
    }
    if (input.modes.x == 5u) {
        if (input.modes.y != 0u) {
            mat.opacityFlagsPad.y = 0.0;
            mat.transmissionColorWeight.w = 0.0;
            mat.subsurfaceColorWeight = float4(.8,.7,.6,1);
            mat.subsurfaceRadiusScale = float4(.5,.5,.5,.1);
            if (input.modes.y == 2u) mat.coatColorWeight.w = 0.5;
        } else {
            mat.transmissionParams.x = 1.0;
            mat.transmissionScatter.xyz = 0.1.xxx;
        }
        if (input.modes.w != 0u) mat.textureIndices.x = 0u;
        MediumState state;
        bool hasMedium, valid;
        mediumParametersForMaterial(mat, hasMedium, valid, state);
        float3 sigmaT = state.sigmaT;
        if (input.modes.z != 0u) sigmaT.x *= 1.01;
        bool supported = smsVolumeBoundarySupported(mat, sigmaT, state.eta);
        pc.outputs[id.x] = float4(supported ? 1.0 : 0.0,state.eta,hasMedium ? 1.0 : 0.0,0.0);
        return;
    }
    if (input.modes.z != 0u) {
        mat.transmissionParams.x = input.settings.z;
        mat.transmissionColorWeight.xyz = float3(.6,.8,.9);
        if (input.modes.w != 0u) mat.transmissionScatter.xyz = .1.xxx;
    }
    if (input.modes.x == 2u) {
        mat.emissionColorLum = float4(1,1,1,1);
        GpuEmissiveTriangle light = {};
        light.v0_area = float4(0,0,0,input.settings.x);
        light.edge1_emitR = float4(2,0,0,1);
        light.edge2_emitG = float4(0,1,0,1);
        light.normal_emitB = float4(0,0,1,1);
        float mass = smsEmitterSelectionMass(input.settings.w,input.settings.z);
        bool eligible = smsProposableEmitter(light,mat,mass);
        pc.outputs[id.x] = float4(eligible ? 1.0 : 0.0,mass,
            eligible ? mass/smsEmitterArea(light) : 0.0,0.0);
        return;
    }
    float c = input.settings.y;
    float3 wo = float3(sqrt(max(0.0,1.0-c*c)),0,c);
    float3 n = float3(0,0,1), t = float3(1,0,0), b = float3(0,1,0);
    RngState rng = makeRngState(123u,0u);
    BSDFSample sampled = sampleBSDF(mat,wo,n,t,b,n,t,b,false,rng);
    float3 response = smsDeltaResponse(mat,wo,n,input.modes.y,1.5);
    pc.outputs[id.x] = float4(smsReflectionCaster(mat) ? 1.0 : 0.0,
        response.y,sampled.weight.y,sampled.pdf);
}
