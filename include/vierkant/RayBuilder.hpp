//
// Created by crocdialer on 1/26/21.
//
#pragma once

#include "media.hpp"


#include <vierkant/Device.hpp>
#include <vierkant/Mesh.hpp>
#include <vierkant/PipelineCache.hpp>
#include <vierkant/Scene.hpp>
#include <vierkant/descriptor.hpp>
#include <vierkant/micromap_compute.hpp>
#include <vierkant/punctual_light.hpp>
#include <vierkant/transform.hpp>

namespace vierkant
{

/**
 * @brief   RayBuilder can be used to create bottom and toplevel acceleration-structures
 *          used by raytracing pipelines.
 *
 */
class RayBuilder
{
public:
    struct alignas(16) entry_t
    {
        // per entry
        glm::mat4 texture_matrix = glm::mat4(1);
        vierkant::transform_t transform;
        vierkant::transform_t inv_transform;
        vierkant::AABB aabb;
        uint32_t material_index = 0;

        int32_t vertex_offset = 0;
        uint32_t base_index = 0;

        // per mesh
        uint32_t buffer_index = 0;

        //! range in scene_acceleration_data_t::decal_indices, the decals that can touch this entry
        uint32_t decal_offset = 0;
        uint32_t decal_count = 0;
    };
    static_assert(sizeof(entry_t) == 192, "entry_t layout must match shader-side (ray_common.slang)");

    //! material-features a scene uses -> map to specialization-constant
    enum class MaterialFeature : uint32_t
    {
        DiffuseTransmission = 0x01,
        Sheen = 0x02,
        Iridescence = 0x04,
        Clearcoat = 0x08,
        Dispersion = 0x10,
        Transmission = 0x20,
        Media = 0x40,
        Decals = 0x80,
    };

    //! number of MaterialFeature bits
    static constexpr uint32_t num_material_features = 8;

    struct alignas(16) material_struct_t
    {
        glm::vec4 color = glm::vec4(1);

        glm::vec4 emission = glm::vec4(0, 0, 0, 1);

        float metalness = 0.f;

        float roughness = 1.f;

        float transmission = 0.f;

        uint32_t null_surface = false;

        uint32_t texture_type_flags = 0;

        uint32_t blend_mode = static_cast<uint32_t>(vierkant::BlendMode::Opaque);

        float alpha_cutoff = 0.5f;

        uint32_t two_sided = false;

        //! chromatic dispersion strength (glTF KHR_materials_dispersion; 0 = none)
        float dispersion = 0.f;

        float clearcoat = 0.f;

        float clearcoat_roughness = 0.f;

        // padding
        uint32_t unused_0 = 0;

        glm::vec3 sheen_color = glm::vec3(0.f);

        float sheen_roughness = 0.f;

        float iridescence_strength = 0.f;

        float iridescence_ior = 1.3f;

        // range of thin-film thickness in nanometers (nm)
        glm::vec2 iridescence_thickness_range = {100.f, 400.f};

        //! tint for diffuse-transmitted light (glTF diffuseTransmissionColorFactor)
        glm::vec3 diffuse_transmission_color = glm::vec3(1.f);

        //! diffuse (Lambertian) transmission strength (glTF KHR_materials_diffuse_transmission)
        float diffuse_transmission = 0.f;

        //! precomputed media-parameters. media.ior doubles as the surface-ior
        vierkant::media_t media = {.ior = 1.5f};

        uint32_t albedo_index = 0;

        uint32_t normalmap_index = 0;

        uint32_t emission_index = 0;

        uint32_t ao_rough_metal_index = 0;

        uint32_t transmission_index = 0;

        //! factor texture (glTF diffuseTransmissionTexture); only the alpha channel scales the factor
        uint32_t diffuse_transmission_index = 0;

        //! color texture (glTF diffuseTransmissionColorTexture); rgb tints the color
        uint32_t diffuse_transmission_color_index = 0;

        //! grid-density 3D-texture
        uint32_t grid_density_sampler_index = 0;
    };

    //! used for both bottom and toplevel acceleration-structures
    struct acceleration_asset_t
    {
        vierkant::AccelerationStructurePtr structure = nullptr;
        VkDeviceAddress device_address = 0;
        vierkant::BufferPtr buffer = nullptr;

        //! optional vertex-buffer override
        vierkant::BufferPtr vertex_buffer;
        VkDeviceSize vertex_buffer_offset;

        //! keep-alives, used during toplevel builds
        vierkant::BufferPtr instance_buffer = nullptr;
        vierkant::BufferPtr scratch_buffer = nullptr;
        vierkant::AccelerationStructurePtr update_structure = nullptr;

        //! true for the compacted copy of a structure
        bool compacted = false;
    };

    //! shared acceleration_asset_t
    using acceleration_asset_ptr = std::shared_ptr<acceleration_asset_t>;

    //! bottom-lvl structure over analytic light-bodies, one AABB per light.
    //! owned by a scene_acceleration_context_t, so it is not shared between frames in flight
    struct light_acceleration_asset_t
    {
        acceleration_asset_t bottom_lvl;
        vierkant::BufferPtr aabb_buffer, scratch_buffer;

        //! boxes the structure currently holds, compared to detect changes
        std::vector<VkAabbPositionsKHR> aabbs;
    };

    //! cull-mask for the light-instance. every other instance keeps 0xFF, geometry-only rays pass ~this
    static constexpr uint8_t light_instance_mask = 0x80;

    //! can be used to used to cache an array of shared (bottom-lvl) acceleration-structures per whatever
    using entity_asset_map_t = std::map<uint64_t, std::vector<RayBuilder::acceleration_asset_ptr>>;

    enum UpdateSemaphoreValue : uint64_t
    {
        INVALID = 0,
        MESH_COMPUTE,
        UPDATE_BOTTOM,
        UPDATE_TOP,
        MAX_VALUE,
    };

    //! opaque handle owning a scene_acceleration_context_t
    struct scene_acceleration_context_t;
    using scene_acceleration_context_ptr =
            std::unique_ptr<scene_acceleration_context_t, std::function<void(scene_acceleration_context_t *)>>;

    struct timings_t
    {
        double mesh_compute_ms = 0.0;
        double update_bottom_ms = 0.0;
        double update_top_ms = 0.0;
        double total_ms = 0.0;
    };

    //! return an array listing required device-extensions for raytracing-acceleration structures.
    static std::vector<const char *> required_extensions();

    RayBuilder() = default;

    explicit RayBuilder(const vierkant::DevicePtr &device, VkQueue queue, vierkant::VmaPoolPtr pool = nullptr,
                        vierkant::PipelineCachePtr pipeline_cache = nullptr);

    /**
     * @brief   create_scene_acceleration_context is a factory to create a
     *          context for building acceleration structures for a scene.
     *
     * @return  a populated scene_acceleration_context_t.
     */
    scene_acceleration_context_ptr create_scene_acceleration_context();

    //! struct grouping return values of 'build_scene_acceleration'-routine.
    struct scene_acceleration_data_t
    {
        acceleration_asset_t top_lvl;
        vierkant::semaphore_submit_info_t semaphore_info;

        //! buffer containing entry-information
        vierkant::BufferPtr entry_buffer = nullptr;

        //! buffer containing material-information
        vierkant::BufferPtr material_buffer = nullptr;

        //! MaterialFeature bits used by any material in 'material_buffer'
        uint32_t material_features = 0;

        //! array containing all textures for a scene
        std::vector<vierkant::ImagePtr> textures;

        //! vertex- and index-buffers for the entire scene
        std::vector<vierkant::BufferPtr> vertex_buffers;
        std::vector<vierkant::BufferPtr> index_buffers;
        std::vector<VkDeviceSize> vertex_buffer_offsets;
        std::vector<VkDeviceSize> index_buffer_offsets;

        //! buffer containing all vertex-buffer addresses
        vierkant::BufferPtr vertex_buffer_addresses = nullptr;

        //! buffer containing all index-buffer addresses
        vierkant::BufferPtr index_buffer_addresses = nullptr;

        //! the scene used to generate above data
        SceneConstPtr scene;

        //! maps draw internal entry-indices to their entity/sub_entry indices
        std::unordered_map<uint32_t, vierkant::id_entry_t> entry_idx_to_object_id;

        //! maps object-ids to an array of draw internal entry-indices
        std::unordered_map<uint32_t, std::vector<uint32_t>> object_id_to_entry_indices;

        //! per entry, the indices into 'decal_boxes' that overlap it. see entry_t::decal_offset
        std::vector<uint32_t> decal_indices;
    };

    //! struct grouping parameters for 'build_scene_acceleration'-routine.
    struct build_scene_acceleration_params_t
    {
        //! provided scene
        SceneConstPtr scene;

        //! enable mesh-compute for baking animated meshes per frame
        bool use_mesh_compute = true;

        //! optional CPU OMM cache; unseen meshes are looked up here and micromaps built on first encounter
        const vierkant::model::mesh_omm_cache_t *omm_cache = nullptr;

        //! enable compaction for bottom-lvl structures
        bool use_compaction = true;

        //! request to provide all vertex/index/material-buffers and textures.
        bool use_scene_assets = true;

        //! optionally provide a handle to a previous context, in order to re-use existing acceleration-assets.
        const scene_acceleration_context_t *previous_context = nullptr;

        //! optional analytic light-bodies, appended as one extra top-lvl instance.
        //! their bottom-lvl is built alongside the mesh structures, see build_light_acceleration()
        const std::vector<vierkant::light_t> *lights = nullptr;

        //! optional world-space decal-boxes, ordered top first. each entry lists the boxes it overlaps
        const std::vector<vierkant::AABB> *decal_boxes = nullptr;

        //! bitmask of vierkant::layer_t, only matching objects enter the acceleration-structures
        uint32_t layer_mask = LAYER_ALL;
    };

    /**
     * @brief   'build_scene_acceleration' can be used to create assets required for raytracing a scene.
     *
     * internally it will bake vertex-buffers for animated meshes if necessary, build bottom- and top-level structures,
     * and provide all index/vertex-buffers/textures/materials for all objects if requested.
     *
     * @param   context an opaque context handle.
     * @param   scene   a provided scene.
     */
    scene_acceleration_data_t build_scene_acceleration(const scene_acceleration_context_ptr &context,
                                                       const build_scene_acceleration_params_t &params);

    /**
     * @brief   'timings' can be used to query gpu-timings for a recent run.
     *
     * @param   context an opaque context handle, used for the run to query timings
     * @return  a struct ggrouping timing-values.
     */
    timings_t timings(const scene_acceleration_context_ptr &context);

private:
    enum SemaphoreValueBuild : uint64_t
    {
        BUILD = 1,
        COMPACTED,
    };

    /**
     * @brief   'build_light_acceleration' keeps @p asset's bottom-lvl in sync with @p lights and records
     *          its build into @p cmd when the boxes moved.
     *
     * lights without a body get an inactive AABB, so a primitive-index equals its index in @p lights. the
     * structure and its buffers survive a rebuild and are only recreated when the light-count changes, so
     * a moving light costs an upload and a build rather than a round of allocations.
     *
     * @param   asset   the context's light-asset, created on first use
     * @param   lights  the lights to enclose
     * @param   cmd     command-buffer to record the build into. must be in recording state
     */
    void build_light_acceleration(light_acceleration_asset_t &asset, const std::vector<vierkant::light_t> &lights,
                                  VkCommandBuffer cmd);

    struct build_result_t
    {
        std::vector<acceleration_asset_ptr> acceleration_assets;
        std::vector<acceleration_asset_ptr> update_assets;
        std::vector<acceleration_asset_ptr> compacted_assets;
        vierkant::Semaphore semaphore;
        vierkant::QueryPoolPtr query_pool;

        bool compact = true;

        //! bottom-lvl-build
        vierkant::CommandBuffer build_command;

        //! copy/compaction
        vierkant::CommandBuffer compact_command;
    };

    struct create_mesh_structures_params_t
    {
        vierkant::MeshConstPtr mesh = nullptr;
        vierkant::semaphore_submit_info_t semaphore_info = {};

        //! optional override for vertex-buffer
        vierkant::BufferPtr vertex_buffer = nullptr;
        size_t vertex_buffer_offset = 0;

        //! optionally provide a reference to a (sparse) array of micromap-assets
        std::vector<std::optional<vierkant::micromap_asset_t>> micromap_assets;

        bool compaction = true;
        std::vector<acceleration_asset_ptr> update_assets = {};

        //! false for meshes reached through a material-override, whose shared bottom-lvl stays non-opaque
        bool allow_opaque = true;
    };

    /**
     * @brief   create_mesh_structures can be used to create new bottom-level acceleration structures
     *          for each mesh-entry.
     *
     * @param   mesh        a provided vierkant::MeshConstPtr
     * @param   transform   a provided transformation-matrix
     */
    [[nodiscard]] build_result_t create_mesh_structures(const SceneConstPtr &scene,
                                                        const create_mesh_structures_params_t &params) const;

    void compact(build_result_t &build_result) const;

    /**
     * @brief   create_toplevel will create a bundle containing a toplevel acceleration structure and all scene-assets.
     *          assuming required bottom-levels are already contained in the provided context.
     *
     * @param   context a provided scene_acceleration_context_ptr.
     * @param   params  provided params.
     * @param   last    optionally provide an existing acceleration-structure to update.
     * @return  a populated scene_acceleration_data_t bundle.
     */
    [[nodiscard]] scene_acceleration_data_t create_toplevel(const scene_acceleration_context_ptr &context,
                                                            const build_scene_acceleration_params_t &params,
                                                            const vierkant::AccelerationStructurePtr &last) const;

    [[nodiscard]] acceleration_asset_t
    create_acceleration_asset(VkAccelerationStructureCreateInfoKHR create_info) const;

    vierkant::DevicePtr m_device;

    VkQueue m_queue = VK_NULL_HANDLE;

    vierkant::VmaPoolPtr m_memory_pool = nullptr;

    //! shared by the mesh-compute of all scene-contexts
    vierkant::PipelineCachePtr m_pipeline_cache;

    vierkant::CommandPoolPtr m_command_pool;

    vierkant::ImagePtr m_placeholder_solid_white;

    vierkant::BufferPtr m_placeholder_buffer;
};

}// namespace vierkant
