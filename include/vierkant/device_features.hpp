#pragma once

#include <vector>

#include <vierkant/Instance.hpp>

namespace vierkant
{

//! optional device-features, used by the scene-renderers
struct device_features_t
{
    bool ray_queries = true;
    bool raytracing_pipeline = true;
    bool opacity_micromaps = true;
    bool mesh_shader = true;

    //! bind descriptors through VK_EXT_descriptor_heap
    bool descriptor_heap = true;

    bool operator==(const device_features_t &other) const = default;
};

//! first discrete GPU, or the first one if there is none. returns VK_NULL_HANDLE without any GPU.
VkPhysicalDevice select_physical_device(const vierkant::Instance &instance);

//! the subset of 'wanted' that a GPU supports. a feature is off if one it depends on is off.
device_features_t supported_features(VkPhysicalDevice physical_device, const device_features_t &wanted = {});

//! device-extensions for a set of features, see 'supported_features'.
std::vector<const char *> required_extensions(const device_features_t &features);

//! usage-flags for mesh-buffers, as required by the scene-renderers.
VkBufferUsageFlags mesh_buffer_flags(const device_features_t &features);

}// namespace vierkant
