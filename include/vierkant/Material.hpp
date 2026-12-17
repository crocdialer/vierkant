//
// Created by crocdialer on 7/27/19.
//

#pragma once

#include <crocore/Image.hpp>
#include <crocore/NamedUUID.hpp>
#include <variant>
#include <vierkant/Geometry.hpp>
#include <vierkant/Image.hpp>
#include <vierkant/Pipeline.hpp>
#include <vierkant/hash.hpp>
#include <vierkant/texture_block_compression.hpp>

namespace vierkant
{

//! define resource-identifiers
DEFINE_NAMED_UUID(MaterialId)
DEFINE_NAMED_UUID(TextureId)
DEFINE_NAMED_UUID(SamplerId)

//! composite key: a texture id paired with the sampler it is realized with
struct texture_key_t
{
    vierkant::TextureId texture_id = vierkant::TextureId::nil();
    vierkant::SamplerId sampler_id = vierkant::SamplerId::nil();
    bool operator==(const texture_key_t &) const = default;
};

enum class BlendMode : uint8_t
{
    Opaque = 0,
    Blend = 1,
    Mask = 2
};

enum class CullMode : uint8_t
{
    None = 0,
    Front,
    Back,
    FrontAndBack
};

enum class TextureType : uint32_t
{
    Color = 0x001,
    Normal = 0x002,
    Ao_rough_metal = 0x004,
    Emission = 0x008,
    Displacement = 0x010,
    VolumeThickness = 0x020,
    Transmission = 0x040,
    Clearcoat = 0x080,
    SheenColor = 0x100,
    SheenRoughness = 0x200,
    Iridescence = 0x400,
    IridescenceThickness = 0x800,
    Specular = 0x1000,
    SpecularColor = 0x2000,
    Environment = 0x4000,
    DiffuseTransmission = 0x8000,
    DiffuseTransmissionColor = 0x10000,
    GridDensity = 0x20000
};

struct texture_data_t
{
    //! texture-ID
    vierkant::TextureId texture_id = vierkant::TextureId::nil();

    //! sampler-ID
    vierkant::SamplerId sampler_id = vierkant::SamplerId::nil();

    //! optional texture-transform
    std::optional<glm::mat4> texture_transform;
};

struct material_t
{
    vierkant::MaterialId id;
    std::string name;

    glm::vec4 base_color = glm::vec4(1.f);
    glm::vec3 emission = glm::vec3(0.f);
    float emissive_strength = 1.f;

    float roughness = 1.f;
    float metalness = 0.f;
    float occlusion = 1.f;

    //! null-surface (skip surface interaction)
    bool null_surface = false;

    bool twosided = false;

    // transmission
    float ior = 1.5f;

    //! chromatic dispersion strength (glTF KHR_materials_dispersion)
    float dispersion = 0.f;

    glm::vec3 attenuation_color = glm::vec3(1.f);

    // volumes
    float transmission = 0.f;
    float attenuation_distance = std::numeric_limits<float>::infinity();

    // phase-function asymmetry parameter (forward- vs. back-scattering) [-1, 1]
    // (glTF KHR_materials_(volume_)scatter scatterAnisotropy)
    float phase_asymmetry_g = 0.f;

    // overall scattering strength [0, 1] (glTF KHR_materials_scatter scatterFactor)
    float scatter_factor = 0.f;

    // multi-scatter albedo / scattering tint (glTF multiscatterColorFactor)
    glm::vec3 scatter_color = glm::vec3(1.f);

    // diffuse (Lambertian) transmission strength (glTF KHR_materials_diffuse_transmission)
    float diffuse_transmission = 0.f;

    // tint for diffuse-transmitted light (glTF diffuseTransmissionColorFactor)
    glm::vec3 diffuse_transmission_color = glm::vec3(1.f);

    // idk rasterizer only thingy
    float thickness = 1.f;

    vierkant::BlendMode blend_mode = vierkant::BlendMode::Opaque;
    float alpha_cutoff = 0.5f;

    // specular
    float specular_factor = 1.f;
    glm::vec3 specular_color = glm::vec3(1.f);

    // clearcoat
    float clearcoat_factor = 0.f;
    float clearcoat_roughness_factor = 0.f;

    // sheen
    glm::vec3 sheen_color = glm::vec3(0.f);
    float sheen_roughness = 0.f;

    // iridescence
    float iridescence_factor = 0.f;
    float iridescence_ior = 1.3f;

    // iridescence thin-film layer given in nanometers (nm)
    glm::vec2 iridescence_thickness_range = {100.f, 400.f};

    // maps TextureType to TextureId/SamplerId and optional transform
    std::map<vierkant::TextureType, vierkant::texture_data_t> texture_data;

    bool operator==(const vierkant::material_t &other) const = default;
};

//! true if the material binds texture_id as its normal-map
bool binds_normal_map(const vierkant::material_t &material, const vierkant::TextureId &texture_id);

struct texture_sampler_t
{
    enum class Filter
    {
        NEAREST = 0,
        LINEAR,
        CUBIC
    };

    enum class AddressMode
    {
        REPEAT = 0,
        MIRRORED_REPEAT,
        CLAMP_TO_EDGE,
        CLAMP_TO_BORDER,
        MIRROR_CLAMP_TO_EDGE,
    };

    AddressMode address_mode_u = AddressMode::REPEAT;
    AddressMode address_mode_v = AddressMode::REPEAT;

    Filter min_filter = Filter::LINEAR;
    Filter mag_filter = Filter::LINEAR;
    glm::mat4 transform = glm::mat4(1);
};


//! contains uncompressed or BC7-compressed images
using texture_variant_t = std::variant<crocore::ImagePtr, vierkant::bcn::compress_result_t>;

struct material_data_t
{
    //! common materials for all submeshes
    std::unordered_map<vierkant::MaterialId, vierkant::material_t> materials;

    //! common textures for all materials
    std::unordered_map<vierkant::TextureId, vierkant::texture_variant_t> textures;

    //! texture-sample-states for all materials
    std::unordered_map<vierkant::SamplerId, vierkant::texture_sampler_t> texture_samplers;
};

}// namespace vierkant

// template specializations for hashing
namespace std
{
template<>
struct hash<vierkant::material_t>
{
    size_t operator()(vierkant::material_t const &m) const noexcept;
};

template<>
struct hash<vierkant::texture_key_t>
{
    size_t operator()(vierkant::texture_key_t const &key) const noexcept
    {
        size_t h = 0;
        vierkant::hash_combine(h, key.texture_id);
        vierkant::hash_combine(h, key.sampler_id);
        return h;
    }
};
}// namespace std