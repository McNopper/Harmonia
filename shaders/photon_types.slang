// Generic photon-map storage types. Importable without renderer globals.
// Every field is a 16-byte vector/scalar pair, giving an explicit 64-byte record.
struct PhotonRecord {
    float3 position;
    uint   photonIndex;
    float3 flux;
    uint   eventIndex;
    float3 incidentDirection;
    uint   emittedCount;
    int3   cell;
    uint   cellHash;
};

static const uint kPhotonStatusStored = 0u;
static const uint kPhotonStatusOverflow = 1u;
static const uint kPhotonStatusNonFinite = 2u;
static const uint kPhotonStatusInvalid = 3u;
static const uint kPhotonStatusCount = 4u;
static const uint kPhotonFramePending = 0u;
static const uint kPhotonFrameComplete = 1u;
static const uint kPhotonFrameFailed = 2u;
static const uint kPhotonErrorOverflow = 1u << 0u;
static const uint kPhotonErrorNonFinite = 1u << 1u;
static const uint kPhotonErrorInvalid = 1u << 2u;
static const uint kPhotonErrorCapacity = 1u << 3u;
static const uint kPhotonErrorSourceMedium = 1u << 4u;
// The counters are per-iteration GPU state. Bounds are constant for a static scene and let the
// existing push-constant block carry environment-source parameters without another descriptor.
struct PhotonStatus {
    uint4 counters;
    float4 boundsCenterRadius;
    uint pendingPaths;
    uint sourceMediumFailures;
    uint2 _pad;
    // Only this pair is read by the host. Raw path/record counts never leave the GPU.
    uint frameStatus;
    uint error;
    uint2 _pad2;
};
static const uint kPhotonInvalidIndex = 0xFFFFFFFFu;
static const float kPhotonPi = 3.14159265358979323846f;
