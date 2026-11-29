import math;
import photon_types;
import photon_map;
import photon_source;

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
    if (mode >= 22u) return;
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
    if (mode == 12u || mode == 13u) {
        PhotonRecord events[3] = {
            makePhoton(4u, 0.0.xxx, (1.0 / 3.0).xxx, 1.0),
            makePhoton(4u, 0.0.xxx, (1.0 / 7.0).xxx, 1.0),
            makePhoton(4u, 0.0.xxx, (1.0 / 11.0).xxx, 1.0)
        };
        events[0].eventIndex = 0u;
        events[1].eventIndex = 1u;
        events[2].eventIndex = 2u;
        if (mode == 12u) {
            photonStoreAppend(&block->records[0], &block->status[0], kPhotonTestCapacity, events[2]);
            photonStoreAppend(&block->records[0], &block->status[0], kPhotonTestCapacity, events[0]);
            photonStoreAppend(&block->records[0], &block->status[0], kPhotonTestCapacity, events[1]);
        } else {
            photonStoreAppend(&block->records[0], &block->status[0], kPhotonTestCapacity, events[1]);
            photonStoreAppend(&block->records[0], &block->status[0], kPhotonTestCapacity, events[2]);
            photonStoreAppend(&block->records[0], &block->status[0], kPhotonTestCapacity, events[0]);
        }
        float4 value = gather(block, 0.0.xxx, 1.0, 3u);
        block->result = float4(value.xyz, float(block->records[0].eventIndex));
        return;
    }
    if (mode == 14u) {
        for (uint i = 0u; i < 5u; ++i) {
            PhotonRecord p = makePhoton(0u, 0.0.xxx, 1.0.xxx, 1.0);
            p.eventIndex = i;
            photonStoreAppend(&block->records[0], &block->status[0], 4u, p);
        }
        block->result = float4(float(block->status[0]), float(block->status[1]), 0, 0);
        return;
    }
    if (mode == 15u || mode == 16u) {
        store(block, makePhoton(0u, 0.0.xxx, 1.0.xxx, 1.0));
        sort(block);
        block->result = photonGatherVolume(&block->records[0], &block->status[0], 1u,
            0.0.xxx, 1.0, 1u, float3(0, 0, mode == 15u ? 1 : -1), .5);
        return;
    }
    if (mode == 17u) {
        EnvironmentPhotonSample source;
        bool valid = sampleEnvironmentPhoton(float3(1, 2, 3), 2.0, float3(0, 0, 1),
            1.0 / (4.0 * kPhotonPi), float3(2, 3, 4), float2(.5, .5), source);
        block->result = valid ? float4(source.weight.x, source.origin.z, source.direction.z, 1) : 0.0.xxxx;
        return;
    }
    if (mode >= 18u) {
        PhotonStatus published = {};
        published.pendingPaths = mode == 19u ? 3u : 0u;
        if (mode == 20u) {
            published.counters[kPhotonStatusStored] = kPhotonTestCapacity + 1u;
            published.counters[kPhotonStatusOverflow] = 1u;
        } else if (mode == 21u) {
            published.counters[kPhotonStatusNonFinite] = 1u;
            published.counters[kPhotonStatusInvalid] = 1u;
        }
        photonPublishFrame(&published, kPhotonTestCapacity);
        block->result = float4(float(published.frameStatus), float(published.error), 0, 1);
        return;
    }
    // Mode 10: negative positions and an exact boundary inclusion/exclusion check.
    store(block, makePhoton(0u, float3(-1, 0, 0), 1.0.xxx, 1.0));
    store(block, makePhoton(1u, float3(0, 0, 0), 2.0.xxx, 1.0));
    store(block, makePhoton(2u, float3(1.0001, 0, 0), 100.0.xxx, 1.0));
    block->result = gather(block, 0.0.xxx, 1.0, 3u);
}
