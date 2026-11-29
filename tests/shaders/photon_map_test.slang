import math;
import photon_types;
import photon_map;

static const uint kPhotonTestCapacity = 32u;

struct PhotonTestBlock {
    PhotonRecord records[kPhotonTestCapacity];
    uint status[kPhotonStatusCount];
    float4 result;
};
struct PhotonTestPush { PhotonTestBlock* blocks; };
[[vk::push_constant]] PhotonTestPush pc;

PhotonRecord makePhoton(uint index, float3 position, float3 flux, float radius) {
    PhotonRecord p;
    p.position = position;
    p.photonIndex = index;
    p.flux = flux;
    p.eventIndex = 0u;
    p.incidentDirection = float3(0, 0, 1);
    p.emittedCount = 0u;
    p.cell = photonCell(position, radius);
    p.cellHash = 0u;
    return p;
}

void clear(PhotonTestBlock* block) {
    for (uint i = 0u; i < kPhotonTestCapacity; ++i) {
        photonPrepare(&block->records[0], &block->status[0], kPhotonTestCapacity, i);
    }
    block->result = 0.0.xxxx;
}

void store(PhotonTestBlock* block, PhotonRecord p) {
    photonStore(&block->records[0], &block->status[0], kPhotonTestCapacity, p);
}

void sort(PhotonTestBlock* block) {
    for (uint blockSize = 2u; blockSize <= kPhotonTestCapacity; blockSize <<= 1u) {
        for (uint distance = blockSize >> 1u; distance > 0u; distance >>= 1u) {
            for (uint i = 0u; i < kPhotonTestCapacity; ++i) {
                photonSortStep(&block->records[0], &block->status[0], kPhotonTestCapacity,
                    blockSize, distance, i);
            }
        }
    }
}

float4 gather(PhotonTestBlock* block, float3 position, float radius, uint emitted) {
    sort(block);
    return photonGather(&block->records[0], &block->status[0], block->status[kPhotonStatusStored],
        position, radius, emitted);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint mode = id.x;
    if (mode >= 12u) return;
    PhotonTestBlock* block = &pc.blocks[mode];
    clear(block);

    if (mode == 0u) {
        store(block, makePhoton(0u, float3(0, 0, 0), float3(.1, .2, .3), 1.0));
        store(block, makePhoton(1u, float3(.1, .2, -.1), float3(.2, .1, 0), 1.0));
        store(block, makePhoton(2u, float3(-.2, 0, .1), float3(0, .3, .1), 1.0));
        store(block, makePhoton(3u, float3(1.2, 0, 0), 1.0.xxx, 1.0));
        block->result = gather(block, 0.0.xxx, 1.0, 4u);
        return;
    }
    if (mode == 1u) {
        store(block, makePhoton(0u, float3(-.99, 0, 0), float3(1, 0, 0), 1.0));
        store(block, makePhoton(1u, float3(.99, 0, 0), float3(0, 1, 0), 1.0));
        store(block, makePhoton(2u, float3(0, 0, 1.01), 1.0.xxx, 1.0));
        store(block, makePhoton(3u, float3(0, 0, -1.01), 1.0.xxx, 1.0));
        block->result = gather(block, 0.0.xxx, 1.0, 4u);
        return;
    }
    if (mode == 2u) {
        PhotonRecord first = makePhoton(0u, float3(-32, -32, -32), float3(.5, .25, .125), 1.0);
        PhotonRecord second = makePhoton(1u, float3(-32, 32, 32), 100.0.xxx, 1.0);
        store(block, first);
        store(block, second);
        block->result = gather(block, float3(-32, -32, -32), 1.0, 2u);
        return;
    }
    if (mode == 3u) {
        for (uint i = 0u; i < 5u; ++i) {
            PhotonRecord p = makePhoton(i, 0.0.xxx, 1.0.xxx, 1.0);
            photonStore(&block->records[0], &block->status[0], 4u, p);
        }
        block->result = float4(float(block->status[0]), float(block->status[1]), 0, 0);
        return;
    }
    if (mode == 4u) {
        PhotonRecord p = makePhoton(0u, float3(0, 0, 0), float3(1, 1, 1), 1.0);
        p.flux.x = asfloat(0x7fc00000u);
        store(block, p);
        block->result = float4(float(block->status[0]), float(block->status[2]), 0, 0);
        return;
    }
    if (mode == 5u) {
        store(block, makePhoton(0u, float3(10, 0, 0), 100.0.xxx, 1.0));
        clear(block);
        store(block, makePhoton(0u, 0.0.xxx, .25.xxx, 1.0));
        block->result = gather(block, 0.0.xxx, 1.0, 1u);
        return;
    }
    if (mode == 6u) {
        store(block, makePhoton(0u, 0.0.xxx, (1.0 / 3.0).xxx, 1.0));
        store(block, makePhoton(1u, float3(.1, 0, 0), (1.0 / 7.0).xxx, 1.0));
        store(block, makePhoton(2u, float3(-.1, 0, 0), (1.0 / 11.0).xxx, 1.0));
        block->result = gather(block, 0.0.xxx, 1.0, 3u);
        return;
    }
    if (mode == 7u) {
        store(block, makePhoton(0u, 0.0.xxx, 1.0.xxx, 1.0));
        block->result = gather(block, 0.0.xxx, 1.0, 4u);
        return;
    }
    if (mode == 8u) {
        for (uint i = 0u; i < 4u; ++i) {
            PhotonRecord p = makePhoton(i, 0.0.xxx, 1.0.xxx, 1.0);
            photonStore(&block->records[0], &block->status[0], 4u, p);
        }
        block->result = float4(float(block->status[0]), float(block->status[1]), 0, 0);
        return;
    }
    if (mode == 9u) {
        photonSortStep(&block->records[0], &block->status[0], 31u, 2u, 1u, 0u);
        block->result = float4(0, 0, 0, float(block->status[kPhotonStatusInvalid]));
        return;
    }
    if (mode == 11u) {
        store(block, makePhoton(2u, float3(-.1, 0, 0), (1.0 / 11.0).xxx, 1.0));
        store(block, makePhoton(0u, 0.0.xxx, (1.0 / 3.0).xxx, 1.0));
        store(block, makePhoton(1u, float3(.1, 0, 0), (1.0 / 7.0).xxx, 1.0));
        block->result = gather(block, 0.0.xxx, 1.0, 3u);
        return;
    }
    // Mode 10: negative positions and an exact boundary inclusion/exclusion check.
    store(block, makePhoton(0u, float3(-1, 0, 0), 1.0.xxx, 1.0));
    store(block, makePhoton(1u, float3(0, 0, 0), 2.0.xxx, 1.0));
    store(block, makePhoton(2u, float3(1.0001, 0, 0), 100.0.xxx, 1.0));
    block->result = gather(block, 0.0.xxx, 1.0, 3u);
}
