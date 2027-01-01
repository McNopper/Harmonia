#ifndef HARMONIA_SCENE_TEXTURE_HPP
#define HARMONIA_SCENE_TEXTURE_HPP

#include <volk/volk.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

#include "harmonia/DeviceContext.hpp"
#include "harmonia/core/CommandPool.hpp"
#include "harmonia/core/HostImageUpload.hpp"
#include "harmonia/core/Image.hpp"
#include "harmonia/core/Sampler.hpp"
#include "harmonia/core/VulkanHandle.hpp"
#include "harmonia/utils/ColorSpace.hpp"

namespace harmonia::scene {

/// Source color space of a texture asset.
/// Tokens are ASWF ColorInterop interop IDs (scene-referred set); only the
/// Rec.709/Rec.2020 related spaces are supported.
/// On load, all color data is converted to the scene's (linear) working color
/// space. Data maps (normal, ORM, roughness) use Data — no conversion applies.
enum class TextureColorSpace : std::uint8_t {
    Data = 0,        ///< "data"              — uninterpreted; no conversion
    SrgbRec709Scene, ///< "srgb_rec709_scene" — sRGB OETF, Rec.709 primaries
    LinRec709Scene,  ///< "lin_rec709_scene"  — linear, Rec.709 primaries
    LinRec2020Scene, ///< "lin_rec2020_scene" — linear, Rec.2020 primaries
    LinAcesCgScene,  ///< "lin_ap1_scene"     — linear, ACEScg AP1 primaries
};

/// Parse a ColorInterop interop ID.
/// Returns Data for unrecognised strings (safe fallback for data maps).
[[nodiscard]] inline TextureColorSpace parseTextureColorSpace(std::string_view name) noexcept {
    if (name == "srgb_rec709_scene")
        return TextureColorSpace::SrgbRec709Scene;
    if (name == "lin_rec709_scene")
        return TextureColorSpace::LinRec709Scene;
    if (name == "lin_rec2020_scene")
        return TextureColorSpace::LinRec2020Scene;
    if (name == "lin_ap1_scene")
        return TextureColorSpace::LinAcesCgScene;
    return TextureColorSpace::Data;
}

/// How a map's texture coordinates continue outside [0, 1]: the Aether `<map>_wrap_u` /
/// `<map>_wrap_v` tokens, mapped to the Vulkan address modes by `samplerSpec`.
enum class TextureAddressMode : std::uint8_t {
    Repeat = 0, ///< "repeat" — VK_SAMPLER_ADDRESS_MODE_REPEAT
    Clamp,      ///< "clamp"  — VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
    Border,     ///< "border" — VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, transparent black
    Mirror,     ///< "mirror" — VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT
};

/// Texel interpolation of a map: the Aether `<map>_filter` tokens.
enum class TextureFilter : std::uint8_t {
    Linear = 0, ///< "linear" — bilinear, trilinear mip selection, anisotropic (the scene default)
    Nearest,    ///< "nearest" — one texel: nearest magnification, minification and mip level, no anisotropy
};

/// The sampler-defining metadata of a map: its two wrap modes and its filter. The UV transform
/// and the projection of a map are shading-side (GpuTextureMeta); these three select the
/// VkSampler the map is sampled with, so a TextureSampling is the key of a SamplerCache.
struct TextureSampling {
    TextureAddressMode addressU = TextureAddressMode::Repeat;
    TextureAddressMode addressV = TextureAddressMode::Repeat;
    TextureFilter filter = TextureFilter::Linear;

    [[nodiscard]] constexpr bool operator==(const TextureSampling&) const noexcept = default;
    /// The identity lookup of a map: the sampling every texture had before the Aether metadata keys.
    [[nodiscard]] constexpr bool isDefault() const noexcept { return *this == TextureSampling{}; }
    /// The cache slot of this sampling: 4 x 4 wrap pairs, 2 filters.
    [[nodiscard]] constexpr std::size_t cacheIndex() const noexcept {
        return (static_cast<std::size_t>(addressU) * 4U + static_cast<std::size_t>(addressV)) * 2U +
               static_cast<std::size_t>(filter);
    }
};

/// The Vulkan address mode of an Aether wrap token.
[[nodiscard]] constexpr VkSamplerAddressMode vulkanAddressMode(TextureAddressMode mode) noexcept {
    switch (mode) {
    case TextureAddressMode::Repeat:
        return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case TextureAddressMode::Clamp:
        return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case TextureAddressMode::Border:
        return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case TextureAddressMode::Mirror:
        return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    }
    return VK_SAMPLER_ADDRESS_MODE_REPEAT;
}

/// The Vulkan sampler of a map with @p sampling: the scene's sampler with the address modes and
/// the filter replaced. `linear` keeps the scene sampler exactly — REPEAT x3 when both modes
/// repeat, bilinear magnification and minification, linear mipmaps, anisotropy `maxAnisotropy`
/// (the device limit, capped), the full LOD range, the opaque black border colour that repeat
/// never reads — so a map without metadata samples bit-identically to before. `border` reads the
/// transparent black border colour. `nearest` samples one texel: nearest magnification,
/// minification and mip level, and no anisotropy, which would blend several texels.
/// `maxAnisotropy` is `min(16, VkPhysicalDeviceLimits::maxSamplerAnisotropy)`.
[[nodiscard]] constexpr core::SamplerSpec samplerSpec(const TextureSampling& sampling,
                                                      float maxAnisotropy = 1.0F) noexcept {
    core::SamplerSpec spec{};
    spec.addressModeU = vulkanAddressMode(sampling.addressU);
    spec.addressModeV = vulkanAddressMode(sampling.addressV);
    spec.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    if (sampling.filter == TextureFilter::Linear) {
        spec.magFilter = VK_FILTER_LINEAR;
        spec.minFilter = VK_FILTER_LINEAR;
        spec.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        spec.anisotropyEnable = VK_TRUE;
        spec.maxAnisotropy = maxAnisotropy;
    } else {
        spec.magFilter = VK_FILTER_NEAREST;
        spec.minFilter = VK_FILTER_NEAREST;
        spec.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        spec.anisotropyEnable = VK_FALSE;
        spec.maxAnisotropy = 1.0F;
    }
    spec.borderColor =
        sampling.addressU == TextureAddressMode::Border || sampling.addressV == TextureAddressMode::Border
            ? VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK
            : VK_BORDER_COLOR_INT_OPAQUE_BLACK;
    return spec;
}

/// One VkSampler per distinct TextureSampling, created on first use and lent to every texture
/// with that sampling: the sampler cache of a scene (at most 4 x 4 x 2 = 32 samplers). The scene
/// owns the cache; it outlives every texture that borrowed from it.
class SamplerCache {
  public:
    static constexpr std::size_t kCapacity = 32;

    SamplerCache() = default;
    SamplerCache(SamplerCache&&) noexcept = default;
    SamplerCache& operator=(SamplerCache&&) noexcept = default;
    SamplerCache(const SamplerCache&) = delete;
    SamplerCache& operator=(const SamplerCache&) = delete;

    /// The sampler for @p sampling, created on first request. `debugName` prefixes the sampler's
    /// debug name with the sampling's tokens ("scene.sampler.repeat.clamp.nearest").
    [[nodiscard]] std::expected<VkSampler, VkResult>
    get(const DeviceContext& ctx, const TextureSampling& sampling, std::string_view debugName = {});

    /// The samplers created so far.
    [[nodiscard]] std::size_t size() const noexcept;

  private:
    std::array<core::UniqueSampler, kCapacity> m_samplers{};
};

/// The thread count OpenImageIO's worker pool reports (`OIIO::getattribute("threads")`),
/// or 0 when it reports none: what `configureImageIoThreads` last set, or the library's
/// default ("every logical CPU") before anything set it.
[[nodiscard]] unsigned imageIoThreads();

/// Cap OpenImageIO's worker threads at @p threads (`OIIO::attribute("threads")`; at least
/// one). Without it the library fans a large read or write out over every logical CPU. The
/// family's cap is `core::hostThreads()` (`HARMONIA_CPU_THREADS`: half of the machine and
/// at most eight by default); `App::bootstrap` applies it once, before any image is opened.
/// The count changes no decoded pixel: the pool only distributes the scanline stripes of an
/// image over threads, and a stripe decodes to the same bytes on any thread.
void configureImageIoThreads(unsigned threads);

class Texture {
  public:
    Texture() = default;
    ~Texture() noexcept = default;

    Texture(Texture&&) noexcept = default;
    Texture& operator=(Texture&&) noexcept = default;

    Texture(const Texture&) = delete;
    Texture& operator=(const Texture&) = delete;

    /// Upload pre-decoded pixels (RGBA8, already in render color space), with the default
    /// sampling; the texture owns its sampler.
    [[nodiscard]] static std::expected<Texture, VkResult> create(const DeviceContext& ctx,
                                                                 const core::CommandPool& cmdPool,
                                                                 std::span<const std::byte> pixels,
                                                                 std::uint32_t width,
                                                                 std::uint32_t height,
                                                                 std::string_view name = "",
                                                                 bool generateMipChain = true);

    /// Load a texture from a file and convert it to the scene's (linear) working color space.
    /// 8-bit sources upload as RGBA8; unconverted 16-bit integer sources retain RGBA16_UNORM;
    /// half/float sources and converted 16-bit colors upload as RGBA16_SFLOAT. No high-precision
    /// source passes through an 8-bit intermediate. `generateMipChain = false` uploads level 0
    /// only (for consumers that sample explicit LOD 0 exclusively).
    /// `sampling` is the map's wrap modes and filter (Aether `<map>_wrap_u`, `_wrap_v`, `_filter`).
    /// With a `samplers` cache the texture borrows its sampler from it — one VkSampler per
    /// distinct sampling, shared by every map with that sampling; without one it creates and
    /// owns its sampler.
    [[nodiscard]] static std::expected<Texture, VkResult>
    loadFromFile(const DeviceContext& ctx,
                 const core::CommandPool& cmdPool,
                 const std::filesystem::path& path,
                 TextureColorSpace colorSpace = TextureColorSpace::SrgbRec709Scene,
                 harmonia::utils::ColorSpace::WorkingColorSpace workingSpace =
                     harmonia::utils::ColorSpace::WorkingColorSpace::LinRec2020,
                 std::string_view name = "",
                 bool generateMipChain = true,
                 const TextureSampling& sampling = {},
                 SamplerCache* samplers = nullptr);

    [[nodiscard]] const core::Image& image() const noexcept { return m_image; }
    /// The sampler this texture is sampled with: owned here, or borrowed from a SamplerCache
    /// that outlives the texture.
    [[nodiscard]] VkSampler sampler() const noexcept {
        return m_ownedSampler.get() != VK_NULL_HANDLE ? m_ownedSampler.get() : m_borrowedSampler;
    }
    [[nodiscard]] const TextureSampling& sampling() const noexcept { return m_sampling; }
    [[nodiscard]] std::uint32_t width() const noexcept { return m_width; }
    [[nodiscard]] std::uint32_t height() const noexcept { return m_height; }
    [[nodiscard]] std::uint32_t mipLevels() const noexcept { return m_mipLevels; }

  private:
    /// Adopts an uploaded image as a texture. `borrowed` is a SamplerCache's sampler (then
    /// `uploaded.sampler` is empty); VK_NULL_HANDLE adopts the upload's own sampler.
    [[nodiscard]] static Texture adoptUpload(core::HostImageUpload&& uploaded,
                                             const DeviceContext& ctx,
                                             const std::string& name,
                                             const TextureSampling& sampling,
                                             VkSampler borrowed);

    /// Uploads one uncompressed level-0 format and generates its mip chain when supported.
    [[nodiscard]] static std::expected<Texture, VkResult> createWithFormat(const DeviceContext& ctx,
                                                                           const core::CommandPool& cmdPool,
                                                                           std::span<const std::byte> pixels,
                                                                           std::uint32_t width,
                                                                           std::uint32_t height,
                                                                           VkFormat format,
                                                                           std::string_view name,
                                                                           bool generateMipChain = true,
                                                                           const TextureSampling& sampling = {},
                                                                           SamplerCache* samplers = nullptr);

    core::Image m_image{};
    core::UniqueSampler m_ownedSampler;
    VkSampler m_borrowedSampler = VK_NULL_HANDLE;
    TextureSampling m_sampling{};
    std::uint32_t m_width{};
    std::uint32_t m_height{};
    std::uint32_t m_mipLevels{1};
};

} // namespace harmonia::scene

#endif // HARMONIA_SCENE_TEXTURE_HPP
