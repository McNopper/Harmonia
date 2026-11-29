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
static const uint kPhotonInvalidIndex = 0xFFFFFFFFu;
static const float kPhotonPi = 3.14159265358979323846f;
