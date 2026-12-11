#pragma once

#include <vierkant/Material.hpp>
#include <vierkant/object_component.hpp>
#include <vierkant/transform.hpp>

namespace vierkant
{

//! the material-channels a decal can replace, as TextureType bits
static constexpr uint32_t DECAL_CHANNELS_ALL =
        static_cast<uint32_t>(TextureType::Color) | static_cast<uint32_t>(TextureType::Normal) |
        static_cast<uint32_t>(TextureType::Ao_rough_metal) | static_cast<uint32_t>(TextureType::Emission);

//! decal object-component. the box is the object-transform, scale gives the half-extents. projects along -y
struct decal_component_t
{
    VIERKANT_ENABLE_AS_COMPONENT();

    //! the decal look
    vierkant::MaterialId material = vierkant::MaterialId::nil();

    //! replaced channels, a subset of DECAL_CHANNELS_ALL. others keep the receiver's value
    uint32_t channels = DECAL_CHANNELS_ALL;

    //! blend of the decal albedo over the receiver albedo
    float albedo_mix = 1.f;

    //! 0: any angle, close to 1: only surfaces facing the projection
    float normal_fade = 0.f;

    //! fade-exponents along +y and -y, away from the box center
    float upper_fade = 0.3f;
    float lower_fade = 0.3f;

    //! higher values are on top
    int32_t sort_order = 0;
};

//! padded buffer-data
struct alignas(16) decal_t
{
    //! rows of the world -> box transform, box-space is [-1, 1]^3
    glm::vec4 world_to_box[3];

    glm::vec4 base_color;

    //! emission, already scaled by emissive_strength
    glm::vec3 emission;

    float roughness;
    float metalness;
    float occlusion;
    float albedo_mix;
    float normal_fade;
    float upper_fade;
    float lower_fade;

    //! replaced channels, as TextureType bits
    uint32_t channels;

    //! indices into the renderer's texture-array, 0 means 'no texture'
    uint32_t base_color_index;
    uint32_t normal_index;
    uint32_t ao_rough_metal_index;
    uint32_t emission_index;

    //! explicit trailing padding, the shader-side array-stride follows the declared members only
    uint32_t pad;
};
static_assert(sizeof(decal_t) == 128, "decal_t layout must match shader-side (ray_common.slang)");

static inline decal_t convert_decal(const vierkant::decal_component_t &decal, const vierkant::material_t &material,
                                    const vierkant::transform_t &t)
{
    decal_t ret = {};
    const glm::mat4 world_to_box = glm::transpose(glm::inverse(vierkant::mat4_cast(t)));
    for(uint32_t i = 0; i < 3; ++i) { ret.world_to_box[i] = world_to_box[i]; }

    ret.base_color = material.base_color;
    ret.emission = material.emission * material.emissive_strength;
    ret.roughness = material.roughness;
    ret.metalness = material.metalness;
    ret.occlusion = material.occlusion;
    ret.albedo_mix = decal.albedo_mix;
    ret.normal_fade = decal.normal_fade;
    ret.upper_fade = decal.upper_fade;
    ret.lower_fade = decal.lower_fade;
    ret.channels = decal.channels & DECAL_CHANNELS_ALL;

    // texture-indices stay 0, renderers own their texture-array and resolve them
    return ret;
}

}// namespace vierkant
