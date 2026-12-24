#include <vierkant/DescriptorHeap.hpp>
#include <vierkant/RayBuilder.hpp>
#include <vierkant/RayTracer.hpp>
#include <vierkant/device_features.hpp>

namespace vierkant
{

VkPhysicalDevice select_physical_device(const vierkant::Instance &instance)
{
    const auto &physical_devices = instance.physical_devices();

    for(const auto &pd: physical_devices)
    {
        if(device_properties(pd).properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) { return pd; }
    }
    return physical_devices.empty() ? VK_NULL_HANDLE : physical_devices.front();
}

device_features_t supported_features(VkPhysicalDevice physical_device, const device_features_t &wanted)
{
    auto supported = [physical_device](const std::vector<const char *> &extensions) {
        return check_device_extension_support(physical_device, extensions);
    };
    const bool acceleration_structures = supported(RayBuilder::required_extensions());

    device_features_t ret = wanted;
    ret.ray_queries &= acceleration_structures && supported({VK_KHR_RAY_QUERY_EXTENSION_NAME});
    ret.raytracing_pipeline &= acceleration_structures && supported(RayTracer::required_extensions());
    ret.opacity_micromaps &=
            (ret.ray_queries || ret.raytracing_pipeline) && supported({VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME});
    ret.mesh_shader &= supported({VK_EXT_MESH_SHADER_EXTENSION_NAME});
    ret.descriptor_heap &= supported(DescriptorHeap::required_extensions());
    return ret;
}

std::vector<const char *> required_extensions(const device_features_t &features)
{
    std::vector<const char *> ret;
    auto add = [&ret](const std::vector<const char *> &extensions) {
        ret.insert(ret.end(), extensions.begin(), extensions.end());
    };
    if(features.ray_queries || features.raytracing_pipeline) { add(RayBuilder::required_extensions()); }
    if(features.ray_queries) { add({VK_KHR_RAY_QUERY_EXTENSION_NAME}); }
    if(features.raytracing_pipeline) { add(RayTracer::required_extensions()); }
    if(features.opacity_micromaps) { add({VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME}); }
    if(features.mesh_shader) { add({VK_EXT_MESH_SHADER_EXTENSION_NAME}); }
    if(features.descriptor_heap) { add(DescriptorHeap::required_extensions()); }
    return ret;
}

VkBufferUsageFlags mesh_buffer_flags(const device_features_t &features)
{
    VkBufferUsageFlags ret = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;

    if(features.ray_queries || features.raytracing_pipeline)
    {
        ret |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    }
    return ret;
}

}// namespace vierkant
