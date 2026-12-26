// test_rect_light_mis.cpp — real-shader GPU oracle for analytic rect light NEE/BSDF MIS pairing.
//
// Pre-registered model bounds (derived from independent float64 model verify_rect_mis_model.py
// and run_rect_preverify2.py BEFORE touching production radiance code, N = 262144 per branch):
//   Q_lum reference (float64 900x900 area quad):
//     cfg0 (rough .25, baseW 0.0): Q = 0.105977, post-fix sum = 0.10589 (z = -1.35),
//                                  pre-fix (Li*cosL on BSDF hit) sum = 0.09406 (-11.24%, z = -210).
//     cfg1 (rough .35, baseW 0.0): Q = 0.069175, post-fix sum = 0.06912 (z = -1.18),
//                                  pre-fix sum = 0.06405 (-7.40%, z = -139).
//     cfg2 (rough .30, baseW 0.8): Q = 0.185956, post-fix sum = 0.18584 (z = -1.07),
//                                  pre-fix sum = 0.17496 (-5.92%, z = -125).
//     cfg3 (rough .50, baseW 0.3): Q = 0.065138, post-fix sum = 0.06509 (z = -1.51),
//                                  pre-fix sum = 0.06319 (-2.98%, z = -68).
//   Negative control (force deltaChain = true on BSDF side) overshoots Q by +43%..+84%
//   (|diff|/max(12*SE, 3%Q) ratio 14.5..23.6 -> assert > that bound).

#include <volk/volk.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <vector>

#include "fixtures/ShaderDispatchFixture.hpp"
#include "harmonia/GpuTypes.hpp"
#include "harmonia/core/ShaderModule.hpp"
#include "harmonia/core/VulkanHandle.hpp"

namespace {

constexpr std::size_t kRows = 20U;

struct PushConstants16 {
    VkDeviceAddress outputs{};
    std::uint32_t pad0{};
    std::uint32_t pad1{};
};
static_assert(sizeof(PushConstants16) == 16U);

class RectLightMisFixture : public ShaderDispatchFixture {
  protected:
    [[nodiscard]] std::vector<sm::float4> runRows() {
        const auto& ctx = deviceCtx();
        struct Output {
            VmaAllocator allocator{};
            VkBuffer buffer{};
            VmaAllocation allocation{};
            void* mapped{};
            ~Output() {
                if (buffer) {
                    vmaDestroyBuffer(allocator, buffer, allocation);
                }
            }
        } out;
        out.allocator = ctx.allocator;

        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = kRows * sizeof(sm::float4);
        bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        VmaAllocationCreateInfo aci{};
        aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
        aci.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
        VmaAllocationInfo mai{};
        EXPECT_EQ(vmaCreateBuffer(ctx.allocator, &bci, &aci, &out.buffer, &out.allocation, &mai), VK_SUCCESS);
        out.mapped = mai.pMappedData;
        if (out.mapped == nullptr) {
            return {};
        }
        std::memset(out.mapped, 0xCD, bci.size);
        EXPECT_EQ(vmaFlushAllocation(ctx.allocator, out.allocation, 0, VK_WHOLE_SIZE), VK_SUCCESS);

        VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PushConstants16)};
        VkPipelineLayoutCreateInfo plci{};
        plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        plci.pushConstantRangeCount = 1;
        plci.pPushConstantRanges = &range;
        VkPipelineLayout rawLayout{};
        EXPECT_EQ(vkCreatePipelineLayout(ctx.device, &plci, nullptr, &rawLayout), VK_SUCCESS);
        const harmonia::core::UniquePipelineLayout layout{ctx.device, rawLayout};

        const auto loaded = harmonia::core::createShaderModule(
            ctx.device, std::filesystem::path(HARMONIA_TEST_SHADER_DIR) / "rect_light_mis_test.spv");
        EXPECT_TRUE(loaded.has_value());
        if (!loaded.has_value()) {
            return {};
        }
        const harmonia::core::UniqueShaderModule module{ctx.device, *loaded};
        VkComputePipelineCreateInfo cpci{};
        cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cpci.layout = layout;
        cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpci.stage.module = module;
        cpci.stage.pName = "main";
        VkPipeline rawPipeline{};
        EXPECT_EQ(vkCreateComputePipelines(ctx.device, VK_NULL_HANDLE, 1, &cpci, nullptr, &rawPipeline), VK_SUCCESS);
        const harmonia::core::UniquePipeline pipeline{ctx.device, rawPipeline};

        const VkBufferDeviceAddressInfo bai{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, nullptr, out.buffer};
        const VkDeviceAddress addr = vkGetBufferDeviceAddress(ctx.device, &bai);
        PushConstants16 pc{};
        pc.outputs = addr;

        const auto cmd = commandPool().beginOneShot();
        EXPECT_TRUE(cmd.has_value());
        if (!cmd.has_value()) {
            return {};
        }
        vkCmdBindPipeline(*cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdPushConstants(*cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PushConstants16), &pc);
        vkCmdDispatch(*cmd, static_cast<std::uint32_t>(kRows), 1, 1);
        VkMemoryBarrier2 mb{};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
        mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        mb.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
        mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        VkDependencyInfo di{};
        di.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        di.memoryBarrierCount = 1;
        di.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(*cmd, &di);
        const VkResult endRes = commandPool().endOneShot(*cmd);
        EXPECT_EQ(endRes, VK_SUCCESS);
        if (endRes != VK_SUCCESS) {
            return {};
        }
        EXPECT_EQ(vmaInvalidateAllocation(ctx.allocator, out.allocation, 0, VK_WHOLE_SIZE), VK_SUCCESS);
        const auto* p = static_cast<const sm::float4*>(out.mapped);
        return std::vector<sm::float4>{p, p + kRows};
    }
};

TEST_F(RectLightMisFixture, RectLightNeeAndBsdfMisSumToQuadratureUnbiasedly) {
    const auto v = runRows();
    ASSERT_EQ(v.size(), kRows);

    static const char* names[4] = {"pureSpec r=0.25", "pureSpec r=0.35", "glossDiff b=0.8", "r=0.5 b=0.3"};
    for (int c = 0; c < 4; ++c) {
        SCOPED_TRACE(names[c]);
        const float mNee = v[4 * c + 0].x;
        const float seNee = v[4 * c + 0].y;
        const float mBsdf = v[4 * c + 1].x;
        const float seBsdf = v[4 * c + 1].y;
        const float mBad = v[4 * c + 2].x;
        const float seBad = v[4 * c + 2].y;
        const float q = v[4 * c + 3].x;

        const float sum = mNee + mBsdf;
        const float seTot = std::hypot(seNee, seBsdf);
        const float bound = 5.0F * seTot + 0.005F * q;
        std::cout << "RECT_MIS " << names[c] << " Q=" << q << " M_nee=" << mNee << " M_bsdf=" << mBsdf << " sum=" << sum
                  << " diff=" << (sum - q) << " seTot=" << seTot << " z=" << ((sum - q) / seTot) << " bound=" << bound
                  << "\n";
        EXPECT_GT(q, 0.01F);
        EXPECT_TRUE(std::isfinite(sum) && std::isfinite(seTot));
        EXPECT_NEAR(sum, q, bound) << "NEE + BSDF-hit balance-heuristic MIS must equal direct integral Q";

        // Negative control: wrong MIS weights (deltaChain forced true on BSDF side) must be detected.
        const float sumBad = mNee + mBad;
        const float seBadTot = std::hypot(seNee, seBad);
        const float negBound = std::max(12.0F * seBadTot, 0.03F * q);
        std::cout << "RECT_MIS_NEG " << names[c] << " sumBad-Q=" << (sumBad - q) << " rel=" << ((sumBad - q) / q)
                  << " negBound=" << negBound << "\n";
        EXPECT_GT(std::abs(sumBad - q), negBound) << "negative control wrong MIS weights must be rejected";
    }

    // Oracle 1: emitted radiance of a Lambertian rect panel independent of angle (pre-fix Li*cosL fails).
    for (int i = 0; i < 4; ++i) {
        SCOPED_TRACE(i);
        const auto& r = v[16 + i];
        std::cout << "RECT_RADIANCE_ANGLE i=" << i << " maxRelErr=" << r.x << " cosL=" << r.y << " hit=" << r.z
                  << " valLum=" << r.w << "\n";
        EXPECT_FLOAT_EQ(r.z, 1.0F) << "test ray must hit inside rect panel";
        EXPECT_GT(r.y, 0.4F);
        EXPECT_LT(r.y, 0.99F) << "ray must be genuinely oblique to panel normal (cosL != 1)";
        EXPECT_NEAR(r.x, 0.0F, 1.0e-4F) << "emitted radiance Li must not be multiplied by cosL";
    }
}

} // namespace
