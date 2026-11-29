// Sorted spatial-hash photon storage. No image dependencies; HG evaluation is shared.
// The host stores every photon first, then dispatches photonSortStep for each bitonic (j,k)
// step with an intervening compute barrier. Never sort between stores: sorting deliberately
// changes physical order. The direct test API indexes by photonIndex; production append uses an
// atomic physical slot and stable (photonIndex,eventIndex) ordering before any gather.
import math;
import photon_types;
import bsdf_shared;

int3 photonCell(float3 position, float cellSize) {
    return int3(floor(position / max(cellSize, 1.0e-12)));
}

uint photonCellHash(int3 cell) {
    return (uint(cell.x) * 73856093u) ^ (uint(cell.y) * 19349663u) ^ (uint(cell.z) * 83492791u);
}

bool photonFinite(PhotonRecord p) {
    return all(isfinite(p.position)) && all(isfinite(p.flux)) && all(isfinite(p.incidentDirection));
}

PhotonRecord photonInvalidRecord() {
    PhotonRecord p;
    p.position = 0.0.xxx;
    p.photonIndex = kPhotonInvalidIndex;
    p.flux = 0.0.xxx;
    p.eventIndex = 0u;
    p.incidentDirection = 0.0.xxx;
    p.emittedCount = 0u;
    p.cell = int3(0);
    p.cellHash = kPhotonInvalidIndex;
    return p;
}

void photonPrepare(PhotonRecord* records, uint* status,
                   uint sortCount, uint index) {
    if (index == 0u) {
        status[0] = 0u;
        status[1] = 0u;
        status[2] = 0u;
        status[3] = 0u;
    }
    if (index < sortCount) {
        records[index] = photonInvalidRecord();
    }
}

// Store one deterministic record. photonIndex is the logical photon ID, not an atomic
// insertion order. Out-of-capacity and non-finite inputs fail closed and never write.
void photonStore(PhotonRecord* records, uint* status,
                 uint capacity, PhotonRecord value) {
    if (!photonFinite(value)) {
        InterlockedAdd(status[kPhotonStatusNonFinite], 1u);
        return;
    }
    if (value.photonIndex >= capacity) {
        InterlockedAdd(status[kPhotonStatusOverflow], 1u);
        return;
    }
    value.cellHash = photonCellHash(value.cell);
    records[value.photonIndex] = value;
    InterlockedAdd(status[kPhotonStatusStored], 1u);
}

// Append one scattering event. The atomic slot is only a temporary storage address; it is
// deliberately NOT the record identity. photonIndex/eventIndex are stable path identity, and
// photonLess removes atomic scheduling order before any gather. On overflow the count may exceed
// capacity: that state is an error, gathering fails closed, and the host rejects the whole frame.
void photonStoreAppend(PhotonRecord* records, uint* status, uint capacity, PhotonRecord value) {
    if (!photonFinite(value)) {
        InterlockedAdd(status[kPhotonStatusNonFinite], 1u);
        return;
    }
    uint slot;
    InterlockedAdd(status[kPhotonStatusStored], 1u, slot);
    if (slot >= capacity) {
        InterlockedAdd(status[kPhotonStatusOverflow], 1u);
        return;
    }
    value.cellHash = photonCellHash(value.cell);
    records[slot] = value;
}

bool photonLess(PhotonRecord a, PhotonRecord b) {
    return a.cellHash < b.cellHash ||
        (a.cellHash == b.cellHash && (a.photonIndex < b.photonIndex ||
        (a.photonIndex == b.photonIndex && a.eventIndex < b.eventIndex)));
}

void photonSwap(inout PhotonRecord a, inout PhotonRecord b) {
    PhotonRecord temporary = a;
    a = b;
    b = temporary;
}

void photonSortStep(PhotonRecord* records, uint* status,
                    uint sortCount, uint blockSize, uint compareDistance, uint index) {
    if (sortCount == 0u || (sortCount & (sortCount - 1u)) != 0u || blockSize < 2u ||
        blockSize > sortCount || compareDistance >= blockSize || (blockSize & 1u) != 0u) {
        if (index == 0u) {
            InterlockedAdd(status[kPhotonStatusInvalid], 1u);
        }
        return;
    }
    uint partner = index ^ compareDistance;
    if (partner <= index || partner >= sortCount || index >= sortCount) {
        return;
    }
    bool ascending = (index & blockSize) == 0u;
    if (ascending && photonLess(records[partner], records[index])) {
        photonSwap(records[index], records[partner]);
    } else if (!ascending && photonLess(records[index], records[partner])) {
        photonSwap(records[index], records[partner]);
    }
}

uint photonHashLowerBound(PhotonRecord* records, uint storedCount, uint hash) {
    uint low = 0u;
    uint high = storedCount;
    while (low < high) {
        uint middle = low + (high - low) / 2u;
        if (records[middle].cellHash < hash) {
            low = middle + 1u;
        } else {
            high = middle;
        }
    }
    return low;
}

bool photonFailed(uint* status) {
    return status[kPhotonStatusOverflow] != 0u || status[kPhotonStatusNonFinite] != 0u ||
        status[kPhotonStatusInvalid] != 0u;
}

/// Run as one GPU thread after a bounded trace chunk. The host reads only frameStatus/error.
void photonPublishFrame(PhotonStatus* status, uint capacity) {
    uint error = 0u;
    if (status->counters[kPhotonStatusStored] > capacity) error |= kPhotonErrorCapacity;
    if (status->counters[kPhotonStatusOverflow] != 0u) error |= kPhotonErrorOverflow;
    if (status->counters[kPhotonStatusNonFinite] != 0u) error |= kPhotonErrorNonFinite;
    if (status->counters[kPhotonStatusInvalid] != 0u) error |= kPhotonErrorInvalid;
    if (status->sourceMediumFailures != 0u) error |= kPhotonErrorSourceMedium;
    status->error = error;
    status->frameStatus = error != 0u ? kPhotonFrameFailed :
        (status->pendingPaths != 0u ? kPhotonFramePending : kPhotonFrameComplete);
}

// Gather the constant 3D spherical-kernel density at position. The radius-sized grid searches
// all 27 neighboring cells. Hash collisions never merge distant photons: both exact cell identity
// and Euclidean distance are checked. The Monte Carlo denominator is the fixed emittedCount,
// never the number of paths that happened to survive to storage. In directional mode each record
// carries its free-flight weight before albedo, and the shared HG density integrates the incident
// angular distribution toward outgoingDirection; the camera collision supplies sigma_s once.
float4 photonGatherFiltered(PhotonRecord* records, uint* status, uint storedCount,
    float3 position, float radius, uint emittedCount, bool directional,
    float3 outgoingDirection, float anisotropy) {
    if (storedCount == 0u || emittedCount == 0u || !(radius > 0.0) || !isfinite(radius) ||
        photonFailed(status)) {
        return 0.0.xxxx;
    }
    int3 center = photonCell(position, radius);
    float radius2 = radius * radius;
    float3 flux = 0.0.xxx;
    uint gathered = 0u;
    for (int z = -1; z <= 1; ++z) {
        for (int y = -1; y <= 1; ++y) {
            for (int x = -1; x <= 1; ++x) {
                int3 cell = center + int3(x, y, z);
                uint hash = photonCellHash(cell);
                uint current = photonHashLowerBound(records, storedCount, hash);
                while (current < storedCount && records[current].cellHash == hash) {
                    PhotonRecord p = records[current++];
                    float3 delta = position - p.position;
                    if (all(p.cell == cell) && dot(delta, delta) <= radius2) {
                        float phase = directional ?
                            evalHenyeyGreenstein(dot(p.incidentDirection, outgoingDirection), anisotropy) : 1.0;
                        flux += p.flux * phase;
                        ++gathered;
                    }
                }
            }
        }
    }
    float volume = 4.0 * kPhotonPi * radius2 * radius / 3.0;
    return float4(flux / max(float(emittedCount) * volume, 1.0e-20), float(gathered));
}

float4 photonGather(PhotonRecord* records, uint* status,
                    uint storedCount, float3 position, float radius, uint emittedCount) {
    return photonGatherFiltered(records, status, storedCount, position, radius, emittedCount,
        false, float3(0, 0, 1), 0.0);
}

float4 photonGatherVolume(PhotonRecord* records, uint* status, uint storedCount,
    float3 position, float radius, uint emittedCount, float3 outgoingDirection, float anisotropy) {
    return photonGatherFiltered(records, status, storedCount, position, radius, emittedCount,
        true, normalize(outgoingDirection), anisotropy);
}
