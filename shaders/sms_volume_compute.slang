// Included by sms_compute.slang only for Hyperion's opt-in SMS_VOLUME build.
// One volume receiver -> one refractive bulk exit -> finite emitter. This is a
// branch in the ONE existing sampler and uses the incumbent one-vertex solver.
bool sampleVolumePath(inout SMS_SCENE scene, SmsWorkRecord work, float4 u, uint resolution,
    out SmsManifoldVertex root[2], out uint count) {
    root[0] = root[1] = (SmsManifoldVertex)0;
    count = 1u;
    if (work.words[13].w < 3u) return false;
    float3 receiver = smsReceiverPosition(work);
    float3 light = smsLightPosition(work);
    float z = 1.0 - 2.0*u.x, r = sqrt(max(0.0, 1.0-z*z)), phi = 2.0*kPi*u.y;
    float3 direction = float3(r*cos(phi), r*sin(phi), z);
    SMS_HIT hit;
    if (!scene.trace(receiver, direction, kInf, hit)) return false;
    scene.volumeSigmaT = asfloat(work.words[4].xyz);
    scene.volumeEta = asfloat(work.words[3].w);
    if (!(scene.volumeEta > 1.0) || !isfinite(scene.volumeEta)) return false;
    SmsManifoldVertex reference[2];
    reference[0] = hit.vertex;
    reference[1] = (SmsManifoldVertex)0;
    reference[0].event = kSmsTransmission;
    reference[0].etaTOverI = 1.0 / scene.volumeEta;
    if (!scene.project(receiver, hit.vertex.position, reference, count, root)) return false;
    if (!solveSmsManifold(scene, receiver, light, root, count, 32u, 1.0e-5,
        resolution, smsPrimaryTile(u.xy, resolution))) {
        // Exact straight stationary roots (notably normal incidence) can be a
        // singular stochastic basin. Accept only an independently projected
        // straight candidate with an actually zero Snell residual; this is not
        // a transparent-shadow shortcut and is identical in initial/repeat trials.
        float3 straightDirection = normalize(light-receiver);
        SMS_HIT straightHit;
        if (!scene.trace(receiver, straightDirection, kInf, straightHit)) return false;
        reference[0] = straightHit.vertex;
        reference[1] = (SmsManifoldVertex)0;
        reference[0].event = kSmsTransmission;
        reference[0].etaTOverI = 1.0 / scene.volumeEta;
        if (!scene.project(receiver, straightHit.vertex.position, reference, count, root)) return false;
        if (!smsTrustContains(receiver, root[0].position, smsPrimaryTile(u.xy, resolution), resolution)) return false;
        float residual;
        if (!smsManifoldResidual(receiver, root, count, light, residual) || residual > 1.0e-5 ||
            !smsValidSolvedEvents(receiver, root, count, light)) return false;
    }
    float3 edge = light - root[0].position;
    float distance = length(edge);
    if (!(distance > kRayEpsilon + kMediumEpsilon)) return false;
    return !scene.occluded(root[0].position, edge / distance, distance-kRayEpsilon);
}

bool volumeContribution(SmsWorkRecord work, SmsManifoldVertex root[2], uint count, out float3 value) {
    value = SMS_CONTRIBUTION_ZERO;
    if (count != 1u) return false;
    float3 prefix = asfloat(work.words[9].xyz);
    if (!all(isfinite(prefix)) || any(prefix < 0.0.xxx)) return false;
    float3 receiver = smsReceiverPosition(work), light = smsLightPosition(work);
    float3 lightNormal = asfloat(work.words[6].xyz);
    if (dot(lightNormal, root[0].position - light) <= 0.0) { SMS_ZERO_BACKFACE(); return true; }
    float3 wi = normalize(root[0].position - receiver);
    float3 wo = asfloat(work.words[1].xyz); // volume -> previous camera vertex
    float cosForward = -dot(wo, wi);
    float3 woBoundary = normalize(receiver - root[0].position);
    float3 n = root[0].geoNormal;
    float cosBoundary = abs(dot(n, woBoundary));
    float distance = length(root[0].position - receiver);
    float3x3 lightFrame = buildFrameFromZ(lightNormal);
    float geometric;
    if (!smsGeometricTerm(receiver, root, count, light, lightFrame[0], lightFrame[1], geometric)) return false;
    float pdf = asfloat(work.words[5].w);
    if (!(pdf > 0.0) || !isfinite(pdf)) return false;
    float3 Le = float3(asfloat(work.words[6].w), asfloat(work.words[7].xy));
    value = smsVolumeSingleBoundaryRadiance(prefix, cosForward, asfloat(work.words[4].w),
        asfloat(work.words[4].xyz), distance, cosBoundary, root[0].etaTOverI, geometric, Le / pdf);
    return all(isfinite(value)) && all(value >= 0.0.xxx);
}

void computeVolumeWork(inout SmsWorkRecord work, uint slot, inout SMS_SCENE scene) {
    uint phase = smsPhase(work);
    uint resolution = work.words[12].w;
    float3 receiver = smsReceiverPosition(work);
    float3 light = smsLightPosition(work);
    int2 hintTile = int2(-1,-1);
    if (phase == kSmsInitial) {
        float3 edge = light-receiver;
        SMS_HIT straight;
        if (dot(edge,edge)>0.0 && scene.trace(receiver,normalize(edge),kInf,straight) &&
            all(isfinite(straight.vertex.geoNormal)) && dot(straight.vertex.geoNormal,straight.vertex.geoNormal)>0.0) {
            hintTile = int2(smsDirectionTile(straight.vertex.geoNormal,resolution));
            work.words[2] = uint4(uint2(hintTile),1u,0u);
        } else work.words[2] = uint4(0,0,0,0);
    } else if (work.words[2].z == 1u) hintTile = int2(work.words[2].xy);
    SmsPriorEntry prior = smsVolumeLightPrior(receiver, light, resolution, hintTile);
    SmsReciprocal reciprocal;
    reciprocal.trials = work.words[12].xy;
    reciprocal.status = work.words[12].z;
    for (uint batchTrial = 0u; batchTrial < pc.trialBudget; ++batchTrial) {
        uint2 trial = phase == kSmsInitial ? uint2(0,0) : reciprocal.trials;
        if (phase != kSmsInitial) {
            ++trial.x;
            if (trial.x == 0u) ++trial.y;
            if (all(trial == uint2(0,0))) { smsQueueError(pc,kSmsQueueNumericError); return; }
        }
        float4 u = smsTrialSample(work.words[7].zw, trial, uint2(0,0));
        uint2 origin = uint2(0,0);
        uint2 extent = resolution.xx;
        if (phase != kSmsInitial) {
            origin = work.words[14].zw;
            extent = work.words[15].xy;
        }
        SmsConditionalRegion seedRegion;
        seedRegion.origin = origin;
        seedRegion.extent = extent;
        seedRegion.probability = float(extent.x*extent.y)/float(resolution*resolution);
        float2 seed;
        float sampledMass;
        if (!smsSamplePrior(u, prior, seedRegion, resolution, seed, sampledMass)) {
            smsQueueError(pc,kSmsQueueNumericError); return;
        }
        u.xy = seed;
        SmsManifoldVertex root[2];
        uint count;
        // Initial and reciprocal trials share this exact seed/projection law.
        bool solved = sampleVolumePath(scene, work, u, resolution, root, count);
        if (phase == kSmsInitial) {
            if (!solved) { phase = kSmsDone; break; }
            float3 base;
            if (!volumeContribution(work, root, count, base)) { smsQueueError(pc,kSmsQueueNumericError); return; }
            work.words[11].xyz = asuint(base);
            SMS_STORE_LOCAL_TARGET(slot,work,base);
            if (all(base == 0.0.xxx)) { phase = kSmsDone; break; }
            smsStoreRoot(work, root, count);
            SmsConditionalRegion conditional = makeSmsConditionalRegion(normalize(root[0].position-receiver), resolution);
            work.words[11].w = asuint(smsPriorRegionProbabilities(prior, conditional, resolution).x);
            work.words[14].zw = conditional.origin;
            work.words[15].xy = conditional.extent;
            reciprocal = beginSmsReciprocal();
            phase = kSmsRepeat;
        } else {
            SmsManifoldVertex initial[2];
            uint initialCount;
            smsLoadRoot(work, initial, initialCount);
            bool same = solved && sameSmsRoot(receiver, initial, initialCount,
                root, count, kSmsRootDirectionTolerance);
            observeSmsReciprocal(reciprocal, same);
            if (reciprocal.status == 2u) { smsQueueError(pc,kSmsQueueNumericError); return; }
            if (reciprocal.status == 1u) {
                float weight;
                if (!completedSmsReciprocal(reciprocal, weight)) { smsQueueError(pc,kSmsQueueNumericError); return; }
                SMS_DIAG_COMPLETE(reciprocal,asfloat(work.words[11].w),weight);
                weight = smsConditionalWeight(weight, asfloat(work.words[11].w));
                float3 estimate = asfloat(work.words[11].xyz) * weight;
                if (!all(isfinite(estimate))) { smsQueueError(pc,kSmsQueueNumericError); return; }
                work.words[11].xyz = asuint(estimate);
                phase = kSmsDone;
                break;
            }
        }
    }
    work.words[12].xyz = uint3(reciprocal.trials, reciprocal.status);
    smsSetPhase(work, phase);
    pc.work[slot] = work;
    if (phase != kSmsDone) smsQueueAppend(pc, slot);
}
