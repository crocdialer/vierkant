#include <deque>
#include <vierkant/heap_blocks.hpp>

#include <ranges>

namespace vierkant
{

namespace
{

VkSpirvResourceTypeFlagsEXT resource_mask(VkDescriptorType type)
{
    switch(type)
    {
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: return VK_SPIRV_RESOURCE_TYPE_UNIFORM_BUFFER_BIT_EXT;
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
            return VK_SPIRV_RESOURCE_TYPE_READ_ONLY_STORAGE_BUFFER_BIT_EXT |
                   VK_SPIRV_RESOURCE_TYPE_READ_WRITE_STORAGE_BUFFER_BIT_EXT;
        case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: return VK_SPIRV_RESOURCE_TYPE_SAMPLED_IMAGE_BIT_EXT;
        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
            return VK_SPIRV_RESOURCE_TYPE_READ_ONLY_IMAGE_BIT_EXT | VK_SPIRV_RESOURCE_TYPE_READ_WRITE_IMAGE_BIT_EXT;
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: return VK_SPIRV_RESOURCE_TYPE_COMBINED_SAMPLED_IMAGE_BIT_EXT;
        case VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR:
            return VK_SPIRV_RESOURCE_TYPE_ACCELERATION_STRUCTURE_BIT_EXT;

        // inline uniform-blocks are uniform-buffers into their data in the resource-block
        case VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK: return VK_SPIRV_RESOURCE_TYPE_UNIFORM_BUFFER_BIT_EXT;
        default: break;
    }
    throw std::runtime_error("descriptor-heap: unsupported descriptor-type -> " + std::to_string(type));
}

//! resource- and sampler-block sizes in bytes, including a variable-count binding
std::pair<uint32_t, uint32_t> heap_block_size(const heap_block_layout_t &layout, const descriptor_map_t &descriptors)
{
    std::pair<uint32_t, uint32_t> ret = {layout.num_bytes, layout.num_sampler_bytes};

    for(const auto &b: layout.bindings)
    {
        if(!b.variable_count) { continue; }
        const auto &desc = descriptors.at(b.binding);
        auto count = static_cast<uint32_t>(std::max({desc.images.size(), desc.buffers.size(), size_t(1)}));
        ret.first = std::max(ret.first, b.offset + count * b.stride);
        if(b.sampler_stride) { ret.second = std::max(ret.second, b.sampler_offset + count * b.sampler_stride); }
    }
    return ret;
}

//! push-data offset of the first heap_block_ref_t, past all push-constants
//! push-data is built on the stack, 256 bytes is maxPushDataSize of current drivers
constexpr uint32_t max_push_data_size = 256;

uint32_t heap_push_offset(const std::vector<VkPushConstantRange> &push_constant_ranges)
{
    uint32_t end = 0;
    for(const auto &range: push_constant_ranges) { end = std::max(end, range.offset + range.size); }
    return align_up(end, 4);
}

bool is_image(VkDescriptorType type)
{
    return type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
           type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
}

}// namespace

///////////////////////////////////////////////////////////////////////////////////////////////////

heap_block_layout_t create_heap_block_layout(const vierkant::DevicePtr &device, const descriptor_map_t &descriptors)
{
    const auto &props = device->properties().descriptor_heap;

    heap_block_layout_t ret;
    ret.alignment = std::max(props.imageDescriptorAlignment, props.bufferDescriptorAlignment);

    for(const auto &[binding, desc]: descriptors)
    {
        if(!ret.bindings.empty() && ret.bindings.back().variable_count)
        {
            throw std::runtime_error("descriptor-heap: variable-count binding must be the last binding");
        }

        // throws for unsupported types
        resource_mask(desc.type);

        heap_block_layout_t::binding_t b = {};
        b.binding = binding;
        b.type = desc.type;
        b.variable_count = desc.variable_count;
        b.count = std::max<uint32_t>({1, static_cast<uint32_t>(desc.images.size()),
                                      static_cast<uint32_t>(desc.buffers.size()),
                                      static_cast<uint32_t>(desc.acceleration_structures.size())});

        uint32_t size = is_image(desc.type) ? props.imageDescriptorSize : props.bufferDescriptorSize;
        uint32_t alignment = is_image(desc.type) ? props.imageDescriptorAlignment : props.bufferDescriptorAlignment;

        b.offset = align_up(ret.num_bytes, alignment);
        b.stride = align_up(size, alignment);
        if(!b.variable_count) { ret.num_bytes = b.offset + b.count * b.stride; }

        if(desc.type == VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK)
        {
            // a uniform-buffer descriptor, followed by its data
            const auto ubo_alignment =
                    static_cast<uint32_t>(device->properties().core.limits.minUniformBufferOffsetAlignment);
            ret.alignment = std::max(ret.alignment, ubo_alignment);
            b.data_offset = align_up(ret.num_bytes, ubo_alignment);
            ret.num_bytes = b.data_offset + static_cast<uint32_t>(desc.inline_uniform_block.size());
        }

        if(desc.type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
        {
            b.sampler_offset = align_up(ret.num_sampler_bytes, props.samplerDescriptorAlignment);
            b.sampler_stride = align_up(props.samplerDescriptorSize, props.samplerDescriptorAlignment);
            if(!b.variable_count) { ret.num_sampler_bytes = b.sampler_offset + b.count * b.sampler_stride; }
        }
        ret.bindings.push_back(b);
    }
    return ret;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

HeapBlockLayoutPtr find_or_create_heap_block_layout(const vierkant::DevicePtr &device, descriptor_map_t descriptors,
                                                    std::unordered_map<descriptor_map_t, HeapBlockLayoutPtr> &cache)
{
    // keep types and array-lengths, drop everything else
    for(auto &desc: descriptors | std::views::values)
    {
        if(desc.variable_count)
        {
            desc.images.clear();
            desc.buffers.clear();
            desc.acceleration_structures.clear();
        }
        for(auto &img: desc.images) { img.reset(); }
        for(auto &buf: desc.buffers) { buf.reset(); }
        for(auto &as: desc.acceleration_structures) { as.reset(); }
        desc.image_views.clear();
        desc.buffer_ranges.clear();
        std::ranges::fill(desc.inline_uniform_block, 0);
    }

    auto it = cache.find(descriptors);
    if(it == cache.end())
    {
        auto layout = std::make_shared<heap_block_layout_t>(create_heap_block_layout(device, descriptors));
        it = cache.emplace(std::move(descriptors), std::move(layout)).first;
    }
    return it->second;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void cmd_push_heap_data(VkCommandBuffer command_buffer, const std::vector<VkPushConstantRange> &push_constant_ranges,
                        std::span<const uint8_t> push_constants, std::span<const heap_block_ref_t> blocks)
{
    uint32_t push_offset = heap_push_offset(push_constant_ranges);
    if(push_constants.size() > push_offset)
    {
        throw std::runtime_error("descriptor-heap: push-constants exceed the pipeline's push-constant ranges");
    }

    std::array<uint8_t, max_push_data_size> push_data{};
    size_t num_bytes = push_offset + blocks.size_bytes();
    if(num_bytes > push_data.size()) { throw std::runtime_error("descriptor-heap: push-data exceeds 256 bytes"); }
    memcpy(push_data.data(), push_constants.data(), push_constants.size());
    memcpy(push_data.data() + push_offset, blocks.data(), blocks.size_bytes());

    VkPushDataInfoEXT push_info = {};
    push_info.sType = VK_STRUCTURE_TYPE_PUSH_DATA_INFO_EXT;
    push_info.data = {push_data.data(), num_bytes};
    vkCmdPushDataEXT(command_buffer, &push_info);
}

///////////////////////////////////////////////////////////////////////////////////////////////////

std::vector<VkDescriptorSetAndBindingMappingEXT>
create_heap_mappings(const vierkant::DevicePtr &device, const std::vector<HeapBlockLayoutPtr> &layouts,
                     const std::vector<VkPushConstantRange> &push_constant_ranges)
{
    const uint32_t push_offset = heap_push_offset(push_constant_ranges);
    const auto max_size =
            std::min<VkDeviceSize>(device->properties().descriptor_heap.maxPushDataSize, max_push_data_size);
    if(push_offset + layouts.size() * sizeof(heap_block_ref_t) > max_size)
    {
        throw std::runtime_error("descriptor-heap: push-data exceeds maxPushDataSize");
    }

    std::vector<VkDescriptorSetAndBindingMappingEXT> ret;

    for(uint32_t set = 0; set < layouts.size(); ++set)
    {
        const uint32_t block_offset = push_offset + set * sizeof(heap_block_ref_t);

        for(const auto &b: layouts[set]->bindings)
        {
            VkDescriptorSetAndBindingMappingEXT mapping = {};
            mapping.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_AND_BINDING_MAPPING_EXT;
            mapping.descriptorSet = set;
            mapping.firstBinding = b.binding;
            mapping.bindingCount = 1;
            mapping.resourceMask = resource_mask(b.type);

            // the pushed resource-offset is a byte-offset, used as-is
            const uint32_t resource_push_offset = block_offset + offsetof(heap_block_ref_t, resource_offset);

            mapping.source = VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_PUSH_INDEX_EXT;

            auto &push_index = mapping.sourceData.pushIndex;
            push_index.heapOffset = b.offset;
            push_index.pushOffset = resource_push_offset;
            push_index.heapIndexStride = 1;
            push_index.heapArrayStride = b.stride;

            if(b.type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
            {
                push_index.samplerHeapOffset = b.sampler_offset;
                push_index.samplerPushOffset = block_offset + offsetof(heap_block_ref_t, sampler_offset);
                push_index.samplerHeapIndexStride = 1;
                push_index.samplerHeapArrayStride = b.sampler_stride;
            }
            ret.push_back(mapping);
        }
    }
    return ret;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

HeapBlockAllocator::HeapBlockAllocator(DescriptorHeapPtr heap) : m_heap(std::move(heap)) {}

///////////////////////////////////////////////////////////////////////////////////////////////////

heap_block_ref_t HeapBlockAllocator::write(const heap_block_layout_t &layout, const descriptor_map_t &descriptors)
{
    const auto &device = m_heap->device();
    const auto &props = device->properties().descriptor_heap;
    const auto [num_bytes, num_sampler_bytes] = heap_block_size(layout, descriptors);

    heap_block_ref_t ret = {};
    uint8_t *block_data = nullptr;

    if(num_bytes)
    {
        VkDeviceSize offset = allocate(num_bytes, layout.alignment);
        ret.resource_offset = static_cast<uint32_t>(offset);
        block_data = m_ranges.back()->data() + (offset - m_ranges.back()->offset());
    }

    // write-inputs, pointers into these must stay valid until the writes
    std::vector<VkResourceDescriptorInfoEXT> resource_infos;
    std::vector<VkHostAddressRangeEXT> resource_dst;
    std::vector<sampler_slot_t> sampler_slots;
    std::deque<VkDeviceAddressRangeEXT> address_ranges;
    std::deque<VkImageDescriptorInfoEXT> image_infos;

    auto add_resource = [&](VkDescriptorType type, VkResourceDescriptorDataEXT data, uint32_t offset) {
        VkResourceDescriptorInfoEXT info = {};
        info.sType = VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT;
        info.type = type;
        info.data = data;
        resource_infos.push_back(info);
        const uint32_t size = is_image(type) ? props.imageDescriptorSize : props.bufferDescriptorSize;
        resource_dst.push_back({block_data + offset, size});
    };

    for(const auto &b: layout.bindings)
    {
        switch(const auto &desc = descriptors.at(b.binding); desc.type)
        {
            case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
            case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
            {
                uint32_t j = 0;
                for(uint32_t i = 0; i < desc.buffers.size(); ++i)
                {
                    const auto &buf = desc.buffers[i];
                    if(!buf || !buf->handle()) { continue; }
                    if(!buf->device_address())
                    {
                        throw std::runtime_error("descriptor-heap: buffer without device-address");
                    }
                    auto range = i < desc.buffer_ranges.size() ? desc.buffer_ranges[i] : descriptor_t::buffer_range_t{};
                    auto &address_range = address_ranges.emplace_back();
                    address_range.address = buf->device_address() + range.offset;
                    address_range.size = range.range ? range.range : buf->num_bytes() - range.offset;
                    add_resource(desc.type, {.pAddressRange = &address_range}, b.offset + j++ * b.stride);
                }
                break;
            }

            case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
            case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
            case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
            {
                uint32_t j = 0;
                for(uint32_t i = 0; i < desc.images.size(); ++i)
                {
                    const auto &img = desc.images[i];
                    if(!img) { continue; }

                    auto &image_info = image_infos.emplace_back();
                    image_info.sType = VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT;
                    image_info.pView = i < desc.image_views.size() ? &desc.image_views[i].info : &img->view().info;
                    image_info.layout = img->image_layout();
                    if(image_info.layout == VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL)
                    {
                        image_info.layout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
                    }

                    // combined image-samplers are sampled images in the resource-heap
                    auto resource_type = desc.type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                                 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE
                                                 : desc.type;
                    add_resource(resource_type, {.pImage = &image_info}, b.offset + j * b.stride);

                    if(desc.type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
                    {
                        sampler_slots.push_back({b.sampler_offset + j * b.sampler_stride, img->sampler_state()});
                    }
                    j++;
                }
                break;
            }

            case VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK:
            {
                memcpy(block_data + b.data_offset, desc.inline_uniform_block.data(), desc.inline_uniform_block.size());
                auto &address_range = address_ranges.emplace_back();
                address_range.address = m_heap->buffer(DescriptorHeapType::RESOURCE)->device_address() +
                                        ret.resource_offset + b.data_offset;
                address_range.size = desc.inline_uniform_block.size();
                add_resource(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, {.pAddressRange = &address_range}, b.offset);
                break;
            }

            case VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR:
            {
                for(uint32_t i = 0; i < desc.acceleration_structures.size(); ++i)
                {
                    VkAccelerationStructureDeviceAddressInfoKHR address_info = {};
                    address_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
                    address_info.accelerationStructure = desc.acceleration_structures[i].get();

                    // size 0: the range is not checked against the backing buffer
                    auto &address_range = address_ranges.emplace_back();
                    address_range.address = vkGetAccelerationStructureDeviceAddressKHR(device->handle(), &address_info);
                    add_resource(desc.type, {.pAddressRange = &address_range}, b.offset + i * b.stride);
                }
                break;
            }
            // other types throw in create_heap_block_layout
            default: break;
        }
    }

    if(!resource_infos.empty())
    {
        vkCheck(vkWriteResourceDescriptorsEXT(device->handle(), resource_infos.size(), resource_infos.data(),
                                              resource_dst.data()),
                "HeapBlockAllocator::write: vkWriteResourceDescriptorsEXT failed");
    }
    if(num_sampler_bytes)
    {
        auto sampler_block = m_heap->sampler_block(sampler_slots, num_sampler_bytes);
        ret.sampler_offset = static_cast<uint32_t>(sampler_block->offset());
        m_sampler_blocks.insert(std::move(sampler_block));
    }
    return ret;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void HeapBlockAllocator::reset()
{
    m_sampler_blocks.clear();
    m_num_bytes_used = 0;

    if(m_ranges.size() > 1)
    {
        // merge into one range of the combined size
        VkDeviceSize num_bytes = 0;
        for(const auto &r: m_ranges) { num_bytes += r->num_bytes(); }
        m_ranges.clear();
        m_ranges.push_back(m_heap->create_range(DescriptorHeapType::RESOURCE, num_bytes));
    }
}

///////////////////////////////////////////////////////////////////////////////////////////////////

VkDeviceSize HeapBlockAllocator::allocate(const VkDeviceSize num_bytes, const VkDeviceSize alignment)
{
    // initial range-size, it doubles when full
    constexpr VkDeviceSize initial_num_bytes = 16 << 10;

    // at most two passes, a new range fits the block
    while(true)
    {
        if(!m_ranges.empty())
        {
            // align relative to the heap-start, which is what descriptor-alignments refer to
            const auto &range = *m_ranges.back();
            VkDeviceSize offset = align_up(range.offset() + m_num_bytes_used, alignment);
            if(offset + num_bytes <= range.offset() + range.num_bytes())
            {
                m_num_bytes_used = offset + num_bytes - range.offset();
                return offset;
            }
        }
        VkDeviceSize size = m_ranges.empty() ? initial_num_bytes : 2 * m_ranges.back()->num_bytes();
        m_ranges.push_back(m_heap->create_range(DescriptorHeapType::RESOURCE, std::max(size, num_bytes + alignment)));
        m_num_bytes_used = 0;
    }
}

}// namespace vierkant
