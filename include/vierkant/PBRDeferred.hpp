//
// Created by crocdialer on 6/19/20.
//
#pragma once


#include <vierkant/Bloom.hpp>
#include <vierkant/Compute.hpp>
#include <vierkant/DrawContext.hpp>
#include <vierkant/GBuffer.hpp>
#include <vierkant/PipelineCache.hpp>
#include <vierkant/RayBuilder.hpp>
#include <vierkant/SceneRenderer.hpp>
#include <vierkant/ambient_occlusion.hpp>
#include <vierkant/culling.hpp>
#include <vierkant/gpu_culling.hpp>
#include <vierkant/mesh_compute.hpp>

namespace vierkant
{

DEFINE_CLASS_PTR(PBRDeferred)

/**
 * @brief   PBRDeferred is a deferred rasterizer for PBR-scenes.
 *          output is scene-linear radiance in an HDR-format, without exposure or tone-mapping.
 *          use a vierkant::DisplayOutput to turn it into display-values.
 */
class PBRDeferred : public vierkant::SceneRenderer
{
public:
    //! group settings
    struct settings_t
    {
        //! internal resolution
        glm::uvec2 resolution = {1920, 1080};

        //! output resolution
        glm::uvec2 output_resolution = {1920, 1080};

        //! disable colors from textures, material, positions
        bool disable_material = false;

        //! optional flags to visualize object/meshlet/lod indices
        uint32_t debug_draw_flags = 0;

        //! frustum-culling
        bool frustum_culling = true;

        //! occlusion-culling
        bool occlusion_culling = true;

        //! enable dynamic level-of-detail (lod) selection
        bool enable_lod = true;

        //! use tesselation
        bool tesselation = false;

        //! use wireframe rendering
        bool wireframe = false;

        //! draw the skybox, if any
        bool draw_skybox = true;

        //! apply anti-aliasing using FXAA
        bool use_fxaa = false;

        //! apply anti-aliasing using TAA
        bool use_taa = true;

        //! use ambient occlusion
        bool ambient_occlusion = false;

        //! factor multiplied with environment-light
        float max_ao_distance = .1f;

        //! use bloom
        bool bloom = true;

        //! use motionblur
        bool motionblur = true;

        //! motionblur gain
        float motionblur_gain = 1.f;

        //! indirect drawing (required for gpu-driven 'object' frustum/occlusion culling)
        bool indirect_draw = true;

        //! meshlet-based drawing (required for gpu-driven 'cluster' frustum/occlusion culling)
        bool use_meshlet_pipeline = true;

        //! enable depth of field
        bool depth_of_field = false;

        //! enable depth of field focus-visualization
        bool use_dof_focus_overlay = false;

        //! enable ray-query support
        bool use_ray_queries = true;

        //! max number stored timing-values
        uint32_t timing_history_size = 300;
    };

    struct timings_t
    {
        double mesh_compute_ms = 0.0;
        double g_buffer_pre_ms = 0.0;
        double depth_pyramid_ms = 0.0;
        double culling_ms = 0.0;
        double g_buffer_post_ms = 0.0;
        double lighting_ms = 0.0;
        double ambient_occlusion_ms = 0.0;
        double taa_ms = 0.0;
        double fxaa_ms = 0.0;
        double bloom_ms = 0.0;
        double tonemap_ms = 0.0;
        double depth_of_field_ms = 0.0;
        double total_ms = 0.0;
    };

    //! statistics_t groups timings and draw-call statistics
    struct statistics_t
    {
        std::chrono::steady_clock::time_point timestamp;
        timings_t timings;
        vierkant::draw_cull_result_t draw_cull_result;
    };

    //! image_bundle_t groups internal working-images
    struct image_bundle_t
    {
        //! g-buffer
        vierkant::ImagePtr albedo;
        vierkant::ImagePtr normals;
        vierkant::ImagePtr emission;
        vierkant::ImagePtr ao_rough_metal;
        vierkant::ImagePtr motion;
        vierkant::ImagePtr object_ids;
        vierkant::ImagePtr depth;

        //! lighting / occlusion
        vierkant::ImagePtr lighting;
        vierkant::ImagePtr occlusion;
        vierkant::ImagePtr environment_diffuse;
        vierkant::ImagePtr environment_specular;
        vierkant::ImagePtr bsdf_lut;
    };

    struct create_info_t
    {
        uint32_t num_frames_in_flight = 1;
        VkSampleCountFlagBits sample_count = VK_SAMPLE_COUNT_1_BIT;
        VkFormat hdr_format = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
        vierkant::PipelineCachePtr pipeline_cache = nullptr;
        vierkant::DescriptorPoolPtr descriptor_pool = nullptr;
        VkQueue queue = VK_NULL_HANDLE;

        // base settings for a SceneRenderer
        settings_t settings = {};

        // convolved base_color irradiance cube
        vierkant::ImagePtr conv_lambert;

        // convolved specular irradiance cube mipmaps
        vierkant::ImagePtr conv_ggx;

        vierkant::ImagePtr brdf_lut;

        std::string logger_name;
    };

    static PBRDeferredPtr create(const vierkant::DevicePtr &device, const create_info_t &create_info);

    PBRDeferred(const PBRDeferred &) = delete;

    PBRDeferred(PBRDeferred &&) = delete;

    ~PBRDeferred() override;

    PBRDeferred &operator=(PBRDeferred other) = delete;

    /**
     * @brief   Render a scene with a provided camera.
     *
     * @param   renderer    a provided vierkant::Renderer.
     * @param   scene       the scene to render.
     * @param   cam         the camera to use.
     * @param   layer_mask  bitmask of vierkant::layer_t, only matching objects are rendered.
     * @return  a render_result_t object.
     */
    render_result_t render_scene(vierkant::Rasterizer &renderer, const vierkant::SceneConstPtr &scene,
                                 const Object3DPtr &cam, uint32_t layer_mask) override;

    std::vector<uint16_t> pick(const glm::vec2 &normalized_coord, const glm::vec2 &normalized_size) override;

    void set_environment(const vierkant::ImagePtr &lambert, const vierkant::ImagePtr &ggx);

    /**
     * @return a queue of structs containing drawcall- and timing-results for past frames
     */
    const std::deque<statistics_t> &statistics() const { return m_statistics; }

    const image_bundle_t &image_bundle() const;

    //! settings struct
    settings_t settings;

private:
    enum SemaphoreValue : uint64_t
    {
        INVALID = 0,
        MESH_COMPUTE,
        PRE_RENDER,
        G_BUFFER_LAST_VISIBLE,
        DEPTH_PYRAMID,
        CULLING,
        G_BUFFER_ALL,
        AMBIENT_OCCLUSION,
        LIGHTING,
        TAA,
        BLOOM,
        TONEMAP,
        FXAA,
        DEFOCUS_BLUR,
        MAX_VALUE
    };

    struct alignas(16) depth_of_field_params_t
    {
        float focal_distance;
        float focal_length;
        float aperture;
        float sensor_width;
        float near;
        float far;
        VkBool32 debug = false;
    };

    struct frame_context_t
    {
        std::chrono::steady_clock::time_point timestamp;

        //! contains the culled scene-drawables
        vierkant::cull_result_t cull_result;
        settings_t settings;

        //! recycling section
        std::unordered_map<uint32_t, uint32_t> dirty_drawable_indices;
        size_t scene_hash = 0;
        bool recycle_commands = false;

        //! lightsources changed, refresh cull_result.lights without a re-cull
        bool lights_dirty = false;

        uint64_t current_semaphore_value = 0;
        SemaphoreValue semaphore_value_done = SemaphoreValue::INVALID;
        Rasterizer::indirect_draw_bundle_t indirect_draw_params_main = {}, indirect_draw_params_post = {};
        Rasterizer::camera_t camera_params;

        vierkant::Semaphore timeline;
        vierkant::Framebuffer g_buffer_main, g_buffer_post;

        vierkant::ImagePtr depth_map, depth_pyramid;
        vierkant::CommandBuffer cmd_clear, cmd_lighting, cmd_post_fx, cmd_copy_object_id;

        vierkant::gpu_cull_context_ptr gpu_cull_context;

        //! context for providing bottom-lvl acceleration structures
        RayBuilder::scene_acceleration_context_ptr scene_acceleration_context;

        //! top-lvl structure
        vierkant::RayBuilder::scene_acceleration_data_t scene_ray_acceleration;

        vierkant::Framebuffer lighting_buffer, taa_buffer;

        // host-visible
        vierkant::BufferPtr staging_main, staging_post_fx;

        vierkant::mesh_compute_context_handle mesh_compute_context;
        vierkant::mesh_compute_result_t mesh_compute_result;
        vierkant::BufferPtr taa_camera_ubo;

        // lighting
        vierkant::BufferPtr lighting_param_ubo;
        vierkant::BufferPtr lights_ubo;

        // decals, applied to the g-buffer before lighting
        vierkant::BufferPtr decal_param_ubo, decals_buffer, decal_indices_buffer, decal_ranges_buffer;

        // ambient occlusion
        vierkant::ambient_occlusion_context_ptr ambient_occlusion_context;

        // bloom/motionblur composition
        vierkant::BufferPtr composition_ubo;

        // gpu timings/statistics
        vierkant::QueryPoolPtr query_pool;
        std::map<SemaphoreValue, double_millisecond_t> timings_map;
        statistics_t stats;

        // group used images for this frame
        image_bundle_t internal_images;

        //! ping-pong post-fx framebuffers
        std::array<vierkant::Framebuffer, 2> post_fx_ping_pongs;

        BloomUPtr bloom;
    };

    struct alignas(16) environment_lighting_ubo_t
    {
        glm::mat4 camera_transform = glm::mat4(1);
        glm::mat4 inverse_projection = glm::mat4(1);
        uint32_t num_mip_levels = 0;
        float environment_factor = 1.f;
        uint32_t num_lights = 0;
    };

    struct alignas(16) decal_params_t
    {
        glm::mat4 camera_transform = glm::mat4(1);
        glm::mat4 inverse_projection = glm::mat4(1);
        VkDeviceAddress decals = 0;
        VkDeviceAddress decal_indices = 0;
        VkDeviceAddress drawable_ranges = 0;
        uint32_t num_drawables = 0;
        uint32_t random_seed = 0;
    };

    struct alignas(16) composition_ubo_t
    {
        float time_delta = 1.f / 60.f;
        float shutter_time = 1.f / 60.f;
        float motionblur_gain = 1.f;
    };

    static const char *to_string(SemaphoreValue v);

    explicit PBRDeferred(const vierkant::DevicePtr &device, const create_info_t &create_info);

    void update_timing(frame_context_t &frame_context);

    void update_recycling(const SceneConstPtr &scene, const Object3DPtr &cam, frame_context_t &frame_context,
                          uint32_t layer_mask);

    void update_animation_transforms(frame_context_t &frame_context);

    void resize_storage(frame_context_t &frame_context, const glm::uvec2 &resolution, const glm::uvec2 &out_resolution);

    vierkant::Framebuffer &geometry_pass(vierkant::cull_result_t &cull_result);

    void decal_pass(frame_context_t &frame_context, const vierkant::cull_result_t &cull_result);

    vierkant::Framebuffer &lighting_pass(const vierkant::cull_result_t &cull_result);

    vierkant::ImagePtr post_fx_pass(const Object3DPtr &cam, const vierkant::ImagePtr &color,
                                    const vierkant::ImagePtr &depth);

    void resize_indirect_draw_buffers(uint32_t num_draws, Rasterizer::indirect_draw_bundle_t &params);

    vierkant::DevicePtr m_device;

    VkQueue m_queue = VK_NULL_HANDLE;

    VkFormat m_hdr_format = VK_FORMAT_B10G11R11_UFLOAT_PACK32;

    vierkant::CommandPoolPtr m_command_pool;

    vierkant::DescriptorPoolPtr m_descriptor_pool;

    vierkant::PipelineCachePtr m_pipeline_cache;

    g_buffer_stage_map_t m_g_buffer_shader_stages;

    std::vector<glm::vec2> m_sample_offsets;

    size_t m_sample_index = 0;

    std::vector<frame_context_t> m_frame_contexts;

    vierkant::DrawContext m_draw_context;

    vierkant::Rasterizer m_g_renderer_main, m_g_renderer_post;

    vierkant::Rasterizer m_renderer_lighting, m_renderer_post_fx;

    // 2d brdf lookup-table
    vierkant::ImagePtr m_brdf_lut;

    // convolved base_color irradiance cube
    vierkant::ImagePtr m_conv_lambert;

    // convolved specular irradiance cube mipmaps
    vierkant::ImagePtr m_conv_ggx;

    // helper, empty b/w images
    vierkant::ImagePtr m_util_img_black, m_util_img_white;

    vierkant::drawable_t m_drawable_lighting_env, m_drawable_fxaa, m_drawable_dof, m_drawable_bloom, m_drawable_taa;

    // compute-pass applying decals to the g-buffer
    vierkant::Compute m_decal_compute;
    vierkant::Compute::computable_t m_decal_computable;
    glm::uvec3 m_decal_local_size{};
    uint32_t m_decal_seed = 0;

    // cache matrices and bones from previous frame
    matrix_cache_t m_entry_matrix_cache;

    // a logger
    std::shared_ptr<spdlog::logger> m_logger;

    std::deque<statistics_t> m_statistics;

    vierkant::RayBuilder m_ray_builder;
};

extern bool operator==(const PBRDeferred::settings_t &lhs, const PBRDeferred::settings_t &rhs);

inline bool operator!=(const PBRDeferred::settings_t &lhs, const PBRDeferred::settings_t &rhs) { return !(lhs == rhs); }

}// namespace vierkant
