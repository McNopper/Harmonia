import common;
import sms_solver;

struct ThreeInput {
    float4 receiver;
    float4 light;
    float4 seed;
    float4 distances; // receiver->plane0, plane gaps, plane2->light
    float4 etas;      // etaTOverI at the three transmission vertices
};
struct ThreeOutput { float4 root0, root1, root2, meta; };
struct ThreePush { ThreeInput* inputs; ThreeOutput* outputs; uint count, pad; };
[[vk::push_constant]] ThreePush pc;

// Analytic fixed-topology projector. Known plane frames isolate the shared 6x6
// solver and Jacobian from BVH/reconstruction behavior; production scene projection
// remains a separate integration test responsibility.
struct PlaneProjector : ISmsProjectorThree {
    uint calls;
    uint fault;
    bool tracePlane(float3 origin, float3 direction, SmsManifoldVertex reference,
        out SmsManifoldVertex vertex) {
        vertex = reference;
        float t = (reference.position.z - origin.z) / direction.z;
        if (!(t > kMediumEpsilon) || !isfinite(t)) return false;
        vertex.position = origin + direction * t;
        return true;
    }
    [mutating]
    bool project(float3 receiver, float3 proposedFirst, SmsManifoldVertex reference[3],
        uint count, out SmsManifoldVertex projected[3]) {
        ++calls;
        for (uint i = 0u; i < 3u; ++i) projected[i] = reference[i];
        if (count != 3u) return false;
        float3 edge = proposedFirst - receiver;
        if (!(dot(edge, edge) > 0.0)) return false;
        if (!tracePlane(receiver, normalize(edge), reference[0], projected[0])) return false;
        for (uint i = 1u; i < 3u; ++i) {
            float3 previous = i == 1u ? receiver : projected[i - 2u].position;
            float3 wo = normalize(previous - projected[i - 1u].position);
            float3 n = projected[i - 1u].normal;
            if (dot(n, wo) < 0.0) n = -n;
            // Review control: valid initial projection, then force a subsequent
            // proposal into TIR. The solver must reject it, not reflect or accept.
            if (fault == 2u && calls > 1u && i == 1u) n = float3(0, 1, 0);
            float3 wi;
            float weight;
            if (!smsDeltaInterface(wo, n, kSmsTransmission,
                1.0 / projected[i - 1u].etaTOverI, wi, weight)) return false;
            if (!tracePlane(projected[i - 1u].position, wi, reference[i], projected[i])) return false;
        }
        // A valid initial projection followed by corrupted object identity must
        // fail the solver's fixed-topology check during line search.
        if (fault == 1u && calls > 1u) projected[0].objectKey.x += 1u;
        return true;
    }
};

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.count) return;
    ThreeInput input = pc.inputs[id.x];
    SmsManifoldVertex reference[3];
    float planeZ = 0.0;
    for (uint i = 0u; i < 3u; ++i) {
        if (i > 0u) planeZ -= input.distances[i];
        reference[i].position = float3(i == 0u ? input.seed.x : 0.0,
            i == 0u ? input.seed.y : 0.0, planeZ);
        reference[i].normal = reference[i].geoNormal = float3(0, 0, 1);
        reference[i].dpdu = float3(1, 0, 0);
        reference[i].dpdv = float3(0, 1, 0);
        reference[i].dndu = reference[i].dndv = 0.0.xxx;
        reference[i].event = kSmsTransmission;
        reference[i].etaTOverI = input.etas[i];
        reference[i].objectKey = uint2(7u, i);
    }
    PlaneProjector projector;
    projector.calls = 0u;
    projector.fault = uint(input.etas.w);
    SmsManifoldVertex vertices[3];
    for (uint i = 0u; i < 3u; ++i) vertices[i] = reference[i];
    bool success = projector.project(input.receiver.xyz, input.seed.xyz, reference, 3u, vertices);
    if (success) success = solveSmsManifoldThree(projector, input.receiver.xyz, input.light.xyz,
        vertices, 48u, 1.0e-5);
    float geometric = 0.0, residual = 0.0;
    if (success) success = smsGeometricTermThree(input.receiver.xyz, vertices, input.light.xyz,
        float3(1, 0, 0), float3(0, 1, 0), geometric);
    if (success) success = smsManifoldResidualThree(input.receiver.xyz, vertices, input.light.xyz, residual);
    ThreeOutput output;
    output.root0 = float4(vertices[0].position, 0.0);
    output.root1 = float4(vertices[1].position, 0.0);
    output.root2 = float4(vertices[2].position, 0.0);
    output.meta = float4(geometric, residual, success ? 1.0 : 0.0, float(projector.calls));
    pc.outputs[id.x] = output;
}
