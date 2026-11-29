#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <memory>
#include <slang-math/slang-math.hpp>
#include <vector>

#include "fixtures/ShaderDispatchFixture.hpp"
#include "harmonia/scene/Material.hpp"
#include "harmonia/scene_rt/EmissiveBuilder.hpp"
#include "harmonia/scene_rt/TriangleMesh.hpp"

namespace {
constexpr std::uint32_t kCapacity = 32U;
constexpr std::uint32_t kModes = 64U;

struct alignas(16) TestPhoton {
    sm::float3 position;
    std::uint32_t photonIndex;
    sm::float3 flux;
    std::uint32_t eventIndex;
    sm::float3 incidentDirection;
    std::uint32_t emittedCount;
    std::int32_t cell[3];
    std::uint32_t cellHash;
};
struct TestPhotonStatus {
    std::uint32_t counters[4];
    sm::float4 bounds;
    std::uint32_t pending;
    std::uint32_t sourceMediumFailures;
    std::uint32_t pad[2];
    std::uint32_t status;
    std::uint32_t error;
    std::uint32_t pad2[2];
};
struct alignas(16) TestBlock {
    TestPhoton photons[kCapacity];
    std::uint32_t status[4];
    sm::float4 result;
    float scratch[8];
    TestPhotonStatus publication;
};
static_assert(sizeof(TestPhoton) == 64U);
static_assert(sizeof(TestPhotonStatus) == 64U);
static_assert(sizeof(TestBlock) == kCapacity * 64U + 128U);

class PhotonMapFixture : public ShaderDispatchFixture {
  protected:
    void run() {
        values = runShader("photon_map_test.spv", kModes * sizeof(TestBlock) / sizeof(sm::float4));
        ASSERT_EQ(values.size() * sizeof(sm::float4), kModes * sizeof(TestBlock));
        blocks = reinterpret_cast<const TestBlock*>(values.data());
    }

    void expectDensity(const TestBlock& block,
                       const std::array<float, 3>& flux,
                       std::uint32_t count,
                       std::uint32_t emitted,
                       float radius = 1.0F) {
        const float volume = 4.0F * sm::pi<float>() * radius * radius * radius / 3.0F;
        const float denominator = static_cast<float>(emitted) * volume;
        EXPECT_NEAR(block.result.x, flux[0] / denominator, 2.0e-6F);
        EXPECT_NEAR(block.result.y, flux[1] / denominator, 2.0e-6F);
        EXPECT_NEAR(block.result.z, flux[2] / denominator, 2.0e-6F);
        EXPECT_FLOAT_EQ(block.result.w, static_cast<float>(count));
    }

    std::vector<sm::float4> values;
    const TestBlock* blocks = nullptr;
};

TEST_F(PhotonMapFixture, SortedSpatialHashMatchesCpuReference) {
    run();
    expectDensity(blocks[0], {0.3F, 0.6F, 0.4F}, 3U, 4U);
    expectDensity(blocks[1], {1.0F, 1.0F, 0.0F}, 2U, 4U);
    // These two cells have the same hash (3371602272) but are far apart. Only the first may gather.
    expectDensity(blocks[2], {0.5F, 0.25F, 0.125F}, 1U, 2U);
    // Negative coordinates, an exact radius boundary, and an excluded outside photon.
    expectDensity(blocks[10], {3.0F, 3.0F, 3.0F}, 2U, 3U);
}

TEST_F(PhotonMapFixture, InvalidInputsFailClosedWithoutOutOfBoundsWrites) {
    run();
    // Capacity four: exactly four fit; the fifth is an overflow and is never written.
    EXPECT_EQ(blocks[3].status[0], 4U);
    EXPECT_EQ(blocks[3].status[1], 1U);
    EXPECT_EQ(blocks[3].status[2], 0U);
    // NaN flux is rejected before conversion to cell coordinates or a write.
    EXPECT_EQ(blocks[4].status[0], 0U);
    EXPECT_EQ(blocks[4].status[2], 1U);
    // A non-power-of-two sort domain is a hard error, not an incomplete silent map.
    EXPECT_EQ(blocks[9].status[3], 1U);
    // Capacity minus one is accepted without an overflow bit.
    EXPECT_EQ(blocks[8].status[0], 4U);
    EXPECT_EQ(blocks[8].status[1], 0U);
}

TEST_F(PhotonMapFixture, ClearAndInsertionOrderAreDeterministic) {
    run();
    expectDensity(blocks[5], {0.25F, 0.25F, 0.25F}, 1U, 1U);
    // Two insertion orders of the same non-binary fractions produce the same independent gathers.
    const float sum = 1.0F / 3.0F + 1.0F / 7.0F + 1.0F / 11.0F;
    expectDensity(blocks[6], {sum, sum, sum}, 3U, 3U);
    expectDensity(blocks[11], {sum, sum, sum}, 3U, 3U);
    EXPECT_EQ(blocks[6].result.x, blocks[11].result.x);
    EXPECT_EQ(blocks[6].result.y, blocks[11].result.y);
    EXPECT_EQ(blocks[6].result.z, blocks[11].result.z);
    EXPECT_EQ(blocks[6].result.w, blocks[11].result.w);
}

TEST_F(PhotonMapFixture, NormalizationUsesEmittedCountInsteadOfStoredSurvivors) {
    run();
    // One stored photon from four emitted: density is 1/(4 * sphereVolume), not 1/sphereVolume.
    expectDensity(blocks[7], {1.0F, 1.0F, 1.0F}, 1U, 4U);
}

TEST_F(PhotonMapFixture, MultiScatterAppendHasStablePathAndEventIdentity) {
    run();
    const float sum = 1.0F / 3.0F + 1.0F / 7.0F + 1.0F / 11.0F;
    const float expected = sum / (4.0F * sm::pi<float>() / 3.0F * 3.0F);
    for (const std::uint32_t mode : {12U, 13U}) {
        EXPECT_NEAR(blocks[mode].result.x, expected, 2.0e-6F);
        EXPECT_EQ(blocks[mode].result.x, blocks[12].result.x);
        EXPECT_EQ(blocks[mode].result.y, blocks[12].result.y);
        EXPECT_EQ(blocks[mode].result.z, blocks[12].result.z);
        // w exposes the first sorted event, independent of atomic append order.
        EXPECT_FLOAT_EQ(blocks[mode].result.w, 0.0F);
        EXPECT_EQ(blocks[mode].status[0], 3U);
        EXPECT_EQ(blocks[mode].status[1], 0U);
    }
    // Append overflow counts attempts for diagnostics, never writes slot four, and fails closed.
    EXPECT_EQ(blocks[14].status[0], 5U);
    EXPECT_EQ(blocks[14].status[1], 1U);
}

TEST_F(PhotonMapFixture, DirectionalGatherUsesTheNormalizedSharedPhaseFunction) {
    run();
    expectDensity(blocks[15], {1.5F / sm::pi<float>(), 1.5F / sm::pi<float>(), 1.5F / sm::pi<float>()}, 1U, 1U);
    const float backward = 1.0F / (18.0F * sm::pi<float>());
    expectDensity(blocks[16], {backward, backward, backward}, 1U, 1U);
}

TEST_F(PhotonMapFixture, EnvironmentSourceCarriesDiskAreaAndDirectionPdf) {
    run();
    // PBRT SampleLe: L / (pdfPos * pdfDir), with pdfPos=1/(4π), pdfDir=1/(4π).
    const float expectedWeight = 2.0F * 16.0F * std::pow(sm::pi<float>(), 2.0F);
    EXPECT_NEAR(blocks[17].result.x, expectedWeight, 2.0e-2F);
    EXPECT_FLOAT_EQ(blocks[17].result.y, 7.0F);
    EXPECT_FLOAT_EQ(blocks[17].result.z, -1.0F);
    EXPECT_FLOAT_EQ(blocks[17].result.w, 1.0F);
}

TEST_F(PhotonMapFixture, GpuPublishesCompletionAndErrorWithoutHostPathCounts) {
    run();
    EXPECT_EQ(blocks[18].result.x, 1.0F); // complete
    EXPECT_EQ(blocks[18].result.y, 0.0F);
    EXPECT_EQ(blocks[19].result.x, 0.0F); // pending
    EXPECT_EQ(blocks[19].result.y, 0.0F);
    EXPECT_EQ(blocks[20].result.x, 2.0F); // failed
    EXPECT_EQ(blocks[20].result.y, 9.0F); // capacity | overflow
    EXPECT_EQ(blocks[21].result.x, 2.0F);
    EXPECT_EQ(blocks[21].result.y, 6.0F); // non-finite | invalid
    EXPECT_EQ(blocks[63].publication.sourceMediumFailures, 1U);
    EXPECT_EQ(blocks[63].result.x, 2.0F);  // failed
    EXPECT_EQ(blocks[63].result.y, 16.0F); // source-medium containment, distinct from generic invalid
}

TEST_F(PhotonMapFixture, PhotonSourceSamplersCarryAreaDirectionAndSelectionPdfs) {
    run();
    EXPECT_NEAR(blocks[22].result.x, 8.0F * sm::pi<float>(), 1.0e-4F);
    EXPECT_GT(blocks[22].result.y, 0.0F);
    EXPECT_GT(blocks[22].result.z, 0.0F);
    EXPECT_NEAR(blocks[23].result.x, 64.0F * sm::pi<float>() * sm::pi<float>(), 1.0e-3F);
    EXPECT_NEAR(blocks[24].result.x, 32.0F * sm::pi<float>(), 1.0e-4F);
    EXPECT_NEAR(blocks[25].result.x, 48.0F * sm::pi<float>(), 1.0e-4F);
    EXPECT_NEAR(blocks[26].result.x, 225.0F * sm::pi<float>(), 1.0e-3F);
    const std::array<float, 3> types{1.0F, 0.0F, 3.0F};
    for (std::uint32_t mode = 24U; mode <= 26U; ++mode) {
        EXPECT_FLOAT_EQ(blocks[mode].result.y, types[mode - 24U]);
        EXPECT_FLOAT_EQ(blocks[mode].result.z, 1.0F);
        EXPECT_NEAR(blocks[mode].result.w, 1.0F, 1.0e-5F);
    }
    for (std::uint32_t mode = 22U; mode <= 23U; ++mode)
        EXPECT_FLOAT_EQ(blocks[mode].result.w, 1.0F);
    EXPECT_FLOAT_EQ(blocks[27].result.x, 1.0F);
    EXPECT_FLOAT_EQ(blocks[27].result.y, 0.5F);
    EXPECT_NEAR(blocks[29].result.x, 32.0F * sm::pi<float>(), 1.0e-4F);
    EXPECT_FLOAT_EQ(blocks[29].result.y, 2.0F);
    EXPECT_FLOAT_EQ(blocks[29].result.z, 1.0F);
    EXPECT_NEAR(blocks[29].result.w, 1.0F, 1.0e-5F);
    EXPECT_NEAR(blocks[30].result.x, 48.0F * sm::pi<float>(), 1.0e-4F);
    EXPECT_FLOAT_EQ(blocks[30].result.y, 0.0F);
    EXPECT_FLOAT_EQ(blocks[30].result.z, 1.0F);
    EXPECT_NEAR(blocks[30].scratch[0], 1.0F, 1.0e-5F);
    EXPECT_NEAR(blocks[30].scratch[1], -2.0F, 1.0e-5F);
    EXPECT_NEAR(blocks[30].scratch[2], 0.001F, 1.0e-6F);
    EXPECT_FLOAT_EQ(blocks[31].result.x, 0.0F);
    EXPECT_FLOAT_EQ(blocks[31].result.y, 2.0F);
    EXPECT_FLOAT_EQ(blocks[31].result.z, 1.0F);
    EXPECT_NEAR(blocks[31].result.w, 1.0F, 1.0e-5F);
}

TEST_F(PhotonMapFixture, TexturedPhotonEdfUsesOpenPbrEmissionMapsAndOpacity) {
    run();
    EXPECT_NEAR(blocks[28].result.x, 0.02F, 1.0e-6F);
    EXPECT_NEAR(blocks[28].result.y, 0.02F, 1.0e-6F);
    EXPECT_NEAR(blocks[28].result.z, 0.12F, 1.0e-6F);
    EXPECT_FLOAT_EQ(blocks[28].result.w, 1.0F);
}

TEST_F(PhotonMapFixture, PhotonInventoryOptsIntoTexturedEmissionWithoutChangingNee) {
    harmonia::scene::MeshData data;
    data.vertices = {
        harmonia::GpuVertex{.position = {0.0F, 0.0F, 0.0F}, .normal = {0.0F, 0.0F, 1.0F}, .uv = {0.0F, 0.0F}},
        harmonia::GpuVertex{.position = {1.0F, 0.0F, 0.0F}, .normal = {0.0F, 0.0F, 1.0F}, .uv = {1.0F, 0.0F}},
        harmonia::GpuVertex{.position = {0.0F, 1.0F, 0.0F}, .normal = {0.0F, 0.0F, 1.0F}, .uv = {0.0F, 1.0F}}};
    data.indices = {0U, 1U, 2U};
    auto mesh = harmonia::scene_rt::TriangleMesh::create(deviceCtx(), commandPool(), std::move(data));
    ASSERT_TRUE(mesh.has_value());
    std::vector<std::unique_ptr<harmonia::scene::Geometry>> meshes;
    meshes.push_back(std::move(*mesh));

    harmonia::GpuMaterial texturedGpu = harmonia::scene::Material::emissive({1.0F, 0.5F, 0.25F}, 2.0F).gpu();
    texturedGpu.baseMetalnessDiffRough.z = 1.0F;
    texturedGpu.textureIndices.w = 0U;
    std::vector<harmonia::scene::Material> materials;
    materials.push_back(harmonia::scene::Material::fromGpu(texturedGpu, false));
    materials.push_back(harmonia::scene::Material::emissive({0.5F, 1.0F, 0.75F}, 3.0F));
    const std::vector<harmonia::GpuMaterial> gpuMaterials{materials[0].gpu(), materials[1].gpu()};
    harmonia::scene::InstanceRecord tiny{.meshIndex = 0U, .materialIndex = 1U};
    tiny.transform.scale = {1.0e-4F, 1.0e-4F, 1.0e-4F}; // positive area 5e-9, below the NEE cutoff
    const std::vector<harmonia::scene::InstanceRecord> instances{
        {.meshIndex = 0U, .materialIndex = 0U}, {.meshIndex = 0U, .materialIndex = 1U}, tiny};

    const auto nee = harmonia::scene_rt::buildEmissiveData(meshes, instances, materials, gpuMaterials);
    const auto photon = harmonia::scene_rt::buildEmissiveData(meshes, instances, materials, gpuMaterials, true);
    ASSERT_EQ(nee.triangles.size(), 1U);
    ASSERT_EQ(photon.triangles.size(), 3U);
    ASSERT_EQ(nee.power.size(), 1U);
    ASSERT_EQ(photon.power.size(), 3U);
    EXPECT_EQ(nee.triangles[0].kind_pad.y, 1U);
    EXPECT_EQ(photon.triangles[0].kind_pad.y, 0U);
    EXPECT_EQ(photon.triangles[1].kind_pad.y, 1U);
    EXPECT_EQ(photon.triangles[0].kind_pad.z, 0U);
    EXPECT_EQ(photon.triangles[1].kind_pad.z, 1U);
    EXPECT_EQ(photon.triangles[2].kind_pad.z, 2U);
    EXPECT_GT(photon.triangles[2].v0_area.w, 0.0F);
    EXPECT_LT(photon.triangles[2].v0_area.w, 1.0e-6F);
    EXPECT_EQ(nee.unsupportedCount, 0U);
    EXPECT_EQ(photon.unsupportedCount, 0U);
    EXPECT_EQ(nee.triangles[0].v0_area, photon.triangles[1].v0_area);
}
} // namespace
