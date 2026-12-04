import sms_solver;

struct ThreeRootInput {
    float4 receiverTolerance;
    uint4 modes;
};
struct ThreeRootPush { ThreeRootInput* inputs; uint4* outputs; uint count, pad; };
[[vk::push_constant]] ThreeRootPush pc;

SmsManifoldVertex threeRootVertex(float3 position, uint i) {
    SmsManifoldVertex v = (SmsManifoldVertex)0;
    v.position = position;
    v.normal = v.geoNormal = float3(0, 0, 1);
    v.dpdu = float3(1, 0, 0);
    v.dpdv = float3(0, 1, 0);
    v.dndu = v.dndv = 0.0.xxx;
    v.etaTOverI = 1.5;
    v.event = kSmsTransmission;
    v.objectKey = uint2(7u, i);
    return v;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.count) return;
    ThreeRootInput input = pc.inputs[id.x];
    SmsManifoldVertex a[3], b[3];
    for (uint i = 0u; i < 3u; ++i) {
        float3 position = float3(0.03 * float(i + 1u), -0.02 * float(i), -0.4 * float(i));
        a[i] = threeRootVertex(position, i);
        b[i] = a[i];
    }
    uint mode = input.modes.x;
    if (mode == 2u) b[0].position.x += 1.0e-5;       // within direction tolerance
    if (mode == 3u) b[0].position.x += 0.1;          // distinct first segment
    if (mode == 4u) b[2].position.y += 0.1;          // distinct later segment
    if (mode == 5u) b[0].objectKey.x += 1u;
    if (mode == 6u) b[1].objectKey.y += 1u;
    if (mode == 7u) b[2].event = kSmsReflection;
    if (mode == 8u) b[1].etaTOverI += 0.1;
    if (mode == 9u) b[0].position.x = asfloat(0x7FC00000u);
    if (mode == 10u) b[0].position = input.receiverTolerance.xyz; // zero-length first segment
    bool same = sameSmsRootThree(input.receiverTolerance.xyz, a, b, input.receiverTolerance.w);
    pc.outputs[id.x] = uint4(same ? 1u : 0u, 0, 0, 0);
}
