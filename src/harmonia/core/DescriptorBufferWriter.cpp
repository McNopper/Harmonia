#include "harmonia/core/DescriptorBufferWriter.hpp"

#include <algorithm>
#include <limits>
#include <numeric>

#include "harmonia/core/Logger.hpp"

namespace harmonia::core {

bool DescriptorBufferWriter::init(const DeviceContext& ctx,
                                  VkDescriptorSetLayout setLayout,
                                  std::uint32_t numBindings,
                                  const char* name) {
    std::vector<std::uint32_t> bindings(numBindings);
    std::iota(bindings.begin(), bindings.end(), 0U);
    return init(ctx, setLayout, bindings, name);
}

bool DescriptorBufferWriter::init(const DeviceContext& ctx,
                                  VkDescriptorSetLayout setLayout,
                                  std::span<const std::uint32_t> bindingIndices,
                                  const char* name) {
    shutdown();
    if (!ctx.isValid() || ctx.physicalDevice == VK_NULL_HANDLE || setLayout == VK_NULL_HANDLE ||
        bindingIndices.empty() || vkGetDescriptorSetLayoutSizeEXT == nullptr ||
        vkGetDescriptorSetLayoutBindingOffsetEXT == nullptr) {
        return false;
    }

    const auto maximum = std::max_element(bindingIndices.begin(), bindingIndices.end());
    if (*maximum == std::numeric_limits<std::uint32_t>::max()) {
        return false;
    }
    m_bindingOffsets.resize(static_cast<std::size_t>(*maximum) + 1U);
    m_bindingDeclared.resize(m_bindingOffsets.size(), false);
    for (const std::uint32_t binding : bindingIndices) {
        if (m_bindingDeclared[binding]) {
            shutdown();
            return false;
        }
        m_bindingDeclared[binding] = true;
    }

    // Query descriptor buffer properties.
    VkPhysicalDeviceDescriptorBufferPropertiesEXT props{};
    props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_PROPERTIES_EXT;
    VkPhysicalDeviceProperties2 props2{};
    props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    props2.pNext = &props;
    vkGetPhysicalDeviceProperties2(ctx.physicalDevice, &props2);

    m_storageBufDescSize = props.storageBufferDescriptorSize;
    m_uniformBufDescSize = props.uniformBufferDescriptorSize;
    m_storageImgDescSize = props.storageImageDescriptorSize;
    m_sampledImgDescSize = props.sampledImageDescriptorSize;
    m_samplerDescSize = props.samplerDescriptorSize;
    m_combinedImgSamplerDescSize = props.combinedImageSamplerDescriptorSize;
    m_accelStructDescSize = props.accelerationStructureDescriptorSize;

    // Query layout size and only the declared (possibly sparse) binding offsets.
    vkGetDescriptorSetLayoutSizeEXT(ctx.device, setLayout, &m_layoutSize);
    for (const std::uint32_t binding : bindingIndices) {
        vkGetDescriptorSetLayoutBindingOffsetEXT(ctx.device, setLayout, binding, &m_bindingOffsets[binding]);
    }

    // Create a host-visible descriptor buffer. Zero storage makes partially
    // bound, shader-unreferenced slots deterministic; active descriptors are
    // still written explicitly below through the typed methods.
    auto buf =
        Buffer::create(ctx,
                       std::max<VkDeviceSize>(m_layoutSize, 256),
                       VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                       VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                       name);
    if (!buf || buf->mappedData() == nullptr) {
        Logger::error("DescriptorBufferWriter: failed to create mapped buffer '{}'", name);
        return false;
    }
    m_buffer = std::move(*buf);
    std::memset(m_buffer.mappedData(), 0, static_cast<std::size_t>(m_layoutSize));
    return true;
}

void DescriptorBufferWriter::shutdown() {
    m_buffer = {};
    m_bindingOffsets.clear();
    m_bindingDeclared.clear();
    m_layoutSize = 0;
}

VkDeviceSize DescriptorBufferWriter::bindingOffset(std::uint32_t binding) const {
    if (binding >= m_bindingOffsets.size() || !m_bindingDeclared[binding]) {
        Logger::error("DescriptorBufferWriter: binding {} is not declared", binding);
        return 0;
    }
    return m_bindingOffsets[binding];
}

void DescriptorBufferWriter::writeRaw(VkDeviceSize offset, const void* data, std::size_t size) {
    if (m_buffer.mappedData() == nullptr || data == nullptr || offset > m_layoutSize || size > m_layoutSize - offset) {
        Logger::error("DescriptorBufferWriter: invalid descriptor write (offset={} size={} capacity={})",
                      offset,
                      size,
                      m_layoutSize);
        return;
    }
    std::memcpy(static_cast<std::uint8_t*>(m_buffer.mappedData()) + offset, data, size);
}

void DescriptorBufferWriter::writeDescriptor(const DeviceContext& ctx,
                                             const VkDescriptorGetInfoEXT& info,
                                             std::uint32_t type,
                                             VkDeviceSize offset) {
    VkDeviceSize descSize = 0;
    switch (type) {
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
        descSize = m_storageBufDescSize;
        break;
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
        descSize = m_uniformBufDescSize;
        break;
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
        descSize = m_storageImgDescSize;
        break;
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
        descSize = m_sampledImgDescSize;
        break;
    case VK_DESCRIPTOR_TYPE_SAMPLER:
        descSize = m_samplerDescSize;
        break;
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
        descSize = m_combinedImgSamplerDescSize;
        break;
    case VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR:
        descSize = m_accelStructDescSize;
        break;
    default:
        Logger::error("DescriptorBufferWriter: unsupported descriptor type {}", type);
        return;
    }
    alignas(16) std::uint8_t data[256] = {};
    vkGetDescriptorEXT(ctx.device, &info, descSize, data);
    writeRaw(offset, data, descSize);
}

void DescriptorBufferWriter::writeStorageBuffer(const DeviceContext& ctx,
                                                std::uint32_t binding,
                                                VkDeviceAddress address,
                                                VkDeviceSize range) {
    const VkDescriptorAddressInfoEXT addrInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT,
        .pNext = nullptr,
        .address = address,
        .range = range,
        .format = VK_FORMAT_UNDEFINED,
    };
    const VkDescriptorGetInfoEXT info{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT,
        .pNext = nullptr,
        .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .data = {.pStorageBuffer = &addrInfo},
    };
    writeDescriptor(ctx, info, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, bindingOffset(binding));
}

void DescriptorBufferWriter::writeUniformBuffer(const DeviceContext& ctx,
                                                std::uint32_t binding,
                                                VkDeviceAddress address,
                                                VkDeviceSize range) {
    const VkDescriptorAddressInfoEXT addrInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT,
        .pNext = nullptr,
        .address = address,
        .range = range,
        .format = VK_FORMAT_UNDEFINED,
    };
    const VkDescriptorGetInfoEXT info{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT,
        .pNext = nullptr,
        .type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
        .data = {.pUniformBuffer = &addrInfo},
    };
    writeDescriptor(ctx, info, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, bindingOffset(binding));
}

void DescriptorBufferWriter::writeUniformBufferHandle(const DeviceContext& ctx,
                                                      std::uint32_t binding,
                                                      const Buffer& buffer) {
    writeUniformBufferHandle(ctx, binding, buffer.handle(), buffer.size());
}

void DescriptorBufferWriter::writeUniformBufferHandle(const DeviceContext& ctx,
                                                      std::uint32_t binding,
                                                      VkBuffer buffer,
                                                      VkDeviceSize size) {
    if (buffer == VK_NULL_HANDLE) {
        writeUniformBuffer(ctx, binding, 0, VK_WHOLE_SIZE);
        return;
    }
    const VkBufferDeviceAddressInfo addrInfo{
        .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .pNext = nullptr, .buffer = buffer};
    writeUniformBuffer(ctx, binding, vkGetBufferDeviceAddress(ctx.device, &addrInfo), size);
}

void DescriptorBufferWriter::writeStorageBufferHandle(const DeviceContext& ctx,
                                                      std::uint32_t binding,
                                                      const Buffer& buffer) {
    writeStorageBufferHandle(ctx, binding, buffer.handle(), buffer.size());
}

void DescriptorBufferWriter::writeStorageBufferHandle(const DeviceContext& ctx,
                                                      std::uint32_t binding,
                                                      VkBuffer buffer,
                                                      VkDeviceSize size) {
    // VK14 nullDescriptor: a null handle produces a null descriptor (reads return zeros).
    if (buffer == VK_NULL_HANDLE) {
        writeStorageBuffer(ctx, binding, 0, VK_WHOLE_SIZE);
        return;
    }
    const VkBufferDeviceAddressInfo addrInfo{
        .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .pNext = nullptr, .buffer = buffer};
    writeStorageBuffer(ctx, binding, vkGetBufferDeviceAddress(ctx.device, &addrInfo), size);
}

void DescriptorBufferWriter::writeStorageImage(const DeviceContext& ctx,
                                               std::uint32_t binding,
                                               VkImageView imageView,
                                               VkImageLayout layout) {
    const VkDescriptorImageInfo imgInfo{VK_NULL_HANDLE, imageView, layout};
    const VkDescriptorGetInfoEXT info{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT,
        .pNext = nullptr,
        .type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
        .data = {.pStorageImage = &imgInfo},
    };
    writeDescriptor(ctx, info, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, bindingOffset(binding));
}

void DescriptorBufferWriter::writeSampledImage(const DeviceContext& ctx,
                                               std::uint32_t binding,
                                               VkImageView imageView,
                                               VkImageLayout layout) {
    const VkDescriptorImageInfo imgInfo{VK_NULL_HANDLE, imageView, layout};
    const VkDescriptorGetInfoEXT info{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT,
        .pNext = nullptr,
        .type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
        .data = {.pSampledImage = &imgInfo},
    };
    writeDescriptor(ctx, info, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, bindingOffset(binding));
}

void DescriptorBufferWriter::writeSampler(const DeviceContext& ctx, std::uint32_t binding, VkSampler sampler) {
    const VkDescriptorGetInfoEXT info{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT,
        .pNext = nullptr,
        .type = VK_DESCRIPTOR_TYPE_SAMPLER,
        .data = {.pSampler = &sampler},
    };
    writeDescriptor(ctx, info, VK_DESCRIPTOR_TYPE_SAMPLER, bindingOffset(binding));
}

void DescriptorBufferWriter::writeCombinedImageSampler(const DeviceContext& ctx,
                                                       std::uint32_t binding,
                                                       std::uint32_t arrayElement,
                                                       VkSampler sampler,
                                                       VkImageView imageView,
                                                       VkImageLayout layout) {
    const VkDescriptorImageInfo imgInfo{sampler, imageView, layout};
    const VkDescriptorGetInfoEXT info{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT,
        .pNext = nullptr,
        .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .data = {.pCombinedImageSampler = &imgInfo},
    };
    // Array elements are consecutive: offset = bindingOffset + arrayElement * descriptorSize.
    writeDescriptor(ctx,
                    info,
                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                    bindingOffset(binding) + arrayElement * m_combinedImgSamplerDescSize);
}

void DescriptorBufferWriter::writeAccelerationStructure(const DeviceContext& ctx,
                                                        std::uint32_t binding,
                                                        VkAccelerationStructureKHR as) {
    // VkDescriptorDataEXT::accelerationStructure is a VkDeviceAddress, not a handle.
    const VkAccelerationStructureDeviceAddressInfoKHR addrInfo{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR,
        .pNext = nullptr,
        .accelerationStructure = as,
    };
    const VkDescriptorGetInfoEXT info{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT,
        .pNext = nullptr,
        .type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
        .data = {.accelerationStructure = vkGetAccelerationStructureDeviceAddressKHR(ctx.device, &addrInfo)},
    };
    writeDescriptor(ctx, info, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, bindingOffset(binding));
}

void DescriptorBufferWriter::bind(VkCommandBuffer cmd,
                                  VkPipelineBindPoint bindPoint,
                                  VkPipelineLayout layout,
                                  std::uint32_t firstSet) const {
    const VkDescriptorBufferBindingInfoEXT bindingInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT,
        .pNext = nullptr,
        .address = m_buffer.deviceAddress(),
        .usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT,
    };
    vkCmdBindDescriptorBuffersEXT(cmd, 1, &bindingInfo);
    constexpr std::uint32_t bufferIndex = 0;
    constexpr VkDeviceSize offset = 0;
    vkCmdSetDescriptorBufferOffsetsEXT(cmd, bindPoint, layout, firstSet, 1, &bufferIndex, &offset);
}

void DescriptorBufferWriter::bindSets(VkCommandBuffer cmd,
                                      VkPipelineBindPoint bindPoint,
                                      VkPipelineLayout layout,
                                      std::uint32_t firstSet,
                                      std::span<const DescriptorBufferWriter* const> writers) {
    if (writers.empty())
        return;
    // Bind all descriptor buffers.
    std::vector<VkDescriptorBufferBindingInfoEXT> bindingInfos;
    bindingInfos.reserve(writers.size());
    for (const auto* w : writers) {
        bindingInfos.push_back(VkDescriptorBufferBindingInfoEXT{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT,
            .pNext = nullptr,
            .address = w->deviceAddress(),
            .usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT,
        });
    }
    vkCmdBindDescriptorBuffersEXT(cmd, static_cast<std::uint32_t>(bindingInfos.size()), bindingInfos.data());
    // Set offsets: each writer is one set at offset 0 in its own buffer.
    std::vector<std::uint32_t> bufferIndices(writers.size());
    std::vector<VkDeviceSize> offsets(writers.size(), 0);
    for (std::size_t i = 0; i < writers.size(); ++i)
        bufferIndices[i] = static_cast<std::uint32_t>(i);
    vkCmdSetDescriptorBufferOffsetsEXT(cmd,
                                       bindPoint,
                                       layout,
                                       firstSet,
                                       static_cast<std::uint32_t>(writers.size()),
                                       bufferIndices.data(),
                                       offsets.data());
}

} // namespace harmonia::core
