#include "harmonia/presentation/ImageCapture.hpp"

#include <OpenImageIO/imageio.h>
#include <cmath>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <slang-math/slang-math.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "harmonia/core/Buffer.hpp"
#include "harmonia/core/Logger.hpp"
#include "harmonia/utils/Aces.hpp"
#include "harmonia/utils/ColorSpace.hpp"
#include "harmonia/utils/ToneMapping.hpp"

namespace harmonia::presentation::ImageCapture {
namespace {

// Copies the RGBA32F scene-output image (in VK_IMAGE_LAYOUT_GENERAL) into a
// host-visible read-back buffer and restores the image to VK_IMAGE_LAYOUT_GENERAL.
// The source may have been written by shader, color-attachment, or transfer
// stages depending on whether the host reads the raw HDR target or the copied
// scene-output buffer.
[[nodiscard]] std::expected<core::Buffer, VkResult>
readBackHdr(const DeviceContext& ctx, const core::CommandPool& pool, const core::Image& hdrImage) {
    const std::uint32_t width = hdrImage.extent().width;
    const std::uint32_t height = hdrImage.extent().height;
    const VkDeviceSize byteSize =
        static_cast<VkDeviceSize>(width) * static_cast<VkDeviceSize>(height) * sizeof(float) * 4U;

    auto readback = core::Buffer::create(
        ctx, byteSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VMA_MEMORY_USAGE_AUTO_PREFER_HOST, "harmonia.hdr.readback");
    if (!readback) {
        return std::unexpected(readback.error());
    }

    auto cmd = pool.beginOneShot();
    if (!cmd) {
        return std::unexpected(cmd.error());
    }

    hdrImage.transition(*cmd,
                        VK_IMAGE_LAYOUT_GENERAL,
                        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                        VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                            VK_ACCESS_2_TRANSFER_WRITE_BIT,
                        VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                        VK_ACCESS_2_TRANSFER_READ_BIT);

    const VkBufferImageCopy copyRegion{
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource =
            VkImageSubresourceLayers{
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
        .imageOffset = VkOffset3D{0, 0, 0},
        .imageExtent = VkExtent3D{width, height, 1},
    };
    vkCmdCopyImageToBuffer(
        *cmd, hdrImage.handle(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback->handle(), 1, &copyRegion);

    hdrImage.transition(*cmd,
                        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        VK_IMAGE_LAYOUT_GENERAL,
                        VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                        VK_ACCESS_2_TRANSFER_READ_BIT,
                        VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                        VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_SHADER_READ_BIT);

    if (const VkResult result = pool.endOneShot(*cmd); result != VK_SUCCESS) {
        return std::unexpected(result);
    }
    return readback;
}

} // namespace

std::optional<std::string> sceneExrContainerViolation(const std::filesystem::path& path) {
    // OIIO resolves the writer from the file extension; no file is opened here.
    const OIIO::ImageOutput::unique_ptr out = OIIO::ImageOutput::create(path.string());
    if (!out) {
        return std::format("no OpenImageIO writer for '{}' — the scene-referred capture must be written "
                           "as OpenEXR (scene-linear float, chromaticities-tagged)",
                           path.string());
    }
    const char* formatName = out->format_name();
    if (std::string_view(formatName) != "openexr") {
        return std::format("'{}' resolves to the '{}' writer, but the scene-referred capture must be "
                           "written as OpenEXR — a '{}' container cannot carry the scene-linear "
                           "chromaticities metadata or full float precision",
                           path.string(),
                           formatName,
                           formatName);
    }
    return std::nullopt;
}

bool savePng(const DeviceContext& ctx,
             const core::CommandPool& pool,
             const core::Image& hdrImage,
             const std::filesystem::path& path,
             utils::ColorSpace::WorkingColorSpace workingSpace,
             Tonemapper toneMapper) {
    if (!ctx.isValid() || !hdrImage.isValid()) {
        return false;
    }

    vkDeviceWaitIdle(ctx.device);
    const std::uint32_t width = hdrImage.extent().width;
    const std::uint32_t height = hdrImage.extent().height;

    auto readback = readBackHdr(ctx, pool, hdrImage);
    if (!readback) {
        core::Logger::error("harmonia::presentation::ImageCapture::savePng: read-back failed: VkResult {}",
                            static_cast<int>(readback.error()));
        return false;
    }

    // Apply the selected view transform and pack into contiguous R8G8B8. All
    // non-full-ACES operators take linear Rec.2020 input and produce linear Rec.709.
    const auto* src = static_cast<const float*>(readback->mappedData());
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 3U);

    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::size_t srcIdx = (static_cast<std::size_t>(y) * width + x) * 4U;
            sm::float3 hdr(src[srcIdx + 0], src[srcIdx + 1], src[srcIdx + 2]);
            sm::float3 sdrGamma;
            if (toneMapper == Tonemapper::eACES10SDRVideo) {
                const sm::float3 ap1 = utils::ColorSpace::convertLinearRgb(
                    hdr, workingSpace, utils::ColorSpace::WorkingColorSpace::LinAcesCg);
                sdrGamma = utils::Aces::aces10SdrVideoToSrgbFromAcesCg(ap1);
            } else {
                hdr = utils::ColorSpace::convertLinearRgb(
                    hdr, workingSpace, utils::ColorSpace::WorkingColorSpace::LinRec2020);
                sm::float3 sdrLinear;
                switch (toneMapper) {
                case Tonemapper::eAgX:
                    sdrLinear = utils::ToneMapping::agxFittedSDR(hdr);
                    break;
                case Tonemapper::eReinhard:
                    sdrLinear =
                        sm::saturate(utils::ToneMapping::reinhardLuminance(utils::ColorSpace::rec2020ToRec709(hdr)));
                    break;
                case Tonemapper::eHable:
                    sdrLinear = sm::saturate(utils::ToneMapping::hableFilmic(utils::ColorSpace::rec2020ToRec709(hdr)));
                    break;
                default:
                    sdrLinear = utils::ToneMapping::acesFittedSDR(hdr);
                    break;
                }
                sdrGamma = utils::ColorSpace::linearRec709ToSrgb(sdrLinear);
            }
            const sm::float3 clamped = sm::clamp(sdrGamma, sm::float3{0.f, 0.f, 0.f}, sm::float3{1.f, 1.f, 1.f});
            const std::size_t dstIdx = (static_cast<std::size_t>(y) * width + x) * 3U;
            pixels[dstIdx + 0] = static_cast<std::uint8_t>(std::lround(clamped.r * 255.f));
            pixels[dstIdx + 1] = static_cast<std::uint8_t>(std::lround(clamped.g * 255.f));
            pixels[dstIdx + 2] = static_cast<std::uint8_t>(std::lround(clamped.b * 255.f));
        }
    }

    const int stride = static_cast<int>(width) * 3;
    OIIO::ImageSpec spec(static_cast<int>(width), static_cast<int>(height), 3, OIIO::TypeDesc::UINT8);
    auto out = OIIO::ImageOutput::create(path.string());
    if (!out || !out->open(path.string(), spec)) {
        core::Logger::error("harmonia::presentation::ImageCapture::savePng: OIIO failed to open '{}': {}",
                            path.string(),
                            OIIO::geterror());
        return false;
    }
    out->write_image(OIIO::TypeDesc::UINT8, pixels.data(), OIIO::AutoStride, static_cast<OIIO::stride_t>(stride));
    out->close();
    core::Logger::info("Saved tone-mapped PNG to {}", path.string());
    return true;
}

bool saveExr([[maybe_unused]] const DeviceContext& ctx,
             [[maybe_unused]] const core::CommandPool& pool,
             [[maybe_unused]] const core::Image& hdrImage,
             const std::filesystem::path& path,
             [[maybe_unused]] utils::ColorSpace::WorkingColorSpace workingSpace) {
    // H-05 seam guard: refuse containers that cannot honour the scene-referred
    // EXR contract BEFORE any device work — the artifact would silently lose
    // float precision and the chromaticities metadata parity tools rely on.
    if (const auto violation = sceneExrContainerViolation(path)) {
        core::Logger::error("harmonia::presentation::ImageCapture::saveExr: {}", *violation);
        return false;
    }

    if (!ctx.isValid() || !hdrImage.isValid()) {
        return false;
    }

    vkDeviceWaitIdle(ctx.device);

    auto readback = readBackHdr(ctx, pool, hdrImage);
    if (!readback) {
        core::Logger::error("harmonia::presentation::ImageCapture::saveExr: read-back failed: VkResult {}",
                            static_cast<int>(readback.error()));
        return false;
    }

    const int w = static_cast<int>(hdrImage.extent().width);
    const int h = static_cast<int>(hdrImage.extent().height);

    // Rec.2020/Rec.709 D65 or ACEScg AP1 with the ACES D60 white point.
    const float chromaRec2020[8] = {0.708f, 0.292f, 0.170f, 0.797f, 0.131f, 0.046f, 0.3127f, 0.3290f};
    const float chromaRec709[8] = {0.640f, 0.330f, 0.300f, 0.600f, 0.150f, 0.060f, 0.3127f, 0.3290f};
    const float chromaAp1[8] = {0.713f, 0.293f, 0.165f, 0.830f, 0.128f, 0.044f, 0.32168f, 0.33767f};
    const float* chroma = chromaRec2020;
    if (workingSpace == utils::ColorSpace::WorkingColorSpace::LinRec709)
        chroma = chromaRec709;
    else if (workingSpace == utils::ColorSpace::WorkingColorSpace::LinAcesCg)
        chroma = chromaAp1;

    OIIO::ImageSpec spec(w, h, 3, OIIO::TypeDesc::FLOAT);
    spec.attribute("chromaticities", OIIO::TypeDesc(OIIO::TypeDesc::FLOAT, 8), chroma);

    auto out = OIIO::ImageOutput::create(path.string());
    if (!out || !out->open(path.string(), spec)) {
        core::Logger::error("harmonia::presentation::ImageCapture::saveExr: OIIO failed to open '{}': {}",
                            path.string(),
                            OIIO::geterror());
        return false;
    }

    // H-05 seam guard: the scene-linear contract rides on the chromaticities
    // header — refuse an EXR the writer would produce without it (a downstream
    // tool would have to guess the primaries).
    if (out->spec().find_attribute("chromaticities") == nullptr) {
        core::Logger::error(
            "harmonia::presentation::ImageCapture::saveExr: writer dropped the scene-linear chromaticities "
            "attribute for '{}' — refusing an untagged EXR",
            path.string());
        out->close();
        return false;
    }

    // Source buffer is RGBA32F; write only RGB (3 channels) with correct x-stride.
    const auto* src = static_cast<const float*>(readback->mappedData());
    const OIIO::stride_t xstride = static_cast<OIIO::stride_t>(4 * sizeof(float));
    out->write_image(OIIO::TypeDesc::FLOAT, src, xstride);
    out->close();
    core::Logger::info("Saved HDR EXR to {}", path.string());
    return true;
}

bool saveExrAov(const DeviceContext& ctx,
                const core::CommandPool& pool,
                const core::Image& hdrImage,
                std::span<const float> buckets,
                const std::filesystem::path& path,
                utils::ColorSpace::WorkingColorSpace workingSpace) {
    if (const auto violation = sceneExrContainerViolation(path)) {
        core::Logger::error("harmonia::presentation::ImageCapture::saveExrAov: {}", *violation);
        return false;
    }
    if (!ctx.isValid() || !hdrImage.isValid()) {
        return false;
    }
    const int w = static_cast<int>(hdrImage.extent().width);
    const int h = static_cast<int>(hdrImage.extent().height);
    const std::size_t pixelCount = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    // Each pixel carries 8 buckets x RGB = 24 floats (index pixel*8 + bucket, RGB per bucket).
    if (buckets.size() != pixelCount * 24) {
        core::Logger::error("harmonia::presentation::ImageCapture::saveExrAov: bucket count {} != width*height*24 ({})",
                            buckets.size(),
                            pixelCount * 24);
        return false;
    }

    vkDeviceWaitIdle(ctx.device);
    auto readback = readBackHdr(ctx, pool, hdrImage);
    if (!readback) {
        core::Logger::error("harmonia::presentation::ImageCapture::saveExrAov: read-back failed: VkResult {}",
                            static_cast<int>(readback.error()));
        return false;
    }
    const auto* beauty = static_cast<const float*>(readback->mappedData());

    // Rec.2020/Rec.709 D65 or ACEScg AP1 with the ACES D60 white point (same tagging as saveExr).
    const float chromaRec2020[8] = {0.708f, 0.292f, 0.170f, 0.797f, 0.131f, 0.046f, 0.3127f, 0.3290f};
    const float chromaRec709[8] = {0.640f, 0.330f, 0.300f, 0.600f, 0.150f, 0.060f, 0.3127f, 0.3290f};
    const float chromaAp1[8] = {0.713f, 0.293f, 0.165f, 0.830f, 0.128f, 0.044f, 0.32168f, 0.33767f};
    const float* chroma = chromaRec2020;
    if (workingSpace == utils::ColorSpace::WorkingColorSpace::LinRec709)
        chroma = chromaRec709;
    else if (workingSpace == utils::ColorSpace::WorkingColorSpace::LinAcesCg)
        chroma = chromaAp1;

    // Combined (beauty) + the eight Cycles-compatible passes, each RGB -> 27 interleaved channels.
    OIIO::ImageSpec spec(w, h, 27, OIIO::TypeDesc::FLOAT);
    spec.channelnames = {"Combined.R", "Combined.G", "Combined.B",
                         "DiffDir.R",  "DiffDir.G",  "DiffDir.B",
                         "DiffInd.R",  "DiffInd.G",  "DiffInd.B",
                         "GlossDir.R", "GlossDir.G", "GlossDir.B",
                         "GlossInd.R", "GlossInd.G", "GlossInd.B",
                         "TransDir.R", "TransDir.G", "TransDir.B",
                         "TransInd.R", "TransInd.G", "TransInd.B",
                         "Env.R",      "Env.G",      "Env.B",
                         "Emit.R",     "Emit.G",     "Emit.B"};
    spec.attribute("chromaticities", OIIO::TypeDesc(OIIO::TypeDesc::FLOAT, 8), chroma);

    auto out = OIIO::ImageOutput::create(path.string());
    if (!out || !out->open(path.string(), spec)) {
        core::Logger::error("harmonia::presentation::ImageCapture::saveExrAov: OIIO failed to open '{}': {}",
                            path.string(),
                            OIIO::geterror());
        return false;
    }
    if (out->spec().find_attribute("chromaticities") == nullptr) {
        core::Logger::error(
            "harmonia::presentation::ImageCapture::saveExrAov: writer dropped the scene-linear chromaticities "
            "attribute for '{}' — refusing an untagged EXR",
            path.string());
        out->close();
        return false;
    }

    // Interleave Combined (beauty, RGBA readback -> RGB) + the 8 buckets (RGB each) per pixel.
    std::vector<float> interleaved(pixelCount * 27);
    for (std::size_t p = 0; p < pixelCount; ++p) {
        float* d = interleaved.data() + p * 27;
        d[0] = beauty[p * 4 + 0];
        d[1] = beauty[p * 4 + 1];
        d[2] = beauty[p * 4 + 2];
        for (std::size_t k = 0; k < 8; ++k) {
            const float* b = buckets.data() + p * 24 + k * 3;
            d[3 + k * 3 + 0] = b[0];
            d[3 + k * 3 + 1] = b[1];
            d[3 + k * 3 + 2] = b[2];
        }
    }
    const OIIO::stride_t xstride = static_cast<OIIO::stride_t>(27 * sizeof(float));
    out->write_image(OIIO::TypeDesc::FLOAT, interleaved.data(), xstride);
    out->close();
    core::Logger::info("Saved AOV EXR to {}", path.string());
    return true;
}

bool saveSdrPng(const DeviceContext& ctx,
                const core::CommandPool& pool,
                const core::Image& sdrImage,
                const std::filesystem::path& path,
                bool swapRB) {
    if (!ctx.isValid() || !sdrImage.isValid()) {
        return false;
    }
    vkDeviceWaitIdle(ctx.device);

    const std::uint32_t width = sdrImage.extent().width;
    const std::uint32_t height = sdrImage.extent().height;
    const VkDeviceSize byteSize = static_cast<VkDeviceSize>(width) * height * 4U; // 8-bit RGBA

    auto readback = core::Buffer::create(
        ctx, byteSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VMA_MEMORY_USAGE_AUTO_PREFER_HOST, "harmonia.sdr.readback");
    if (!readback) {
        return false;
    }

    auto cmd = pool.beginOneShot();
    if (!cmd) {
        return false;
    }
    // The capture image is left in TRANSFER_SRC_OPTIMAL by the offscreen tonemap pass.
    const VkBufferImageCopy region{
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageOffset = {0, 0, 0},
        .imageExtent = {width, height, 1},
    };
    vkCmdCopyImageToBuffer(
        *cmd, sdrImage.handle(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback->handle(), 1, &region);
    if (pool.endOneShot(*cmd) != VK_SUCCESS) {
        return false;
    }

    const auto* src = static_cast<const std::uint8_t*>(readback->mappedData());
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 3U);
    for (std::size_t i = 0; i < static_cast<std::size_t>(width) * height; ++i) {
        const std::uint8_t c0 = src[i * 4U + 0];
        const std::uint8_t c2 = src[i * 4U + 2];
        pixels[i * 3U + 0] = swapRB ? c2 : c0;
        pixels[i * 3U + 1] = src[i * 4U + 1];
        pixels[i * 3U + 2] = swapRB ? c0 : c2;
    }

    OIIO::ImageSpec spec(static_cast<int>(width), static_cast<int>(height), 3, OIIO::TypeDesc::UINT8);
    auto out = OIIO::ImageOutput::create(path.string());
    if (!out || !out->open(path.string(), spec)) {
        core::Logger::error("harmonia::presentation::ImageCapture::saveSdrPng: OIIO failed to open '{}': {}",
                            path.string(),
                            OIIO::geterror());
        return false;
    }
    out->write_image(OIIO::TypeDesc::UINT8, pixels.data());
    out->close();
    core::Logger::info("Saved tone-mapped PNG (GPU tonemapper) to {}", path.string());
    return true;
}

} // namespace harmonia::presentation::ImageCapture
