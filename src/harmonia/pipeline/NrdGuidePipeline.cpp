#include "harmonia/pipeline/NrdGuidePipeline.hpp"

#include <array>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "harmonia/core/Barrier.hpp"
#include "harmonia/core/Buffer.hpp"
#include "harmonia/core/CommandPool.hpp"
#include "harmonia/core/Image.hpp"
#include "harmonia/core/OneShot.hpp"
#include "harmonia/core/PipelineBinaryCache.hpp"
#include "harmonia/core/ShaderModule.hpp"
#include "harmonia/core/VulkanHandle.hpp"

namespace harmonia::pipeline {
namespace {

struct NrdPushConstants {
    float cameraPosition[3]{};
    float exposure = 1.0F;
    float denoisingRange = 0.0F;
    std::uint32_t unsupportedPolicy = 0U;
};
static_assert(sizeof(NrdPushConstants) == 24U);

enum class Operation : std::uint8_t {
    Pack,
    Compose,
};

[[nodiscard]] std::array<const core::Image*, 12> physicalImages(const DenoisingResources& resources) noexcept {
    return {resources.signedWorldNormalRoughness,
            resources.viewZMotion,
            resources.worldPosition,
            resources.albedo,
            resources.rf0,
            resources.diffuse,
            resources.specular,
            resources.primaryEmission,
            resources.unfiltered,
            resources.background,
            resources.unsupported,
            resources.scopeCoverage};
}

[[nodiscard]] bool validImage(const core::Image* image, VkExtent2D extent, VkFormat format) noexcept {
    return image != nullptr && image->isValid() && image->view() != VK_NULL_HANDLE &&
           image->extent().width == extent.width && image->extent().height == extent.height &&
           image->format() == format;
}

[[nodiscard]] VkResult
createLayout(const DeviceContext& ctx, std::uint32_t bindingCount, core::UniqueDescriptorSetLayout& output) noexcept {
    std::vector<VkDescriptorSetLayoutBinding> bindings(bindingCount);
    for (std::uint32_t i = 0; i < bindingCount; ++i) {
        bindings[i] = VkDescriptorSetLayoutBinding{
            .binding = i,
            .descriptorType = i == 12U ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            .descriptorCount = 1U,
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
            .pImmutableSamplers = nullptr,
        };
    }
    const VkDescriptorSetLayoutCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .pNext = nullptr,
        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT,
        .bindingCount = bindingCount,
        .pBindings = bindings.data(),
    };
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    const VkResult result = vkCreateDescriptorSetLayout(ctx.device, &info, nullptr, &layout);
    if (result == VK_SUCCESS) {
        output = core::UniqueDescriptorSetLayout{ctx.device, layout};
    }
    return result;
}

[[nodiscard]] std::expected<core::UniquePipeline, VkResult>
createPipeline(const DeviceContext& ctx, VkPipelineLayout layout, const std::filesystem::path& path, const char* name) {
    auto rawModule = core::createShaderModule(ctx.device, path);
    if (!rawModule) {
        return std::unexpected(rawModule.error());
    }
    const core::UniqueShaderModule module{ctx.device, *rawModule};
    const VkComputePipelineCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .stage =
            VkPipelineShaderStageCreateInfo{
                .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .pNext = nullptr,
                .flags = 0,
                .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                .module = module.get(),
                .pName = "main",
                .pSpecializationInfo = nullptr,
            },
        .layout = layout,
        .basePipelineHandle = VK_NULL_HANDLE,
        .basePipelineIndex = 0,
    };
    auto pipeline = core::PipelineBinaryCache::computePipeline(ctx, info, name);
    if (!pipeline) {
        return std::unexpected(pipeline.error());
    }
    return core::UniquePipeline{ctx.device, *pipeline};
}

void bufferBarrier(VkCommandBuffer cmd,
                   VkBuffer buffer,
                   VkPipelineStageFlags2 srcStage,
                   VkAccessFlags2 srcAccess,
                   VkPipelineStageFlags2 dstStage,
                   VkAccessFlags2 dstAccess) noexcept {
    const VkBufferMemoryBarrier2 barrier{
        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
        .pNext = nullptr,
        .srcStageMask = srcStage,
        .srcAccessMask = srcAccess,
        .dstStageMask = dstStage,
        .dstAccessMask = dstAccess,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = buffer,
        .offset = 0,
        .size = VK_WHOLE_SIZE,
    };
    const VkDependencyInfo dependency{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .pNext = nullptr,
        .dependencyFlags = 0,
        .memoryBarrierCount = 0,
        .pMemoryBarriers = nullptr,
        .bufferMemoryBarrierCount = 1,
        .pBufferMemoryBarriers = &barrier,
        .imageMemoryBarrierCount = 0,
        .pImageMemoryBarriers = nullptr,
    };
    vkCmdPipelineBarrier2(cmd, &dependency);
}

} // namespace

struct NrdGuidePipeline::Impl {
    Impl(const DeviceContext& context, VkExtent2D outputExtent) : ctx(&context), extent(outputExtent) {}

    [[nodiscard]] VkResult initialize(const std::filesystem::path& shaderDirectory) {
        if (const VkResult result = createLayout(*ctx, 18U, packSetLayout); result != VK_SUCCESS) {
            return result;
        }
        if (const VkResult result = createLayout(*ctx, 16U, composeSetLayout); result != VK_SUCCESS) {
            return result;
        }
        const VkPushConstantRange pushRange{
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
            .offset = 0,
            .size = sizeof(NrdPushConstants),
        };
        for (auto operation : {Operation::Pack, Operation::Compose}) {
            auto& setLayout = operation == Operation::Pack ? packSetLayout : composeSetLayout;
            auto& pipelineLayout = operation == Operation::Pack ? packLayout : composeLayout;
            const VkPipelineLayoutCreateInfo info{
                .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                .pNext = nullptr,
                .flags = 0,
                .setLayoutCount = 1,
                .pSetLayouts = setLayout.ptr(),
                .pushConstantRangeCount = 1,
                .pPushConstantRanges = &pushRange,
            };
            VkPipelineLayout layout = VK_NULL_HANDLE;
            if (const VkResult result = vkCreatePipelineLayout(ctx->device, &info, nullptr, &layout);
                result != VK_SUCCESS) {
                return result;
            }
            pipelineLayout = core::UniquePipelineLayout{ctx->device, layout};
        }
        auto pack = createPipeline(*ctx, packLayout, shaderDirectory / "nrd_pack.spv", "harmonia.nrd.pack");
        if (!pack) {
            return pack.error();
        }
        packPipeline = std::move(*pack);
        auto compose = createPipeline(*ctx, composeLayout, shaderDirectory / "nrd_compose.spv", "harmonia.nrd.compose");
        if (!compose) {
            return compose.error();
        }
        composePipeline = std::move(*compose);

        const auto create = [this](core::Image& image, VkFormat format, const char* name) -> VkResult {
            auto result = core::Image::create(*ctx,
                                              extent,
                                              format,
                                              VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                                  VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                              VK_IMAGE_ASPECT_COLOR_BIT,
                                              name);
            if (!result) {
                return result.error();
            }
            image = std::move(*result);
            return VK_SUCCESS;
        };
        for (const auto& [image, format, name] : {
                 std::tuple<core::Image*, VkFormat, const char*>{
                     &packedNormal, kNrdNormalRoughnessVulkanFormat, "harmonia.nrd.packed.normal"},
                 std::tuple<core::Image*, VkFormat, const char*>{
                     &packedMotion, VK_FORMAT_R16G16B16A16_SFLOAT, "harmonia.nrd.packed.motion"},
                 std::tuple<core::Image*, VkFormat, const char*>{
                     &packedViewZ, VK_FORMAT_R32_SFLOAT, "harmonia.nrd.packed.viewz"},
                 std::tuple<core::Image*, VkFormat, const char*>{
                     &packedDiffuse, VK_FORMAT_R16G16B16A16_SFLOAT, "harmonia.nrd.packed.diffuse"},
                 std::tuple<core::Image*, VkFormat, const char*>{
                     &packedSpecular, VK_FORMAT_R16G16B16A16_SFLOAT, "harmonia.nrd.packed.specular"},
                 std::tuple<core::Image*, VkFormat, const char*>{
                     &composedOutput, VK_FORMAT_R32G32B32A32_SFLOAT, "harmonia.nrd.composed"},
             }) {
            if (const VkResult result = create(*image, format, name); result != VK_SUCCESS) {
                return result;
            }
        }
        for (auto [buffer, name] : {
                 std::pair<core::Buffer*, const char*>{&packStatusBuffer, "harmonia.nrd.pack.status"},
                 std::pair<core::Buffer*, const char*>{&composeStatusBuffer, "harmonia.nrd.compose.status"},
             }) {
            auto result = core::Buffer::create(*ctx,
                                               sizeof(DenoisingStatus),
                                               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                               VMA_MEMORY_USAGE_GPU_TO_CPU,
                                               name);
            if (!result) {
                return result.error();
            }
            if (result->mappedData() == nullptr) {
                return VK_ERROR_MEMORY_MAP_FAILED;
            }
            *buffer = std::move(*result);
        }
        ctx->setDebugName(VK_OBJECT_TYPE_PIPELINE, packPipeline.get(), "harmonia.nrd.pack");
        ctx->setDebugName(VK_OBJECT_TYPE_PIPELINE, composePipeline.get(), "harmonia.nrd.compose");
        return VK_SUCCESS;
    }

    [[nodiscard]] bool validPhysical(const DenoisingResources& resources) const noexcept {
        const auto images = physicalImages(resources);
        for (std::size_t i = 0; i < images.size(); ++i) {
            if (!validImage(images[i], extent, i == 11U ? VK_FORMAT_R32_UINT : VK_FORMAT_R32G32B32A32_SFLOAT)) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] std::expected<DenoisingStatus, VkResult> fail(Operation operation, VkResult result) noexcept {
        if (operation == Operation::Pack) {
            packFailed = true;
        } else {
            composeFailed = true;
        }
        static_cast<void>(core::waitDeviceQuiescent(ctx->device));
        return std::unexpected(result);
    }

    [[nodiscard]] std::expected<DenoisingStatus, VkResult> execute(const core::CommandPool& pool,
                                                                   const DenoisingResources& resources,
                                                                   const DenoisingFrame& frame,
                                                                   const NrdCompositionInputs& nrdOutputs,
                                                                   Operation operation) noexcept {
        const bool packing = operation == Operation::Pack;
        if (pool.handle() == VK_NULL_HANDLE || (packing ? packFailed : composeFailed) ||
            validateDenoisingFrame(frame) != 0U || !validPhysical(resources)) {
            return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
        }
        if (!packing && (!validImage(nrdOutputs.diffuse, extent, VK_FORMAT_R16G16B16A16_SFLOAT) ||
                         !validImage(nrdOutputs.specular, extent, VK_FORMAT_R16G16B16A16_SFLOAT))) {
            return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
        }

        auto& statusBuffer = packing ? packStatusBuffer : composeStatusBuffer;
        auto& pipeline = packing ? packPipeline : composePipeline;
        auto& pipelineLayout = packing ? packLayout : composeLayout;
        auto cmd = pool.beginOneShot();
        if (!cmd) {
            return fail(operation, cmd.error());
        }
        vkCmdFillBuffer(*cmd, statusBuffer.handle(), 0, sizeof(DenoisingStatus), 0U);
        bufferBarrier(*cmd,
                      statusBuffer.handle(),
                      VK_PIPELINE_STAGE_2_CLEAR_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
                      VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_HOST_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);

        std::array<VkImageMemoryBarrier2, 17> imageBarriers{};
        std::size_t barrierCount = 0;
        for (const core::Image* image : physicalImages(resources)) {
            imageBarriers[barrierCount++] =
                core::imageBarrier(image->handle(),
                                   VK_IMAGE_LAYOUT_GENERAL,
                                   VK_IMAGE_LAYOUT_GENERAL,
                                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                   VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                   VK_ACCESS_2_SHADER_READ_BIT);
        }
        const bool firstUse = packing ? packFirstUse : composeFirstUse;
        const VkPipelineStageFlags2 priorStage =
            firstUse ? VK_PIPELINE_STAGE_2_NONE : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        const VkAccessFlags2 priorAccess = firstUse ? 0U : (VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
        const VkImageLayout oldLayout = firstUse ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL;
        const auto addOutput = [&](const core::Image& image) {
            imageBarriers[barrierCount++] =
                core::imageBarrier(image.handle(),
                                   oldLayout,
                                   VK_IMAGE_LAYOUT_GENERAL,
                                   priorStage,
                                   priorAccess,
                                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                   VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
        };
        if (packing) {
            addOutput(packedNormal);
            addOutput(packedMotion);
            addOutput(packedViewZ);
            addOutput(packedDiffuse);
            addOutput(packedSpecular);
        } else {
            addOutput(composedOutput);
            for (const core::Image* image : {nrdOutputs.diffuse, nrdOutputs.specular}) {
                imageBarriers[barrierCount++] =
                    core::imageBarrier(image->handle(),
                                       VK_IMAGE_LAYOUT_GENERAL,
                                       VK_IMAGE_LAYOUT_GENERAL,
                                       VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                       VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                       VK_ACCESS_2_SHADER_READ_BIT);
            }
        }
        core::pipelineBarrier(*cmd, std::span<const VkImageMemoryBarrier2>(imageBarriers.data(), barrierCount));

        std::array<VkDescriptorImageInfo, 17> imageInfo{};
        std::array<VkWriteDescriptorSet, 18> writes{};
        std::size_t imageInfoCount = 0;
        std::size_t writeCount = 0;
        const auto addImage = [&](std::uint32_t binding, const core::Image* image) {
            imageInfo[imageInfoCount] = VkDescriptorImageInfo{VK_NULL_HANDLE, image->view(), VK_IMAGE_LAYOUT_GENERAL};
            writes[writeCount++] = VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext = nullptr,
                .dstSet = VK_NULL_HANDLE,
                .dstBinding = binding,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                .pImageInfo = &imageInfo[imageInfoCount],
                .pBufferInfo = nullptr,
                .pTexelBufferView = nullptr,
            };
            ++imageInfoCount;
        };
        const auto physical = physicalImages(resources);
        for (std::uint32_t i = 0; i < physical.size(); ++i) {
            addImage(i, physical[i]);
        }
        const VkDescriptorBufferInfo statusInfo{statusBuffer.handle(), 0, sizeof(DenoisingStatus)};
        writes[writeCount++] = VkWriteDescriptorSet{
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .pNext = nullptr,
            .dstSet = VK_NULL_HANDLE,
            .dstBinding = 12,
            .dstArrayElement = 0,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .pImageInfo = nullptr,
            .pBufferInfo = &statusInfo,
            .pTexelBufferView = nullptr,
        };
        if (packing) {
            addImage(13, &packedNormal);
            addImage(14, &packedMotion);
            addImage(15, &packedViewZ);
            addImage(16, &packedDiffuse);
            addImage(17, &packedSpecular);
        } else {
            addImage(13, &composedOutput);
            addImage(14, nrdOutputs.diffuse);
            addImage(15, nrdOutputs.specular);
        }

        const NrdPushConstants push{
            .cameraPosition = {frame.cameraPosition.x, frame.cameraPosition.y, frame.cameraPosition.z},
            .exposure = frame.exposure,
            .denoisingRange = frame.denoisingRange,
            .unsupportedPolicy = static_cast<std::uint32_t>(frame.unsupportedTransport),
        };
        vkCmdBindPipeline(*cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline.get());
        vkCmdPushDescriptorSet(*cmd,
                               VK_PIPELINE_BIND_POINT_COMPUTE,
                               pipelineLayout.get(),
                               0,
                               static_cast<std::uint32_t>(writeCount),
                               writes.data());
        vkCmdPushConstants(*cmd, pipelineLayout.get(), VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(*cmd, (extent.width + 7U) / 8U, (extent.height + 7U) / 8U, 1U);
        bufferBarrier(*cmd,
                      statusBuffer.handle(),
                      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_HOST_BIT,
                      VK_ACCESS_2_HOST_READ_BIT);

        if (const VkResult result = pool.endOneShot(*cmd); result != VK_SUCCESS) {
            return fail(operation, result);
        }
        if (packing) {
            packFirstUse = false;
        } else {
            composeFirstUse = false;
        }

        DenoisingStatus status{};
        if (const VkResult result = statusBuffer.readData(&status, sizeof(status)); result != VK_SUCCESS) {
            return fail(operation, result);
        }
        if (packing) {
            ++packExecutions;
            packStatus = status;
        } else {
            ++composeExecutions;
            composeStatus = status;
        }
        if (status.hasError()) {
            return fail(operation, VK_ERROR_VALIDATION_FAILED);
        }
        return status;
    }

    const DeviceContext* ctx = nullptr;
    VkExtent2D extent{};
    core::UniqueDescriptorSetLayout packSetLayout;
    core::UniqueDescriptorSetLayout composeSetLayout;
    core::UniquePipelineLayout packLayout;
    core::UniquePipelineLayout composeLayout;
    core::UniquePipeline packPipeline;
    core::UniquePipeline composePipeline;
    core::Image packedNormal;
    core::Image packedMotion;
    core::Image packedViewZ;
    core::Image packedDiffuse;
    core::Image packedSpecular;
    core::Image composedOutput;
    core::Buffer packStatusBuffer;
    core::Buffer composeStatusBuffer;
    DenoisingStatus packStatus{};
    DenoisingStatus composeStatus{};
    std::uint64_t packExecutions = 0;
    std::uint64_t composeExecutions = 0;
    bool packFirstUse = true;
    bool composeFirstUse = true;
    bool packFailed = false;
    bool composeFailed = false;
};

std::expected<NrdGuidePipeline, VkResult>
NrdGuidePipeline::create(const DeviceContext& ctx, VkExtent2D extent, const std::filesystem::path& shaderDirectory) {
    if (!ctx.isValid() || ctx.allocator == VK_NULL_HANDLE || ctx.graphicsQueue == VK_NULL_HANDLE ||
        extent.width == 0U || extent.height == 0U || !ctx.shaderStorageImageWriteWithoutFormatSupported) {
        return std::unexpected(ctx.isValid() && !ctx.shaderStorageImageWriteWithoutFormatSupported
                                   ? VK_ERROR_FEATURE_NOT_PRESENT
                                   : VK_ERROR_INITIALIZATION_FAILED);
    }
    NrdGuidePipeline pipeline;
    pipeline.m_impl = std::make_unique<Impl>(ctx, extent);
    if (const VkResult result = pipeline.m_impl->initialize(shaderDirectory); result != VK_SUCCESS) {
        return std::unexpected(result);
    }
    return pipeline;
}

NrdGuidePipeline::NrdGuidePipeline(NrdGuidePipeline&&) noexcept = default;
NrdGuidePipeline& NrdGuidePipeline::operator=(NrdGuidePipeline&& other) noexcept {
    if (this != &other) {
        reset();
        m_impl = std::move(other.m_impl);
    }
    return *this;
}
NrdGuidePipeline::~NrdGuidePipeline() noexcept {
    reset();
}

std::expected<DenoisingStatus, VkResult> NrdGuidePipeline::pack(const core::CommandPool& pool,
                                                                const DenoisingResources& resources,
                                                                const DenoisingFrame& frame) noexcept {
    if (m_impl == nullptr) {
        return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
    }
    return m_impl->execute(pool, resources, frame, {}, Operation::Pack);
}

std::expected<DenoisingStatus, VkResult> NrdGuidePipeline::compose(const core::CommandPool& pool,
                                                                   const DenoisingResources& resources,
                                                                   const DenoisingFrame& frame,
                                                                   const NrdCompositionInputs& nrdOutputs) noexcept {
    if (m_impl == nullptr) {
        return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
    }
    return m_impl->execute(pool, resources, frame, nrdOutputs, Operation::Compose);
}

void NrdGuidePipeline::reset() noexcept {
    if (m_impl == nullptr) {
        return;
    }
    static_cast<void>(core::waitDeviceQuiescent(m_impl->ctx->device));
    m_impl->packStatus = {};
    m_impl->composeStatus = {};
    m_impl->packFailed = false;
    m_impl->composeFailed = false;
}

NrdVulkanImages NrdGuidePipeline::packedInputs() const noexcept {
    if (m_impl == nullptr) {
        return {};
    }
    return {.motion = &m_impl->packedMotion,
            .normalRoughness = &m_impl->packedNormal,
            .viewZ = &m_impl->packedViewZ,
            .diffuseInput = &m_impl->packedDiffuse,
            .specularInput = &m_impl->packedSpecular,
            .diffuseOutput = nullptr,
            .specularOutput = nullptr};
}

const core::Image* NrdGuidePipeline::composedOutput() const noexcept {
    return m_impl != nullptr ? &m_impl->composedOutput : nullptr;
}

DenoisingStatus NrdGuidePipeline::packStatus() const noexcept {
    return m_impl != nullptr ? m_impl->packStatus : DenoisingStatus{};
}

DenoisingStatus NrdGuidePipeline::compositionStatus() const noexcept {
    return m_impl != nullptr ? m_impl->composeStatus : DenoisingStatus{};
}

std::uint64_t NrdGuidePipeline::packExecutionCount() const noexcept {
    return m_impl != nullptr ? m_impl->packExecutions : 0U;
}

std::uint64_t NrdGuidePipeline::compositionExecutionCount() const noexcept {
    return m_impl != nullptr ? m_impl->composeExecutions : 0U;
}

} // namespace harmonia::pipeline
