#include "harmonia/pipeline/NrdVulkanAdapter.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "harmonia/core/Barrier.hpp"
#include "harmonia/core/Buffer.hpp"
#include "harmonia/core/CommandPool.hpp"
#include "harmonia/core/DescriptorBufferWriter.hpp"
#include "harmonia/core/Image.hpp"
#include "harmonia/core/Logger.hpp"
#include "harmonia/core/OneShot.hpp"
#include "harmonia/core/PipelineBinaryCache.hpp"
#include "harmonia/core/VulkanHandle.hpp"

namespace harmonia::pipeline {
namespace {

struct ResourceState {
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_NONE;
    VkAccessFlags2 access = 0;
};

struct PoolResource {
    core::Image image;
    ResourceState state;
};

struct BoundResource {
    const core::Image* image = nullptr;
    ResourceState state;
};

struct DescriptorPair {
    core::DescriptorBufferWriter resources;
    core::DescriptorBufferWriter constants;
};

[[nodiscard]] VkFormat nrdFormat(nrd::Format format) noexcept {
    switch (format) {
    case nrd::Format::R8_UNORM:
        return VK_FORMAT_R8_UNORM;
    case nrd::Format::RGBA8_UNORM:
        return VK_FORMAT_R8G8B8A8_UNORM;
    case nrd::Format::R16_SFLOAT:
        return VK_FORMAT_R16_SFLOAT;
    case nrd::Format::RGBA16_SFLOAT:
        return VK_FORMAT_R16G16B16A16_SFLOAT;
    case nrd::Format::R32_SFLOAT:
        return VK_FORMAT_R32_SFLOAT;
    case nrd::Format::R10_G10_B10_A2_UNORM:
        return kNrdNormalRoughnessVulkanFormat;
    default:
        return VK_FORMAT_UNDEFINED;
    }
}

[[nodiscard]] bool probeFormat(const DeviceContext& ctx, VkFormat format, std::string_view label) noexcept {
    if (format == VK_FORMAT_UNDEFINED) {
        return false;
    }
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(ctx.physicalDevice, format, &properties);
    const bool sampled = (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0U;
    const bool storage = (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0U;
    core::Logger::info("NRD Vulkan format: {} vkFormat={} sampled={} storage={}",
                       label,
                       static_cast<std::uint32_t>(format),
                       sampled,
                       storage);
    return sampled && storage;
}

[[nodiscard]] VkResult createSetLayout(const DeviceContext& ctx,
                                       std::span<const VkDescriptorSetLayoutBinding> bindings,
                                       std::span<const VkDescriptorBindingFlags> bindingFlags,
                                       core::UniqueDescriptorSetLayout& output) noexcept {
    VkDescriptorSetLayoutBindingFlagsCreateInfo flagsInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
        .pNext = nullptr,
        .bindingCount = static_cast<std::uint32_t>(bindingFlags.size()),
        .pBindingFlags = bindingFlags.data(),
    };
    const VkDescriptorSetLayoutCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .pNext = bindingFlags.empty() ? nullptr : &flagsInfo,
        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT,
        .bindingCount = static_cast<std::uint32_t>(bindings.size()),
        .pBindings = bindings.data(),
    };
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    const VkResult result = vkCreateDescriptorSetLayout(ctx.device, &info, nullptr, &layout);
    if (result == VK_SUCCESS) {
        output = core::UniqueDescriptorSetLayout{ctx.device, layout};
    }
    return result;
}

[[nodiscard]] bool validImage(const core::Image* image, VkExtent2D extent, VkFormat format) noexcept {
    return image != nullptr && image->isValid() && image->view() != VK_NULL_HANDLE && image->format() == format &&
           image->extent().width == extent.width && image->extent().height == extent.height;
}

} // namespace

struct NrdVulkanAdapter::Impl {
    Impl(const DeviceContext& context, VkExtent2D resourceExtent, NrdAdapter&& hostAdapter)
        : ctx(&context), extent(resourceExtent), host(std::move(hostAdapter)) {}

    [[nodiscard]] VkResult initialize() {
        const nrd::InstanceDesc* desc = host.instanceDesc();
        const nrd::LibraryDesc* library = host.libraryDesc();
        if (desc == nullptr || library == nullptr || desc->resourcesSpaceIndex != 0U ||
            desc->constantBufferAndSamplersSpaceIndex != 1U || desc->descriptorPoolDesc.setsMaxNum == 0U) {
            return VK_ERROR_INITIALIZATION_FAILED;
        }

        // No Vulkan allocation precedes the complete feature/format probe.
        const std::array externalFormats{
            std::pair<std::string_view, VkFormat>{"IN_MV", VK_FORMAT_R16G16B16A16_SFLOAT},
            std::pair<std::string_view, VkFormat>{"IN_NORMAL_ROUGHNESS", kNrdNormalRoughnessVulkanFormat},
            std::pair<std::string_view, VkFormat>{"IN_VIEWZ", VK_FORMAT_R32_SFLOAT},
            std::pair<std::string_view, VkFormat>{"IN_DIFF_RADIANCE_HITDIST", VK_FORMAT_R16G16B16A16_SFLOAT},
            std::pair<std::string_view, VkFormat>{"IN_SPEC_RADIANCE_HITDIST", VK_FORMAT_R16G16B16A16_SFLOAT},
            std::pair<std::string_view, VkFormat>{"OUT_DIFF_RADIANCE_HITDIST", VK_FORMAT_R16G16B16A16_SFLOAT},
            std::pair<std::string_view, VkFormat>{"OUT_SPEC_RADIANCE_HITDIST", VK_FORMAT_R16G16B16A16_SFLOAT},
        };
        for (const auto& [label, format] : externalFormats) {
            if (!probeFormat(*ctx, format, label)) {
                return VK_ERROR_FORMAT_NOT_SUPPORTED;
            }
        }
        for (const auto& [pool, count, label] : {
                 std::tuple<const nrd::TextureDesc*, std::uint32_t, std::string_view>{
                     desc->permanentPool, desc->permanentPoolSize, "PERMANENT_POOL"},
                 std::tuple<const nrd::TextureDesc*, std::uint32_t, std::string_view>{
                     desc->transientPool, desc->transientPoolSize, "TRANSIENT_POOL"},
             }) {
            for (std::uint32_t i = 0; i < count; ++i) {
                if (pool[i].downsampleFactor == 0U) {
                    return VK_ERROR_INITIALIZATION_FAILED;
                }
                const std::string name = std::string(label) + '[' + std::to_string(i) + ']';
                if (!probeFormat(*ctx, nrdFormat(pool[i].format), name)) {
                    return VK_ERROR_FORMAT_NOT_SUPPORTED;
                }
            }
        }
        core::Logger::info("NRD Vulkan feature: shaderStorageImageWriteWithoutFormat=1 descriptorBuffer=1");

        samplers.reserve(desc->samplersNum);
        std::vector<VkDescriptorSetLayoutBinding> constantBindings;
        std::vector<std::uint32_t> constantBindingIndices;
        constantBindings.reserve(desc->samplersNum + 1U);
        constantBindingIndices.reserve(desc->samplersNum + 1U);
        for (std::uint32_t i = 0; i < desc->samplersNum; ++i) {
            const VkFilter filter =
                desc->samplers[i] == nrd::Sampler::NEAREST_CLAMP ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
            const VkSamplerCreateInfo info{
                .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                .pNext = nullptr,
                .flags = 0,
                .magFilter = filter,
                .minFilter = filter,
                .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                .mipLodBias = 0.0F,
                .anisotropyEnable = VK_FALSE,
                .maxAnisotropy = 1.0F,
                .compareEnable = VK_FALSE,
                .compareOp = VK_COMPARE_OP_NEVER,
                .minLod = 0.0F,
                .maxLod = 0.0F,
                .borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK,
                .unnormalizedCoordinates = VK_FALSE,
            };
            VkSampler sampler = VK_NULL_HANDLE;
            if (const VkResult result = vkCreateSampler(ctx->device, &info, nullptr, &sampler); result != VK_SUCCESS) {
                return result;
            }
            samplers.emplace_back(ctx->device, sampler);
            const std::uint32_t binding =
                library->spirvBindingOffsets.samplerOffset + desc->samplersBaseRegisterIndex + i;
            constantBindings.push_back(
                {binding, VK_DESCRIPTOR_TYPE_SAMPLER, 1U, VK_SHADER_STAGE_COMPUTE_BIT, samplers.back().ptr()});
            constantBindingIndices.push_back(binding);
        }
        receipt.samplerCount = static_cast<std::uint32_t>(samplers.size());

        const std::uint32_t textureBinding =
            library->spirvBindingOffsets.textureOffset + desc->resourcesBaseRegisterIndex;
        const std::uint32_t storageBinding =
            library->spirvBindingOffsets.storageTextureAndBufferOffset + desc->resourcesBaseRegisterIndex;
        // NRD's ranges are register ranges, not Vulkan descriptor arrays. Match
        // NRI's Vulkan mapping: one binding per register, descriptorCount = 1.
        std::vector<VkDescriptorSetLayoutBinding> resourceBindings;
        std::vector<VkDescriptorBindingFlags> resourceBindingFlags;
        std::vector<std::uint32_t> resourceBindingIndices;
        const std::uint32_t resourceCount =
            desc->descriptorPoolDesc.perSetTexturesMaxNum + desc->descriptorPoolDesc.perSetStorageTexturesMaxNum;
        resourceBindings.reserve(resourceCount);
        resourceBindingFlags.reserve(resourceCount);
        resourceBindingIndices.reserve(resourceCount);
        for (const bool storage : {false, true}) {
            const std::uint32_t base = storage ? storageBinding : textureBinding;
            const std::uint32_t count = storage ? desc->descriptorPoolDesc.perSetStorageTexturesMaxNum
                                                : desc->descriptorPoolDesc.perSetTexturesMaxNum;
            for (std::uint32_t i = 0; i < count; ++i) {
                resourceBindings.push_back(
                    {base + i,
                     storage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                     1U,
                     VK_SHADER_STAGE_COMPUTE_BIT,
                     nullptr});
                resourceBindingFlags.push_back(VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT);
                resourceBindingIndices.push_back(base + i);
            }
        }
        core::Logger::info("NRD Vulkan resource layout: sampledBase={} sampledCount={} storageBase={} storageCount={}",
                           textureBinding,
                           desc->descriptorPoolDesc.perSetTexturesMaxNum,
                           storageBinding,
                           desc->descriptorPoolDesc.perSetStorageTexturesMaxNum);
        if (const VkResult result = createSetLayout(*ctx, resourceBindings, resourceBindingFlags, resourceLayout);
            result != VK_SUCCESS) {
            return result;
        }

        const std::uint32_t constantBinding =
            library->spirvBindingOffsets.constantBufferOffset + desc->constantBufferRegisterIndex;
        constantBindings.push_back(
            {constantBinding, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1U, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
        constantBindingIndices.push_back(constantBinding);
        if (const VkResult result = createSetLayout(*ctx, constantBindings, {}, constantLayout); result != VK_SUCCESS) {
            return result;
        }

        const std::array layouts{resourceLayout.get(), constantLayout.get()};
        const VkPipelineLayoutCreateInfo layoutInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .setLayoutCount = static_cast<std::uint32_t>(layouts.size()),
            .pSetLayouts = layouts.data(),
            .pushConstantRangeCount = 0,
            .pPushConstantRanges = nullptr,
        };
        VkPipelineLayout layout = VK_NULL_HANDLE;
        if (const VkResult result = vkCreatePipelineLayout(ctx->device, &layoutInfo, nullptr, &layout);
            result != VK_SUCCESS) {
            return result;
        }
        pipelineLayout = core::UniquePipelineLayout{ctx->device, layout};
        core::Logger::info("NRD Vulkan pipeline layout created");

        pipelines.reserve(desc->pipelinesNum);
        for (std::uint32_t i = 0; i < desc->pipelinesNum; ++i) {
            const nrd::PipelineDesc& pipelineDesc = desc->pipelines[i];
            const auto& shader = pipelineDesc.computeShaderSPIRV;
            if (shader.bytecode == nullptr || shader.size == 0U || shader.size % sizeof(std::uint32_t) != 0U ||
                shader.size > std::numeric_limits<std::size_t>::max()) {
                return VK_ERROR_INITIALIZATION_FAILED;
            }
            // NRD's embedded blob is byte storage. Vulkan requires aligned
            // uint32_t code, so make a module-scoped aligned copy.
            std::vector<std::uint32_t> alignedCode(static_cast<std::size_t>(shader.size) / sizeof(std::uint32_t));
            std::memcpy(alignedCode.data(), shader.bytecode, static_cast<std::size_t>(shader.size));
            const VkShaderModuleCreateInfo moduleInfo{
                .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                .pNext = nullptr,
                .flags = 0,
                .codeSize = shader.size,
                .pCode = alignedCode.data(),
            };
            VkShaderModule shaderModule = VK_NULL_HANDLE;
            if (const VkResult result = vkCreateShaderModule(ctx->device, &moduleInfo, nullptr, &shaderModule);
                result != VK_SUCCESS) {
                core::Logger::error(
                    "NRD Vulkan shader module {} creation failed: VkResult {}", i, static_cast<int>(result));
                return result;
            }
            core::UniqueShaderModule module{ctx->device, shaderModule};
            const VkPipelineShaderStageCreateInfo stage{
                .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .pNext = nullptr,
                .flags = 0,
                .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                .module = module.get(),
                .pName = desc->shaderEntryPoint,
                .pSpecializationInfo = nullptr,
            };
            const VkComputePipelineCreateInfo pipelineInfo{
                .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                .pNext = nullptr,
                .flags = VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT,
                .stage = stage,
                .layout = pipelineLayout,
                .basePipelineHandle = VK_NULL_HANDLE,
                .basePipelineIndex = 0,
            };
            const std::string name = "harmonia.nrd.pipeline." + std::to_string(i);
            auto pipeline = core::PipelineBinaryCache::computePipeline(*ctx, pipelineInfo, name.c_str());
            if (!pipeline) {
                core::Logger::error("NRD Vulkan pipeline {} ({}) creation failed: VkResult {}",
                                    i,
                                    pipelineDesc.shaderIdentifier,
                                    static_cast<int>(pipeline.error()));
                return pipeline.error();
            }
            pipelines.emplace_back(ctx->device, *pipeline);
            ctx->setDebugName(VK_OBJECT_TYPE_PIPELINE, pipelines.back().get(), name.c_str());
        }
        receipt.pipelineCount = static_cast<std::uint32_t>(pipelines.size());
        core::Logger::info("NRD Vulkan pipelines created: {}", receipt.pipelineCount);

        if (const VkResult result = createPool(desc->permanentPool, desc->permanentPoolSize, true);
            result != VK_SUCCESS) {
            return result;
        }
        if (const VkResult result = createPool(desc->transientPool, desc->transientPoolSize, false);
            result != VK_SUCCESS) {
            return result;
        }

        VkPhysicalDeviceProperties2 properties{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
            .pNext = nullptr,
            .properties = {},
        };
        vkGetPhysicalDeviceProperties2(ctx->physicalDevice, &properties);
        const VkDeviceSize alignment =
            std::max<VkDeviceSize>(properties.properties.limits.minUniformBufferOffsetAlignment, 1U);
        this->receipt.constantStride = core::bufferAlignUp(desc->constantBufferMaxDataSize, alignment);
        if (this->receipt.constantStride == 0U ||
            this->receipt.constantStride >
                std::numeric_limits<VkDeviceSize>::max() / desc->descriptorPoolDesc.setsMaxNum) {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        auto constants =
            core::Buffer::create(*ctx,
                                 this->receipt.constantStride * desc->descriptorPoolDesc.setsMaxNum,
                                 VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                 VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                                 "harmonia.nrd.constants");
        if (!constants) {
            return constants.error();
        }
        if (constants->mappedData() == nullptr) {
            return VK_ERROR_MEMORY_MAP_FAILED;
        }
        constantBuffer = std::move(*constants);
        receipt.constantBufferSize = constantBuffer.size();

        descriptors.resize(desc->descriptorPoolDesc.setsMaxNum);
        for (std::uint32_t i = 0; i < descriptors.size(); ++i) {
            DescriptorPair& pair = descriptors[i];
            const std::string resourceName = "harmonia.nrd.resources." + std::to_string(i);
            const std::string constantName = "harmonia.nrd.constants.descriptors." + std::to_string(i);
            if (!pair.resources.init(*ctx, resourceLayout.get(), resourceBindingIndices, resourceName.c_str()) ||
                !pair.constants.init(*ctx, constantLayout.get(), constantBindingIndices, constantName.c_str())) {
                return VK_ERROR_INITIALIZATION_FAILED;
            }
            for (std::uint32_t sampler = 0; sampler < desc->samplersNum; ++sampler) {
                const std::uint32_t binding =
                    library->spirvBindingOffsets.samplerOffset + desc->samplersBaseRegisterIndex + sampler;
                pair.constants.writeSampler(*ctx, binding, samplers[sampler].get());
            }
        }
        receipt.descriptorSetCapacity = static_cast<std::uint32_t>(descriptors.size());
        barriers.reserve(desc->descriptorPoolDesc.perSetTexturesMaxNum +
                         desc->descriptorPoolDesc.perSetStorageTexturesMaxNum);

        ctx->setDebugName(VK_OBJECT_TYPE_DESCRIPTOR_SET_LAYOUT, resourceLayout.get(), "harmonia.nrd.resources.layout");
        ctx->setDebugName(VK_OBJECT_TYPE_DESCRIPTOR_SET_LAYOUT, constantLayout.get(), "harmonia.nrd.constants.layout");
        ctx->setDebugName(VK_OBJECT_TYPE_PIPELINE_LAYOUT, pipelineLayout.get(), "harmonia.nrd.pipelineLayout");
        return VK_SUCCESS;
    }

    [[nodiscard]] VkResult createPool(const nrd::TextureDesc* textures, std::uint32_t count, bool permanent) {
        auto& target = permanent ? permanentPool : transientPool;
        target.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::uint32_t factor = textures[i].downsampleFactor;
            const VkExtent2D poolExtent{(extent.width + factor - 1U) / factor, (extent.height + factor - 1U) / factor};
            const std::string name =
                std::string(permanent ? "harmonia.nrd.permanent." : "harmonia.nrd.transient.") + std::to_string(i);
            auto image = core::Image::create(*ctx,
                                             poolExtent,
                                             nrdFormat(textures[i].format),
                                             VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT,
                                             VK_IMAGE_ASPECT_COLOR_BIT,
                                             name);
            if (!image) {
                return image.error();
            }
            target.push_back(PoolResource{.image = std::move(*image), .state = {}});
        }
        if (permanent) {
            receipt.permanentImageCount = static_cast<std::uint32_t>(target.size());
        } else {
            receipt.transientImageCount = static_cast<std::uint32_t>(target.size());
        }
        return VK_SUCCESS;
    }

    [[nodiscard]] bool validateImages(const Images& images) const noexcept {
        if (!validImage(images.motion, extent, VK_FORMAT_R16G16B16A16_SFLOAT) ||
            !validImage(images.normalRoughness, extent, kNrdNormalRoughnessVulkanFormat) ||
            !validImage(images.viewZ, extent, VK_FORMAT_R32_SFLOAT) ||
            !validImage(images.diffuseInput, extent, VK_FORMAT_R16G16B16A16_SFLOAT) ||
            !validImage(images.specularInput, extent, VK_FORMAT_R16G16B16A16_SFLOAT) ||
            !validImage(images.diffuseOutput, extent, VK_FORMAT_R16G16B16A16_SFLOAT) ||
            !validImage(images.specularOutput, extent, VK_FORMAT_R16G16B16A16_SFLOAT)) {
            return false;
        }
        const std::array handles{images.motion->handle(),
                                 images.normalRoughness->handle(),
                                 images.viewZ->handle(),
                                 images.diffuseInput->handle(),
                                 images.specularInput->handle(),
                                 images.diffuseOutput->handle(),
                                 images.specularOutput->handle()};
        for (std::size_t i = 0; i < handles.size(); ++i) {
            for (std::size_t j = i + 1; j < handles.size(); ++j) {
                if (handles[i] == handles[j]) {
                    return false;
                }
            }
        }
        return true;
    }

    [[nodiscard]] BoundResource* external(nrd::ResourceType type, std::array<BoundResource, 7>& images) noexcept {
        std::size_t index = images.size();
        switch (type) {
        case nrd::ResourceType::IN_MV:
            index = 0;
            break;
        case nrd::ResourceType::IN_NORMAL_ROUGHNESS:
            index = 1;
            break;
        case nrd::ResourceType::IN_VIEWZ:
            index = 2;
            break;
        case nrd::ResourceType::IN_DIFF_RADIANCE_HITDIST:
            index = 3;
            break;
        case nrd::ResourceType::IN_SPEC_RADIANCE_HITDIST:
            index = 4;
            break;
        case nrd::ResourceType::OUT_DIFF_RADIANCE_HITDIST:
            index = 5;
            break;
        case nrd::ResourceType::OUT_SPEC_RADIANCE_HITDIST:
            index = 6;
            break;
        default:
            return nullptr;
        }
        return &images[index];
    }

    [[nodiscard]] bool recordDispatch(VkCommandBuffer cmd,
                                      std::uint32_t descriptorIndex,
                                      const nrd::DispatchDesc& dispatch,
                                      std::array<BoundResource, 7>& externalImages,
                                      ExecutionReceipt& receipt) {
        const nrd::InstanceDesc* desc = host.instanceDesc();
        const nrd::LibraryDesc* library = host.libraryDesc();
        if (desc == nullptr || library == nullptr || dispatch.pipelineIndex >= pipelines.size() ||
            descriptorIndex >= descriptors.size()) {
            return false;
        }
        const nrd::PipelineDesc& pipelineDesc = desc->pipelines[dispatch.pipelineIndex];
        std::uint32_t expectedResources = 0;
        for (std::uint32_t range = 0; range < pipelineDesc.resourceRangesNum; ++range) {
            expectedResources += pipelineDesc.resourceRanges[range].descriptorsNum;
        }
        if (expectedResources != dispatch.resourcesNum ||
            (dispatch.resourcesNum != 0U && dispatch.resources == nullptr)) {
            return false;
        }

        DescriptorPair& pair = descriptors[descriptorIndex];
        barriers.clear();
        std::uint32_t resourceIndex = 0;
        for (std::uint32_t rangeIndex = 0; rangeIndex < pipelineDesc.resourceRangesNum; ++rangeIndex) {
            const nrd::ResourceRangeDesc& range = pipelineDesc.resourceRanges[rangeIndex];
            const bool storage = range.descriptorType == nrd::DescriptorType::STORAGE_TEXTURE;
            if (!storage && range.descriptorType != nrd::DescriptorType::TEXTURE) {
                return false;
            }
            const std::uint32_t baseBinding =
                desc->resourcesBaseRegisterIndex + (storage ? library->spirvBindingOffsets.storageTextureAndBufferOffset
                                                            : library->spirvBindingOffsets.textureOffset);
            for (std::uint32_t i = 0; i < range.descriptorsNum; ++i, ++resourceIndex) {
                const nrd::ResourceDesc& resourceDesc = dispatch.resources[resourceIndex];
                if (resourceDesc.descriptorType != range.descriptorType) {
                    return false;
                }
                BoundResource* bound = nullptr;
                if (resourceDesc.type == nrd::ResourceType::PERMANENT_POOL) {
                    if (resourceDesc.indexInPool >= permanentPool.size()) {
                        return false;
                    }
                    auto& pool = permanentPool[resourceDesc.indexInPool];
                    ResourceState& state = pool.state;
                    if (!recordImageBarrier(pool.image, state, storage)) {
                        return false;
                    }
                    if (storage) {
                        pair.resources.writeStorageImage(
                            *ctx, baseBinding + i, pool.image.view(), VK_IMAGE_LAYOUT_GENERAL);
                    } else {
                        pair.resources.writeSampledImage(
                            *ctx, baseBinding + i, pool.image.view(), VK_IMAGE_LAYOUT_GENERAL);
                    }
                    continue;
                }
                if (resourceDesc.type == nrd::ResourceType::TRANSIENT_POOL) {
                    if (resourceDesc.indexInPool >= transientPool.size()) {
                        return false;
                    }
                    auto& pool = transientPool[resourceDesc.indexInPool];
                    if (!recordImageBarrier(pool.image, pool.state, storage)) {
                        return false;
                    }
                    if (storage) {
                        pair.resources.writeStorageImage(
                            *ctx, baseBinding + i, pool.image.view(), VK_IMAGE_LAYOUT_GENERAL);
                    } else {
                        pair.resources.writeSampledImage(
                            *ctx, baseBinding + i, pool.image.view(), VK_IMAGE_LAYOUT_GENERAL);
                    }
                    continue;
                }
                bound = external(resourceDesc.type, externalImages);
                if (bound == nullptr || bound->image == nullptr) {
                    return false;
                }
                if (!recordImageBarrier(*bound->image, bound->state, storage)) {
                    return false;
                }
                if (storage) {
                    pair.resources.writeStorageImage(
                        *ctx, baseBinding + i, bound->image->view(), VK_IMAGE_LAYOUT_GENERAL);
                } else {
                    pair.resources.writeSampledImage(
                        *ctx, baseBinding + i, bound->image->view(), VK_IMAGE_LAYOUT_GENERAL);
                }
            }
        }

        VkDeviceSize constantOffset = previousConstantOffset;
        if (dispatch.constantBufferDataSize != 0U && !dispatch.constantBufferDataMatchesPreviousDispatch) {
            if (dispatch.constantBufferData == nullptr || constantCursor > constantBuffer.size() ||
                this->receipt.constantStride > constantBuffer.size() - constantCursor) {
                return false;
            }
            constantOffset = constantCursor;
            constantBuffer.uploadData(dispatch.constantBufferData, dispatch.constantBufferDataSize, constantOffset);
            constantCursor += this->receipt.constantStride;
            previousConstantOffset = constantOffset;
            previousConstantSize = dispatch.constantBufferDataSize;
            hasPreviousConstant = true;
            ++receipt.constantUploadCount;
            receipt.constantBytesUploaded += dispatch.constantBufferDataSize;
        } else if (dispatch.constantBufferDataMatchesPreviousDispatch &&
                   (!hasPreviousConstant || previousConstantSize != dispatch.constantBufferDataSize)) {
            return false;
        }
        const std::uint32_t constantBinding =
            library->spirvBindingOffsets.constantBufferOffset + desc->constantBufferRegisterIndex;
        pair.constants.writeUniformBuffer(
            *ctx, constantBinding, constantBuffer.deviceAddress() + constantOffset, this->receipt.constantStride);

        if (!barriers.empty()) {
            core::pipelineBarrier(cmd, barriers);
            receipt.imageBarrierCount += static_cast<std::uint32_t>(barriers.size());
        }
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines[dispatch.pipelineIndex].get());
        const std::array<const core::DescriptorBufferWriter*, 2> writers{&pair.resources, &pair.constants};
        core::DescriptorBufferWriter::bindSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, writers);
        vkCmdDispatch(cmd, dispatch.gridWidth, dispatch.gridHeight, 1U);
        return true;
    }

    [[nodiscard]] bool recordImageBarrier(const core::Image& image, ResourceState& state, bool storage) {
        if (!image.isValid() || image.view() == VK_NULL_HANDLE) {
            return false;
        }
        const VkAccessFlags2 desiredAccess =
            storage ? (VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT) : VK_ACCESS_2_SHADER_READ_BIT;
        const bool firstUse = state.stages == VK_PIPELINE_STAGE_2_NONE;
        const bool stateChanged = state.layout != VK_IMAGE_LAYOUT_GENERAL || state.access != desiredAccess;
        const bool storageHazard = storage && (state.access & VK_ACCESS_2_SHADER_WRITE_BIT) != 0U;
        if (firstUse || stateChanged || storageHazard) {
            barriers.push_back(core::imageBarrier(image.handle(),
                                                  state.layout,
                                                  VK_IMAGE_LAYOUT_GENERAL,
                                                  state.stages,
                                                  state.access,
                                                  VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                                  desiredAccess));
        }
        state.layout = VK_IMAGE_LAYOUT_GENERAL;
        state.stages = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        state.access = desiredAccess;
        return true;
    }

    const DeviceContext* ctx = nullptr;
    VkExtent2D extent{};
    NrdAdapter host;
    ResourceReceipt receipt{};
    // Immutable samplers outlive every layout/pipeline that references them.
    std::vector<core::UniqueSampler> samplers;
    core::UniqueDescriptorSetLayout resourceLayout;
    core::UniqueDescriptorSetLayout constantLayout;
    core::UniquePipelineLayout pipelineLayout;
    std::vector<core::UniquePipeline> pipelines;
    std::vector<PoolResource> permanentPool;
    std::vector<PoolResource> transientPool;
    std::vector<DescriptorPair> descriptors;
    core::Buffer constantBuffer;
    std::vector<VkImageMemoryBarrier2> barriers;
    VkDeviceSize constantCursor = 0;
    VkDeviceSize previousConstantOffset = 0;
    std::uint32_t previousConstantSize = 0;
    bool hasPreviousConstant = false;
    std::uint64_t executions = 0;
    bool failed = false;
};

std::expected<NrdVulkanAdapter, VkResult> NrdVulkanAdapter::create(const DeviceContext& ctx, VkExtent2D extent) {
    if (!ctx.isValid() || ctx.physicalDevice == VK_NULL_HANDLE || ctx.allocator == VK_NULL_HANDLE ||
        ctx.graphicsQueue == VK_NULL_HANDLE || extent.width == 0U || extent.height == 0U ||
        extent.width > std::numeric_limits<std::uint16_t>::max() ||
        extent.height > std::numeric_limits<std::uint16_t>::max()) {
        return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
    }
    if (!ctx.shaderStorageImageWriteWithoutFormatSupported) {
        return std::unexpected(VK_ERROR_FEATURE_NOT_PRESENT);
    }
    if (vkGetDescriptorEXT == nullptr || vkGetDescriptorSetLayoutSizeEXT == nullptr ||
        vkGetDescriptorSetLayoutBindingOffsetEXT == nullptr || vkCmdBindDescriptorBuffersEXT == nullptr ||
        vkCmdSetDescriptorBufferOffsetsEXT == nullptr || !NrdAdapter::hasRequiredVulkanCapabilities(ctx)) {
        return std::unexpected(VK_ERROR_FEATURE_NOT_PRESENT);
    }
    auto host = NrdAdapter::create();
    if (!host) {
        return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
    }

    NrdVulkanAdapter adapter;
    adapter.m_impl = std::make_unique<Impl>(ctx, extent, std::move(*host));
    if (const VkResult result = adapter.m_impl->initialize(); result != VK_SUCCESS) {
        return std::unexpected(result);
    }
    return adapter;
}

NrdVulkanAdapter::NrdVulkanAdapter(NrdVulkanAdapter&& other) noexcept = default;
NrdVulkanAdapter& NrdVulkanAdapter::operator=(NrdVulkanAdapter&& other) noexcept {
    if (this != &other) {
        reset();
        m_impl = std::move(other.m_impl);
    }
    return *this;
}
NrdVulkanAdapter::~NrdVulkanAdapter() noexcept {
    reset();
}

std::expected<NrdVulkanAdapter::ExecutionReceipt, VkResult>
NrdVulkanAdapter::execute(const core::CommandPool& pool,
                          const Images& images,
                          const nrd::CommonSettings& settings) noexcept {
    if (m_impl == nullptr || !isValid() || pool.handle() == VK_NULL_HANDLE) {
        return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
    }
    Impl& impl = *m_impl;
    const auto matchesExtent = [](std::uint16_t value, std::uint32_t extentValue) {
        return static_cast<std::uint32_t>(value) == extentValue;
    };
    if (!impl.validateImages(images) || settings.isMotionVectorInWorldSpace || settings.motionVectorScale[2] == 0.0F ||
        settings.enableValidation || !NrdAdapter::validCommonSettings(settings) ||
        !matchesExtent(settings.resourceSize[0], impl.extent.width) ||
        !matchesExtent(settings.resourceSize[1], impl.extent.height) ||
        !matchesExtent(settings.resourceSizePrev[0], impl.extent.width) ||
        !matchesExtent(settings.resourceSizePrev[1], impl.extent.height) ||
        !matchesExtent(settings.rectSize[0], impl.extent.width) ||
        !matchesExtent(settings.rectSize[1], impl.extent.height) ||
        !matchesExtent(settings.rectSizePrev[0], impl.extent.width) ||
        !matchesExtent(settings.rectSizePrev[1], impl.extent.height)) {
        return std::unexpected(VK_ERROR_INITIALIZATION_FAILED);
    }

    auto fail = [&impl](VkResult result) -> std::expected<ExecutionReceipt, VkResult> {
        impl.failed = true;
        static_cast<void>(core::waitDeviceQuiescent(impl.ctx->device));
        return std::unexpected(result);
    };

    auto plan = impl.host.planFrame(settings);
    if (!plan) {
        return fail(VK_ERROR_INITIALIZATION_FAILED);
    }
    if (plan->dispatchCount > impl.descriptors.size()) {
        return fail(VK_ERROR_INITIALIZATION_FAILED);
    }
    auto cmd = pool.beginOneShot();
    if (!cmd) {
        return fail(cmd.error());
    }

    impl.constantCursor = 0;
    impl.previousConstantOffset = 0;
    impl.previousConstantSize = 0;
    impl.hasPreviousConstant = false;
    ExecutionReceipt receipt{};
    receipt.plan = *plan;
    std::array<BoundResource, 7> external{{
        {images.motion,
         {VK_IMAGE_LAYOUT_GENERAL,
          VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
          VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT}},
        {images.normalRoughness,
         {VK_IMAGE_LAYOUT_GENERAL,
          VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
          VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT}},
        {images.viewZ,
         {VK_IMAGE_LAYOUT_GENERAL,
          VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
          VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT}},
        {images.diffuseInput,
         {VK_IMAGE_LAYOUT_GENERAL,
          VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
          VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT}},
        {images.specularInput,
         {VK_IMAGE_LAYOUT_GENERAL,
          VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
          VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT}},
        {images.diffuseOutput,
         {VK_IMAGE_LAYOUT_GENERAL,
          VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
          VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT}},
        {images.specularOutput,
         {VK_IMAGE_LAYOUT_GENERAL,
          VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
          VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT}},
    }};
    for (std::uint32_t i = 0; i < plan->dispatchCount; ++i) {
        if (!impl.recordDispatch(*cmd, i, plan->dispatches[i], external, receipt)) {
            static_cast<void>(vkEndCommandBuffer(*cmd));
            pool.free(*cmd);
            return fail(VK_ERROR_INITIALIZATION_FAILED);
        }
    }
    if (const VkResult result = pool.endOneShot(*cmd); result != VK_SUCCESS) {
        return fail(result);
    }
    ++impl.executions;
    receipt.executionIndex = impl.executions;
    return receipt;
}

void NrdVulkanAdapter::reset() noexcept {
    if (m_impl == nullptr) {
        return;
    }
    if (m_impl->ctx != nullptr && m_impl->ctx->device != VK_NULL_HANDLE) {
        static_cast<void>(core::waitDeviceQuiescent(m_impl->ctx->device));
    }
    m_impl.reset();
}

bool NrdVulkanAdapter::isValid() const noexcept {
    return m_impl != nullptr && !m_impl->failed && m_impl->host.isValid() && m_impl->receipt.pipelineCount != 0U &&
           m_impl->constantBuffer.isValid();
}

const NrdAdapter* NrdVulkanAdapter::hostAdapter() const noexcept {
    return m_impl != nullptr ? &m_impl->host : nullptr;
}

NrdVulkanAdapter::ResourceReceipt NrdVulkanAdapter::resourceReceipt() const noexcept {
    return m_impl != nullptr ? m_impl->receipt : ResourceReceipt{};
}

std::uint64_t NrdVulkanAdapter::executionCount() const noexcept {
    return m_impl != nullptr ? m_impl->executions : 0U;
}

} // namespace harmonia::pipeline
