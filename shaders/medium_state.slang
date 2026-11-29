// Renderer-neutral two-level participating-medium state.
// The current medium is the innermost. A second level preserves the outer medium across an inner
// exit. Deeper or non-nested overlap is rejected rather than silently reordered.
import common;

struct MediumState {
    float3 sigmaT;
    float3 albedo;
    float g;
    float eta;
};

struct MediumStack {
    MediumState current;
    MediumState outer;
    uint depth;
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
}

bool mediumStackInside(const MediumStack stack) {
    return stack.depth != 0u;
}

bool mediumStackPush(inout MediumStack stack, MediumState entered) {
    if (stack.depth == 0u) {
        stack.current = entered;
        stack.depth = 1u;
        return true;
    }
    if (stack.depth == 1u) {
        stack.outer = stack.current;
        stack.current = entered;
        stack.depth = 2u;
        return true;
    }
    return false;
}

bool mediumStackPop(inout MediumStack stack) {
    if (stack.depth == 2u) {
        stack.current = stack.outer;
        stack.outer = emptyMediumState();
        stack.depth = 1u;
        return true;
    }
    if (stack.depth == 1u) {
        stack.current = emptyMediumState();
        stack.depth = 0u;
        return true;
    }
    return false;
}
