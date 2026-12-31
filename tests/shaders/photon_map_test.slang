import common;
import math;
import photon_types;
import photon_map;
import photon_source;
import surface;

static const uint kPhotonTestCapacity = 32u;

struct PhotonTestBlock {
    PhotonRecord records[kPhotonTestCapacity];
    uint status[kPhotonStatusCount];
    float4 result;
    float scratch[8];
    PhotonStatus publication;
};
struct PhotonTestPush { PhotonTestBlock* blocks; };
[[vk::push_constant]] PhotonTestPush pc;

struct PhotonTestTextures : ISurfaceTextureSampler {
    float4 colors[8];
    float4 sampleTex(GpuMaterial mat, uint slot, TextureCoordinates c) { return colors[materialTextureSlot(mat, slot)]; }
};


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
    if (mode >= 64u) return;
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
    if ((mode >= 18u && mode <= 21u) || mode == 63u) {
        block->publication = {};
        block->publication.pendingPaths = mode == 19u ? 3u : 0u;
        block->publication.sourceMediumFailures = mode == 63u ? 1u : 0u;
        if (mode == 20u) {
            block->publication.counters[kPhotonStatusStored] = kPhotonTestCapacity + 1u;
            block->publication.counters[kPhotonStatusOverflow] = 1u;
        } else if (mode == 21u) {
            block->publication.counters[kPhotonStatusNonFinite] = 1u;
            block->publication.counters[kPhotonStatusInvalid] = 1u;
        }
        photonPublishFrame(&block->publication, kPhotonTestCapacity);
        block->result = float4(float(block->publication.frameStatus), float(block->publication.error), 0, 1);
        return;
    }
    if (mode == 28u) {
        GpuMaterial mat = {};
        mat.emissionColorLum = float4(.2, .4, .6, 2.0);
        mat.opacityFlagsPad.x = .5;
        mat.textureIndices.w = 0u;
        mat.textureIndices4.z = 1u;
        mat.textureIndices2.w = 2u;
        PhotonTestTextures tex = {};
        tex.colors[0] = float4(.5, .25, 1.0, 1.0);
        tex.colors[1] = float4(.4, 0, 0, 1.0);
        tex.colors[2] = float4(0, 0, 0, .5);
        float alpha = evalGeometryOpacity(mat, tex, textureCoordinatesWithoutObjectSpace(float2(.25, .75)));
        block->result = float4(evalOpenPbrEmission(mat, tex, textureCoordinatesWithoutObjectSpace(float2(.25, .75))) * alpha, 1.0);
        return;
    }
    if (mode >= 22u) {
        EnvironmentPhotonSample source;
        bool valid = false;
        uint debugType = kPhotonInvalidIndex;
        if (mode == 22u) {
            GpuEmissiveTriangle tri = {};
            tri.v0_area = float4(0, 0, 0, 1);
            tri.edge1_emitR = float4(2, 0, 0, 0);
            tri.edge2_emitG = float4(0, 1, 0, 0);
            tri.normal_emitB = float4(0, 0, 1, 0);
            valid = sampleTrianglePhoton(tri, photonTriangleBarycentric(float2(.25, .5)),
                float2(.25, .75), float3(2, 3, 4), .25, source);
        } else if (mode == 23u) {
            GpuEmissiveTriangle sphere = {};
            sphere.v0_area = float4(0, 0, 0, 2);
            valid = sampleSpherePhoton(sphere, float2(.3, .6), float2(.2, .8), 2.0.xxx, .5, source);
        } else if (mode == 24u) {
            GpuLight point = {};
            point.typeF = asfloat(kLightPoint);
            point.color = 1.0.xxx;
            point.intensity = 2;
            valid = sampleAnalyticPhoton(point, float2(.5), float2(.2, .7), 0.0.xxx, 1.0, .25, source);
            debugType = asuint(point.typeF);
        } else if (mode == 25u) {
            GpuLight rect = {};
            rect.typeF = asfloat(kLightRect);
            rect.color = 1.0.xxx;
            rect.direction = float3(0, 1, 0);
            rect.intensity = 3;
            rect.halfWidth = 2;
            rect.halfHeight = 1;
            valid = sampleAnalyticPhoton(rect, float2(.5), float2(.2, .7), 0.0.xxx, 1.0, .5, source);
            debugType = asuint(rect.typeF);
        } else if (mode == 26u) {
            GpuLight directional = {};
            directional.typeF = asfloat(kLightDirectional);
            directional.color = 1.0.xxx;
            directional.direction = float3(0, -1, 0);
            directional.intensity = 5;
            valid = sampleAnalyticPhoton(directional, float2(.5), 0.0.xx, 0.0.xxx, 3.0, .2, source);
            debugType = asuint(directional.typeF);
        } else if (mode == 29u || mode == 31u) {
            GpuLight spot = {};
            spot.typeF = asfloat(kLightSpot);
            spot.color = 1.0.xxx;
            spot.intensity = 2;
            spot.direction = float3(0, 0, 1);
            spot.cosInner = cos(.2);
            spot.cosOuter = cos(.4);
            valid = sampleAnalyticPhoton(spot, float2(.5), mode == 29u ? float2(0, 0) : float2(1, 0),
                0.0.xxx, 1.0, .25, source);
            debugType = asuint(spot.typeF);
        } else if (mode == 30u) {
            GpuLight rect = {};
            rect.typeF = asfloat(kLightRect);
            rect.color = 1.0.xxx;
            rect.direction = float3(0, 0, 1);
            rect.intensity = 3;
            rect.halfWidth = 2;
            rect.halfHeight = 1;
            rect.cosInner = kHalfPi;
            valid = sampleAnalyticPhoton(rect, float2(0, 0), float2(.2, .7), 0.0.xxx, 1.0, .5, source);
            debugType = asuint(rect.typeF);
            block->scratch[0] = source.origin.x;
            block->scratch[1] = source.origin.y;
            block->scratch[2] = source.origin.z;
        } else {
            block->scratch[0] = .2;
            block->scratch[1] = .7;
            block->scratch[2] = 1.0;
            float probability;
            uint index = photonSelectCdf(&block->scratch[0], 3u, .65, probability);
            block->result = float4(float(index), probability, 0, 1);
            return;
        }
        if (mode >= 24u) {
            block->result = float4(source.weight.x, float(debugType), float(valid), length(source.direction));
            return;
        }
        float2 measured = mode == 25u ? float2(source.origin.y, source.direction.y) :
            float2(source.origin.z, source.direction.z);
        block->result = valid ? float4(source.weight.x, measured, 1) : 0.0.xxxx;
        return;
    }
    // Mode 10: negative positions and an exact boundary inclusion/exclusion check.
    store(block, makePhoton(0u, float3(-1, 0, 0), 1.0.xxx, 1.0));
    store(block, makePhoton(1u, float3(0, 0, 0), 2.0.xxx, 1.0));
    store(block, makePhoton(2u, float3(1.0001, 0, 0), 100.0.xxx, 1.0));
    block->result = gather(block, 0.0.xxx, 1.0, 3u);
}
