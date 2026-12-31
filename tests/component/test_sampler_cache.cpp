// The sampler cache of a scene (scene/Texture.hpp): one VkSampler per distinct TextureSampling
// (wrap modes and filter of a map), created on first use and reused; the default sampling is the
// sampler every texture had before the Aether metadata keys; a texture loaded through the cache
// borrows its sampler and shares it with every map of the same sampling.

#include <array>
#include <cstdint>
#include <filesystem>
#include <gtest/gtest.h>
#include <set>
#include <utility>
#include <vector>

#include "fixtures/VulkanTestFixture.hpp"
#include "harmonia/core/Sampler.hpp"
#include "harmonia/scene/Texture.hpp"

namespace {

namespace sampling = harmonia::scene;
namespace core = harmonia::core;
using sampling::SamplerCache;
using sampling::Texture;
using sampling::TextureAddressMode;
using sampling::TextureFilter;
using sampling::TextureSampling;

std::filesystem::path fixture(const char* file) {
    return std::filesystem::path(HARMONIA_TEST_ASSETS_DIR) / "dds" / file;
}

} // namespace

/// The default sampling is exactly the former shared scene sampler (sceneSamplerSpec of
/// Texture.cpp before the metadata keys): a map without metadata samples bit-identically.
TEST(SamplerSpec, DefaultIsTheFormerSceneSampler) {
    const core::SamplerSpec spec = sampling::samplerSpec(TextureSampling{}, 16.0F);
    const VkSamplerCreateInfo info = core::makeSamplerCreateInfo(spec);
    EXPECT_EQ(info.addressModeU, VK_SAMPLER_ADDRESS_MODE_REPEAT);
    EXPECT_EQ(info.addressModeV, VK_SAMPLER_ADDRESS_MODE_REPEAT);
    EXPECT_EQ(info.addressModeW, VK_SAMPLER_ADDRESS_MODE_REPEAT);
    EXPECT_EQ(info.magFilter, VK_FILTER_LINEAR);
    EXPECT_EQ(info.minFilter, VK_FILTER_LINEAR);
    EXPECT_EQ(info.mipmapMode, VK_SAMPLER_MIPMAP_MODE_LINEAR);
    EXPECT_EQ(info.anisotropyEnable, VK_TRUE);
    EXPECT_FLOAT_EQ(info.maxAnisotropy, 16.0F);
    EXPECT_EQ(info.borderColor, VK_BORDER_COLOR_INT_OPAQUE_BLACK);
    EXPECT_FLOAT_EQ(info.mipLodBias, 0.0F);
    EXPECT_FLOAT_EQ(info.minLod, 0.0F);
    EXPECT_EQ(info.maxLod, VK_LOD_CLAMP_NONE);
    EXPECT_EQ(info.compareEnable, VK_FALSE);
    EXPECT_EQ(info.unnormalizedCoordinates, VK_FALSE);
}

/// The wrap tokens and the filter of the Aether format map onto the Vulkan sampler as the README
/// states: clamp extends the edge, border is transparent black, mirror mirrors, nearest is one
/// texel with no anisotropy; every other parameter is the scene sampler's.
TEST(SamplerSpec, WrapAndFilterTokensMapOntoTheSampler) {
    TextureSampling clamp{.addressU = TextureAddressMode::Clamp};
    VkSamplerCreateInfo info = core::makeSamplerCreateInfo(sampling::samplerSpec(clamp, 16.0F));
    EXPECT_EQ(info.addressModeU, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    EXPECT_EQ(info.addressModeV, VK_SAMPLER_ADDRESS_MODE_REPEAT);
    EXPECT_EQ(info.magFilter, VK_FILTER_LINEAR);
    EXPECT_EQ(info.anisotropyEnable, VK_TRUE);

    TextureSampling border{.addressV = TextureAddressMode::Border};
    info = core::makeSamplerCreateInfo(sampling::samplerSpec(border, 16.0F));
    EXPECT_EQ(info.addressModeV, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
    EXPECT_EQ(info.borderColor, VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK);

    TextureSampling mirror{.addressU = TextureAddressMode::Mirror, .addressV = TextureAddressMode::Mirror};
    info = core::makeSamplerCreateInfo(sampling::samplerSpec(mirror, 16.0F));
    EXPECT_EQ(info.addressModeU, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT);
    EXPECT_EQ(info.addressModeV, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT);
    EXPECT_EQ(info.borderColor, VK_BORDER_COLOR_INT_OPAQUE_BLACK);

    TextureSampling nearest{.filter = TextureFilter::Nearest};
    info = core::makeSamplerCreateInfo(sampling::samplerSpec(nearest, 16.0F));
    EXPECT_EQ(info.magFilter, VK_FILTER_NEAREST);
    EXPECT_EQ(info.minFilter, VK_FILTER_NEAREST);
    EXPECT_EQ(info.mipmapMode, VK_SAMPLER_MIPMAP_MODE_NEAREST);
    EXPECT_EQ(info.anisotropyEnable, VK_FALSE);
    EXPECT_FLOAT_EQ(info.maxAnisotropy, 1.0F);
    EXPECT_EQ(info.addressModeU, VK_SAMPLER_ADDRESS_MODE_REPEAT);
}

/// The 4 x 4 x 2 samplings have 32 distinct cache slots: every combination is its own sampler.
TEST(SamplerSpec, EverySamplingHasItsOwnCacheSlot) {
    std::set<std::size_t> slots;
    for (TextureAddressMode u : {TextureAddressMode::Repeat,
                                 TextureAddressMode::Clamp,
                                 TextureAddressMode::Border,
                                 TextureAddressMode::Mirror}) {
        for (TextureAddressMode v : {TextureAddressMode::Repeat,
                                     TextureAddressMode::Clamp,
                                     TextureAddressMode::Border,
                                     TextureAddressMode::Mirror}) {
            for (TextureFilter f : {TextureFilter::Linear, TextureFilter::Nearest}) {
                const TextureSampling s{.addressU = u, .addressV = v, .filter = f};
                EXPECT_TRUE(slots.insert(s.cacheIndex()).second) << "two samplings share a cache slot";
                EXPECT_LT(s.cacheIndex(), SamplerCache::kCapacity);
            }
        }
    }
    EXPECT_EQ(slots.size(), 32U);
    EXPECT_TRUE(TextureSampling{}.isDefault());
    EXPECT_FALSE(TextureSampling{.filter = TextureFilter::Nearest}.isDefault());
}

TEST_F(VulkanFixture, SamplerCache_CreatesOneSamplerPerSamplingAndReusesIt) {
    SamplerCache cache;
    ASSERT_EQ(cache.size(), 0U);

    auto first = cache.get(deviceCtx(), TextureSampling{}, "test");
    auto again = cache.get(deviceCtx(), TextureSampling{}, "test");
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(again.has_value());
    EXPECT_EQ(*first, *again) << "the default sampling is one sampler";
    EXPECT_EQ(cache.size(), 1U);

    const TextureSampling clampU{.addressU = TextureAddressMode::Clamp};
    auto clamp = cache.get(deviceCtx(), clampU);
    ASSERT_TRUE(clamp.has_value());
    EXPECT_NE(*clamp, *first) << "another sampling is another sampler";
    EXPECT_EQ(cache.size(), 2U);
    auto clampAgain = cache.get(deviceCtx(), clampU);
    ASSERT_TRUE(clampAgain.has_value());
    EXPECT_EQ(*clampAgain, *clamp);
    EXPECT_EQ(cache.size(), 2U) << "the second request created nothing";

    // Every one of the 32 samplings is a distinct, valid sampler; none is created twice.
    std::set<VkSampler> handles{*first, *clamp};
    for (TextureAddressMode u : {TextureAddressMode::Repeat,
                                 TextureAddressMode::Clamp,
                                 TextureAddressMode::Border,
                                 TextureAddressMode::Mirror}) {
        for (TextureAddressMode v : {TextureAddressMode::Repeat,
                                     TextureAddressMode::Clamp,
                                     TextureAddressMode::Border,
                                     TextureAddressMode::Mirror}) {
            for (TextureFilter f : {TextureFilter::Linear, TextureFilter::Nearest}) {
                auto sampler = cache.get(deviceCtx(), TextureSampling{.addressU = u, .addressV = v, .filter = f});
                ASSERT_TRUE(sampler.has_value());
                EXPECT_NE(*sampler, VK_NULL_HANDLE);
                handles.insert(*sampler);
            }
        }
    }
    EXPECT_EQ(handles.size(), 32U);
    EXPECT_EQ(cache.size(), 32U);

    // A cache owns its samplers: a second cache starts empty and creates its own.
    SamplerCache other;
    EXPECT_EQ(other.size(), 0U);
    auto independent = other.get(deviceCtx(), TextureSampling{});
    ASSERT_TRUE(independent.has_value());
    EXPECT_NE(*independent, *first);
    EXPECT_EQ(other.size(), 1U);
}

TEST_F(VulkanFixture, Texture_BorrowsItsSamplerFromTheCacheAndSharesIt) {
    SamplerCache cache;
    const auto path = fixture("bc7_checker16.dds");

    auto first = Texture::loadFromFile(deviceCtx(),
                                       commandPool(),
                                       path,
                                       sampling::TextureColorSpace::Data,
                                       harmonia::utils::ColorSpace::WorkingColorSpace::LinRec2020,
                                       "test.a",
                                       true,
                                       TextureSampling{},
                                       &cache);
    auto second = Texture::loadFromFile(deviceCtx(),
                                        commandPool(),
                                        path,
                                        sampling::TextureColorSpace::Data,
                                        harmonia::utils::ColorSpace::WorkingColorSpace::LinRec2020,
                                        "test.b",
                                        true,
                                        TextureSampling{},
                                        &cache);
    const TextureSampling clampU{.addressU = TextureAddressMode::Clamp, .filter = TextureFilter::Nearest};
    auto clamped = Texture::loadFromFile(deviceCtx(),
                                         commandPool(),
                                         path,
                                         sampling::TextureColorSpace::Data,
                                         harmonia::utils::ColorSpace::WorkingColorSpace::LinRec2020,
                                         "test.c",
                                         true,
                                         clampU,
                                         &cache);
    ASSERT_TRUE(first.has_value()) << static_cast<int>(first.error());
    ASSERT_TRUE(second.has_value()) << static_cast<int>(second.error());
    ASSERT_TRUE(clamped.has_value()) << static_cast<int>(clamped.error());

    // The two default textures share one sampler — the cache's — and the cache holds exactly two.
    const auto cachedDefault = cache.get(deviceCtx(), TextureSampling{});
    const auto cachedClamp = cache.get(deviceCtx(), clampU);
    ASSERT_TRUE(cachedDefault.has_value());
    ASSERT_TRUE(cachedClamp.has_value());
    EXPECT_EQ(first->sampler(), second->sampler());
    EXPECT_EQ(first->sampler(), *cachedDefault);
    EXPECT_EQ(clamped->sampler(), *cachedClamp);
    EXPECT_NE(clamped->sampler(), first->sampler());
    EXPECT_EQ(cache.size(), 2U) << "three loads, two samplings, two samplers";
    EXPECT_EQ(first->sampling(), TextureSampling{});
    EXPECT_EQ(clamped->sampling(), clampU);

    // Without a cache a texture creates and owns its sampler; the cache is untouched.
    auto owned = Texture::loadFromFile(deviceCtx(),
                                       commandPool(),
                                       path,
                                       sampling::TextureColorSpace::Data,
                                       harmonia::utils::ColorSpace::WorkingColorSpace::LinRec2020,
                                       "test.owned");
    ASSERT_TRUE(owned.has_value()) << static_cast<int>(owned.error());
    EXPECT_NE(owned->sampler(), VK_NULL_HANDLE);
    EXPECT_NE(owned->sampler(), first->sampler()) << "an owned sampler is not a cached one";
    EXPECT_EQ(owned->sampling(), TextureSampling{});
    EXPECT_EQ(cache.size(), 2U);

    // A moved texture keeps its borrowed sampler: the scene owns the cache, the texture moves.
    Texture moved = std::move(*first);
    EXPECT_EQ(moved.sampler(), *cachedDefault);
}
