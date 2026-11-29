// Sorted spatial-hash photon storage. No image or renderer dependencies.
// The host stores every photon first, then dispatches photonSortStep for each bitonic (j,k)
// step with an intervening compute barrier. Never sort between stores: photonIndex addresses
// the logical input slot, while sorting deliberately changes the physical record order.
import math;
import photon_types;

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

bool photonLess(PhotonRecord a, PhotonRecord b) {
    return a.cellHash < b.cellHash || (a.cellHash == b.cellHash && a.photonIndex < b.photonIndex);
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

// Gather the constant 3D volume-kernel density at position. The radius-sized grid searches
// all 27 neighboring cells. Hash collisions never merge distant photons: both exact cell
// identity and the Euclidean radius are checked. The Monte Carlo denominator is emittedCount,
// never the number of paths that happened to survive to storage.
float4 photonGather(PhotonRecord* records, uint* status,
                    uint storedCount, float3 position, float radius, uint emittedCount) {
    if (storedCount == 0u || emittedCount == 0u || !(radius > 0.0) || !isfinite(radius)) {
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
                        flux += p.flux;
                        ++gathered;
                    }
                }
            }
        }
    }
    float volume = 4.0 * kPhotonPi * radius2 * radius / 3.0;
    return float4(flux / max(float(emittedCount) * volume, 1.0e-20), float(gathered));
}
