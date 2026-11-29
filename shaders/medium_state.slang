// Renderer-neutral two-level participating-medium state.
// The current medium is the innermost. A second level preserves the outer medium across an inner
// exit. Deeper or non-nested overlap is rejected rather than silently reordered.
struct MediumState {
    float3 sigmaT;
    float g;
    float3 albedo;
    float eta;
};

struct MediumStack {
    MediumState current;
    MediumState outer;
    uint depth;
    uint2 instanceIndices;
    uint _pad;
};

MediumState emptyMediumState() {
    MediumState state;
    state.sigmaT = 0.0.xxx;
    state.albedo = 0.0.xxx;
    state.g = 0.0;
    state.eta = 1.0;
    return state;
}

void clearMediumStack(inout MediumStack stack) {
    stack.current = emptyMediumState();
    stack.outer = emptyMediumState();
    stack.depth = 0u;
    stack.instanceIndices = uint2(0xFFFFFFFFu);
    stack._pad = 0u;
}

bool mediumStackInside(const MediumStack stack) {
    return stack.depth != 0u;
}

bool mediumStackPushInstance(inout MediumStack stack, MediumState entered, uint instanceIndex) {
    if (stack.depth == 0u) {
        stack.current = entered;
        stack.instanceIndices.x = instanceIndex;
        stack.depth = 1u;
        return true;
    }
    if (stack.depth == 1u) {
        stack.outer = stack.current;
        stack.instanceIndices = uint2(instanceIndex, stack.instanceIndices.x);
        stack.current = entered;
        stack.depth = 2u;
        return true;
    }
    return false;
}

bool mediumStackPush(inout MediumStack stack, MediumState entered) {
    return mediumStackPushInstance(stack, entered, 0xFFFFFFFFu);
}

bool mediumStackPop(inout MediumStack stack) {
    if (stack.depth == 2u) {
        stack.current = stack.outer;
        stack.instanceIndices = uint2(stack.instanceIndices.y, 0xFFFFFFFFu);
        stack.outer = emptyMediumState();
        stack.depth = 1u;
        return true;
    }
    if (stack.depth == 1u) {
        stack.current = emptyMediumState();
        stack.instanceIndices.x = 0xFFFFFFFFu;
        stack.depth = 0u;
        return true;
    }
    return false;
}

/// Remove a particular instance, including an outer level exited before the inner one.
bool mediumStackRemoveInstance(inout MediumStack stack, uint instanceIndex) {
    if (stack.depth == 0u) return false;
    if (stack.depth == 1u) {
        return stack.instanceIndices.x == instanceIndex ? mediumStackPop(stack) : false;
    }
    if (stack.depth == 2u) {
        if (stack.instanceIndices.x == instanceIndex) return mediumStackPop(stack);
        if (stack.instanceIndices.y == instanceIndex) {
            stack.outer = emptyMediumState();
            stack.instanceIndices.y = 0xFFFFFFFFu;
            stack.depth = 1u;
            return true;
        }
    }
    return false;
}
