import common;
import math;
import medium_walk;
import medium_state;

struct MeasurePush { float4* outputs; };
[[vk::push_constant]] MeasurePush pc;

[shader("compute")]
[numthreads(8, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint mode = id.x;
    if (mode >= 7u) return;
    MediumStack stack;
    clearMediumStack(stack);
    if (mode == 0u) {
        bool emptyPop = mediumStackPop(stack);
        pc.outputs[mode] = float4(float(stack.depth), float(mediumStackInside(stack)), float(emptyPop), 1);
        return;
    }
    MediumState outer = emptyMediumState();
    outer.sigmaT = 1.0.xxx;
    outer.eta = 1.33;
    MediumState inner = emptyMediumState();
    inner.sigmaT = 2.0.xxx;
    inner.eta = 1.52;
    if (mode == 1u || mode == 2u) {
        bool first = mediumStackPush(stack, outer);
        bool second = mediumStackPush(stack, inner);
        if (mode == 1u) {
            bool overflow = mediumStackPush(stack, outer);
            pc.outputs[mode] = float4(float(stack.depth), stack.current.sigmaT.x, stack.outer.sigmaT.x,
                float(first && second && !overflow));
            return;
        }
        bool innerPop = mediumStackPop(stack);
        float depthAfterInner = float(stack.depth);
        float restored = stack.current.sigmaT.x;
        bool outerPop = mediumStackPop(stack);
        pc.outputs[mode] = float4(depthAfterInner, restored,
            float(first && second && innerPop && outerPop && !mediumStackInside(stack)), 1);
        return;
    }
    if (mode == 6u) {
        bool first = mediumStackPushInstance(stack, outer, 10u);
        bool second = mediumStackPushInstance(stack, inner, 20u);
        bool removedOuter = mediumStackRemoveInstance(stack, 10u);
        float depthAfterOuter = float(stack.depth);
        float retainedInner = stack.current.sigmaT.x;
        bool removedInner = mediumStackRemoveInstance(stack, 20u);
        pc.outputs[mode] = float4(depthAfterOuter, retainedInner,
            float(first && second && removedOuter && removedInner && !mediumStackInside(stack)), 1);
        return;
    }
    float angle = mode == 5u ? 1.308996939 : 0.0; // 75 degrees for nested TIR
    float3 rayDir = float3(sin(angle), 0, cos(angle));
    float3 throughput = 1.0.xxx, outOrigin, outDir;
    RngState rng = makeRngState(123u, 0u);
    bool importance = mode == 4u;
    float innerEta = mode == 5u ? 1.5 : 1.52;
    float outerEta = mode == 5u ? 1.4 : 1.33;
    bool exited = mediumResolveExit(throughput, rng, innerEta, rayDir, float3(0, 0, 1),
        0.0.xxx, outOrigin, outDir, importance, outerEta);
    pc.outputs[mode] = float4(throughput.x, float(exited), outDir.z, 1);
}
