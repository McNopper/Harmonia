#ifndef HARMONIA_PRESENTATION_IMAGECAPTURE_HPP
#define HARMONIA_PRESENTATION_IMAGECAPTURE_HPP

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "harmonia/GpuTypes.hpp"
#include "harmonia/core/CommandPool.hpp"
#include "harmonia/core/Image.hpp"
#include "harmonia/utils/ColorSpace.hpp"

// Offscreen capture helpers shared by both renderers.  Hyperion (path tracer) and
// Theia (rasterizer) each render into an RGBA32F HDR image kept in
// VK_IMAGE_LAYOUT_GENERAL and use these to read it back and save it to disk.
//
// Tone mapping and buffer read-back are identical across the two renderers, so
// the code lives here rather than being duplicated per renderer.
namespace harmonia::presentation::ImageCapture {

// Reads back the working-space linear RGBA32F HDR image, applies the selected
// tone map (working space -> Rec.709 linear -> sRGB), and writes an 8-bit RGB PNG.
// workingSpace declares the scene-referred space of hdrImage's contents.
// The image must be in VK_IMAGE_LAYOUT_GENERAL on entry; it is restored to
// VK_IMAGE_LAYOUT_GENERAL on return.  Returns false on failure.
bool savePng(const DeviceContext& ctx,
             const core::CommandPool& pool,
             const core::Image& hdrImage,
             const std::filesystem::path& path,
             utils::ColorSpace::WorkingColorSpace workingSpace = utils::ColorSpace::WorkingColorSpace::LinRec2020,
             Tonemapper toneMapper = Tonemapper::eACES);

// Writes the linear HDR RGBA32F image to a 32-bit float RGB EXR, tagging the
// header with the working space's chromaticities so downstream tools can
// interpret the primaries.  No-op (with a warning) when OpenEXR support is not
// compiled in (HARMONIA_HAS_OPENEXR).
bool saveExr(const DeviceContext& ctx,
             const core::CommandPool& pool,
             const core::Image& hdrImage,
             const std::filesystem::path& path,
             utils::ColorSpace::WorkingColorSpace workingSpace = utils::ColorSpace::WorkingColorSpace::LinRec2020);

// Writes the light-path AOV decomposition (LIGHT_PATH_AOV_DESIGN.md) as a multilayer EXR that a
// Cycles reference can be compared against channel-for-channel. Layers: `Combined` (the beauty,
// read back from hdrImage) plus the eight Cycles-compatible passes DiffDir/DiffInd, GlossDir/
// GlossInd, TransDir/TransInd, Env, Emit (each RGB). `buckets` is the host data of w*h*8 float3
// (row-major, index pixel*8 + bucket, bucket order diffuseDirect..emit), already exposed and
// divided by the sample count so the eight sum to Combined (conservation). Scene-referred and
// chromaticities-tagged like saveExr; `buckets` must hold width*height*8*3 floats.
bool saveExrAov(const DeviceContext& ctx,
                const core::CommandPool& pool,
                const core::Image& hdrImage,
                std::span<const float> buckets,
                const std::filesystem::path& path,
                utils::ColorSpace::WorkingColorSpace workingSpace = utils::ColorSpace::WorkingColorSpace::LinRec2020);

// H-05 seam guard — scene-referred EXR container contract.
// The offscreen capture contract defines the EXR artifact as the pre-tonemap
// scene-referred image, chromaticities-tagged so parity tools interpret the
// primaries. Returns a diagnostic when @p path resolves to a non-OpenEXR
// OpenImageIO writer (PNG, Radiance .hdr, ...): such a container cannot carry
// the chromaticities metadata or full float precision, so it must not silently
// pass for the scene-referred artifact. Empty when the write may proceed.
[[nodiscard]] std::optional<std::string> sceneExrContainerViolation(const std::filesystem::path& path);

// Writes an already display-referred, tone-mapped 8-bit image (the output of the GPU
// ToneMapper display stage, e.g. an RGBA8/BGRA8 sRGB capture target) straight to an 8-bit
// RGB PNG with no further tone mapping. This is how offscreen capture matches the interactive
// window exactly: both go through the same GPU ToneMapper. `swapRB` handles BGRA swapchains.
// The image must be in VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL-capable GENERAL on entry.
bool saveSdrPng(const DeviceContext& ctx,
                const core::CommandPool& pool,
                const core::Image& sdrImage,
                const std::filesystem::path& path,
                bool swapRB);

} // namespace harmonia::presentation::ImageCapture
#endif // HARMONIA_PRESENTATION_IMAGECAPTURE_HPP
