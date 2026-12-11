//
// Created by crocdialer on 3/20/21.
//
#pragma once

#include <deque>
#include <optional>
#include <vierkant/Bloom.hpp>
#include <vierkant/Compute.hpp>
#include <vierkant/DrawContext.hpp>
#include <vierkant/PipelineCache.hpp>
#include <vierkant/RayBuilder.hpp>
#include <vierkant/RayTracer.hpp>
#include <vierkant/SceneRenderer.hpp>
#include <vierkant/Semaphore.hpp>
#include <vierkant/culling.hpp>
#include <vierkant/media.hpp>
#include <vierkant/mesh_compute.hpp>

namespace vierkant
{

//! definition for sunlight
struct sunlight_params_t
{
    glm::vec3 color = glm::vec3(0.f);
    float intensity = 0.f;

    //! elevation- and azimuth-angles in radians
    glm::vec2 spherical_coords = {glm::radians(30.f), glm::radians(20.f)};

    // solid angle in radians
    float angular_size = 0.f;
};

DEFINE_CLASS_PTR(PBRPathTracer)

/**
 * @brief   PBRPathTracer is a GPU path-tracer for PBR-scenes.
 *          output is scene-linear radiance in an HDR-format, without exposure or tone-mapping.
 *          use a vierkant::DisplayOutput to turn it into display-values.
 */
class PBRPathTracer : public vierkant::SceneRenderer
{
public:
    //! group settings
    struct settings_t
    {
        //! path-tracing resolution
        glm::uvec2 resolution = {1280, 720};

        //! optional maximum number of batches to trace, default: 0 -> no limit
        uint32_t max_num_batches = 0;

        //! maximum tolerable smear of accumulated content, as a fraction of image-height.
        //! when > 0, camera-motion shrinks the accumulation-window instead of resetting it,
        //! which keeps the smear roughly constant, independent of camera-speed.
        //! requires 'max_num_batches' > 0. default: 0 -> off
        float max_accumulation_drift = 0.f;

        //! spp - samples per pixel
        uint32_t num_samples = 1;

        //! spp - samples per pixel
        uint32_t max_trace_depth = 6;

        //! optionally clamp indirect path-throughput
        float max_path_beta = 0.f;

        //! russian-roulette beta-threshold slope per bounce, 0: off
        float rr_threshold = 0.05f;

        //! NEE probability = beta / (nee_beta_scale * depth), clamped. 0: off
        float nee_beta_scale = 1.f;

        //! flag indicating if path-tracing should be suspended after processing 'max_num_batches'
        bool suspend_trace_when_done = true;

        //! disable colors from textures, material, positions
        bool disable_material = false;

        //! debug: force a single direct-light estimator (0: MIS, 1: NEE-only, 2: BSDF-only)
        uint32_t mis_mode = 0;

        //! fraction of uniform picking blended into the power-weighted light-selection [0, 1].
        //! keeps lights that are dim at the focus-point but bright next to nearby surfaces from being
        //! starved of samples. 1 is plain uniform picking
        float light_selection_uniform_mix = 0.5f;

        //! debug: keep every material-feature compiled in, whatever the scene uses
        bool force_all_material_features = false;

        //! draw the skybox, if any
        bool draw_skybox = true;

        //! flag indicating if compaction shall be used for created acceleration-structures
        bool compaction = true;

        //! flag indicating if a denoising pass shall be performed
        bool denoising = false;

        //! bloom
        bool bloom = true;

        //! enable depth of field
        bool depth_of_field = false;

        //! suppress accumulator resets (e.g. caused by scene/camera changes)
        bool suppress_reset = false;

        //! debug: track per-pixel luminance-variance, provided as mask in image_bundle_t::variance
        bool debug_variance = false;

        //! optionally define sunlight
        std::optional<sunlight_params_t> sunlight_params;

        //! optional global medium the camera is submerged in (fog/underwater/haze).
        //! when set, seeds the path-tracer's media-stack so rays start inside this medium.
        std::optional<medium_params_t> camera_medium;

        //! max number stored timing-values
        uint32_t timing_history_size = 300;

        //! optional, non-owning scene-level CPU opacity-micromap (OMM) cache, forwarded to the RayBuilder
        const vierkant::model::mesh_omm_cache_t *omm_cache = nullptr;
    };

    struct timings_t
    {
        RayBuilder::timings_t raybuilder_timings;

        double raytrace_ms = 0.0;
        double denoise_ms = 0.0;
        double bloom_ms = 0.0;
        double tonemap_ms = 0.0;

        //! cpu-time spent in render_scene(), excluding the wait for the previous frame
        double cpu_ms = 0.0;

        //! sum of the gpu-stages above. not frame-time: cpu_ms overlaps it
        double total_ms = 0.0;
    };

    struct statistics_t
    {
        std::chrono::steady_clock::time_point timestamp;
        timings_t timings;
    };

    //! image_bundle_t groups internal working-images
    struct image_bundle_t
    {
        //! accumulated (and optionally denoised) radiance, before bloom
        vierkant::ImagePtr radiance;
        vierkant::ImagePtr depth;
        vierkant::ImagePtr object_ids;

        //! relative luminance-variance as [0, 1] mask (log-scale, 1e-3 .. 1e2), only with settings_t::debug_variance
        vierkant::ImagePtr variance, variance_swizzle;
    };

    struct create_info_t
    {
        uint32_t num_frames_in_flight = 1;

        vierkant::PipelineCachePtr pipeline_cache = nullptr;

        VkQueue queue = VK_NULL_HANDLE;

        //! optional seed for deterministic pseudo-random-numbers
        uint32_t seed = 0;

        // settings
        settings_t settings = {};
    };

    static PBRPathTracerPtr create(const vierkant::DevicePtr &device, const create_info_t &create_info);

    PBRPathTracer(const PBRPathTracer &) = delete;

    PBRPathTracer(PBRPathTracer &&) = delete;

    PBRPathTracer &operator=(PBRPathTracer other) = delete;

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

    /**
     * @return the accumulator's current batch-index
     */
    size_t current_batch() const;

    /**
     * @brief   reset the accumulator
     */
    void reset_accumulator();

    /**
     * @return a queue of structs containing drawcall- and timing-results for past frames
     */
    const std::deque<statistics_t> &statistics() const { return m_statistics; }

    /**
     * @return internal working-images of the most recently rendered frame
     */
    const image_bundle_t &image_bundle() const;

    //! access to global settings
    settings_t settings;

private:
    enum SemaphoreValue : uint64_t
    {
        INVALID = 0,
        UPDATE_TOP,
        RAYTRACING,
        DENOISER,
        BLOOM,
        TONEMAP,
        MAX_VALUE
    };

    struct frame_context_t
    {
        settings_t settings;

        //! timeline semaphore to sync raytracing and draw-operations
        vierkant::Semaphore semaphore;

        uint64_t semaphore_value = 0;

        SemaphoreValue semaphore_value_done = SemaphoreValue::INVALID;

        //! re-usable command-buffers for all stages
        vierkant::CommandBuffer cmd_pre_render, cmd_trace, cmd_denoise, cmd_post_fx, cmd_copy_object_id;

        //! context for providing bottom-lvl acceleration structures
        RayBuilder::scene_acceleration_context_ptr scene_acceleration_context;

        //! top-lvl structure
        vierkant::RayBuilder::scene_acceleration_data_t scene_ray_acceleration;

        vierkant::RayTracer::tracable_t tracable = {};

        //! lights gathered for this frame, plus all textures the trace binds
        std::vector<vierkant::light_t> lights;
        std::vector<vierkant::ImagePtr> trace_textures;

        //! object each light came from, parallel to 'lights'. a default entry has no object (the sun)
        std::vector<vierkant::id_entry_t> light_object_ids;

        //! number of leading Directional entries in 'lights'
        uint32_t num_directional_lights = 0;

        //! decals for this frame, texture-indices resolved against 'trace_textures'
        std::vector<vierkant::decal_t> decals;

        struct denoise_ping_pong_t
        {
            vierkant::Compute::computable_t computable = {};
            vierkant::ImagePtr image;
        };
        std::array<denoise_ping_pong_t, 2> denoise_ping_pong;

        vierkant::ImagePtr out_image, out_depth;

        vierkant::BufferPtr trace_data_ubo, composition_ubo, lights_buffer, light_alias_buffer;
        vierkant::BufferPtr decals_buffer, decal_indices_buffer;

        //! variance-buffer used by this frame, kept alive until the frame is done
        vierkant::BufferPtr variance;

        //! variance-mask pass, only while 'debug_variance' is set
        vierkant::Compute::computable_t variance_computable = {};

        image_bundle_t internal_images;

        BloomUPtr bloom;

        //! ping-pong post-fx framebuffers
        std::array<vierkant::Framebuffer, 2> post_fx_ping_pongs;
        vierkant::Rasterizer post_fx_renderer;

        // gpu timings/statistics
        vierkant::QueryPoolPtr query_pool;
        statistics_t statistics = {};

        //! cpu-time of this context's last render_scene(), read out with its gpu-timestamps one frame later
        double cpu_ms = 0.0;
    };

    struct alignas(16) trace_params_t
    {
        //! current time since start in seconds
        float time = 0.f;

        //! sample-batch index
        uint32_t batch_index = 0;

        //! spp - samples per pixel
        uint32_t num_samples = 1;

        //! spp - samples per pixel
        uint32_t max_trace_depth = 6;

        //! override albedo colors
        uint32_t disable_material = 0;

        //! enable skybox/background rendering
        uint32_t draw_skybox = true;

        //! multiplier for radiance from environment
        float environment = 1.f;

        //! a provided random seed
        uint32_t random_seed = 0;

        //! optionally clamp indirect path-throughput
        float max_path_beta = 0.f;

        //! number of seeded entries in 'camera_media', outermost first. >0 also disables back-face culling
        uint32_t camera_media_count = 0;

        //! debug: force a single direct-light estimator (0: MIS, 1: NEE-only, 2: BSDF-only)
        uint32_t mis_mode = 0;

        //! maximum tolerable smear, as a fraction of image-height. 0 -> no per-pixel drift-limit
        float max_accumulation_drift = 0.f;

        //! number of direct lights
        uint32_t num_lights = 0;

        //! number of Directional lights, stored first in the light-array
        uint32_t num_directional_lights = 0;

        //! russian-roulette beta-threshold slope per bounce, 0: off
        float rr_threshold = 0.05f;

        //! NEE probability = beta / (nee_beta_scale * depth), clamped. 0: off
        float nee_beta_scale = 1.f;
    };

    struct denoise_params_t
    {
        glm::uvec2 size;
        VkBool32 denoise;
        uint32_t step = 1;
        uint32_t pass_index = 0;
    };

    struct alignas(16) camera_params_t
    {
        glm::mat4 projection_view{};
        glm::mat4 projection_inverse{};
        glm::mat4 view_inverse{};

        //! projection-view of the most recently traced frame, used to measure reprojection-drift
        glm::mat4 prev_projection_view{};
        float fov = glm::quarter_pi<float>();
        float aperture = 0.f;
        float focal_distance = 1.f;
        VkBool32 ortho = false;
    };

    struct trace_data_t
    {
        trace_params_t trace_params;
        camera_params_t camera_params;
        //! media the camera is submerged in, outermost first. seeds the path's media-stack
        media_t camera_media[MAX_MEDIA_STACK_SIZE];

        VkDeviceAddress vertex_buffers{};
        VkDeviceAddress index_buffers{};
        VkDeviceAddress entries{};
        VkDeviceAddress materials{};
        VkDeviceAddress lights{};
        VkDeviceAddress light_alias_table{};
        VkDeviceAddress out_pixels{};
        VkDeviceAddress out_variance{};
        VkDeviceAddress decals{};
        VkDeviceAddress decal_indices{};
    };

    //! offset of the last member, pinned so an insertion above cannot silently shift the layout
    //! away from ray::trace_data_t in ray_common.slang (checked against spirv-dis)
    static_assert(offsetof(trace_data_t, out_pixels) == 576,
                  "trace_data_t layout must match shader-side (ray_common.slang)");
    static_assert(offsetof(trace_data_t, out_variance) == 584,
                  "trace_data_t layout must match shader-side (ray_common.slang)");
    static_assert(offsetof(trace_data_t, decal_indices) == 600,
                  "trace_data_t layout must match shader-side (ray_common.slang)");

    struct alignas(16) composition_ubo_t
    {
        float time_delta = 1.f / 60.f;
        float shutter_time = 1.f / 60.f;
        float motionblur_gain = 1.f;
    };

    PBRPathTracer(const vierkant::DevicePtr &device, const create_info_t &create_info);

    void pre_render(frame_context_t &frame_context);

    void update_acceleration_structures(frame_context_t &frame_context, const SceneConstPtr &scene,
                                        uint32_t layer_mask);

    void update_trace_descriptors(frame_context_t &frame_context, const vierkant::SceneConstPtr &scene,
                                  const Object3DPtr &cam, uint32_t layer_mask);

    void path_trace_pass(frame_context_t &frame_context, const vierkant::SceneConstPtr &scene, const Object3DPtr &cam,
                         uint32_t layer_mask);

    void denoise_pass(frame_context_t &frame_context);

    void post_fx_pass(frame_context_t &frame_context);

    void resize_storage(frame_context_t &frame_context, const glm::uvec2 &resolution);

    //! device
    vierkant::DevicePtr m_device;

    VkQueue m_queue = VK_NULL_HANDLE;

    vierkant::CommandPoolPtr m_command_pool;
    vierkant::DescriptorPoolPtr m_descriptor_pool;

    vierkant::PipelineCachePtr m_pipeline_cache;

    //! build acceleration structures
    vierkant::RayBuilder m_ray_builder;

    size_t m_batch_index = 0;

    //! frame-context of the most recent render_scene()
    uint32_t m_last_frame_index = 0;

    //! MaterialFeature mask the pipeline is specialized with
    uint32_t m_material_features = 0;

    //! projection-view of the most recently traced frame. unset means: no drift measurable (yet)
    std::optional<glm::mat4> m_prev_projection_view;

    //! path-tracing storage buffers and images
    struct
    {
        vierkant::BufferPtr pixel_buffer;
        vierkant::BufferPtr depth;
        vierkant::ImagePtr object_ids;

        //! per-pixel luminance-variance, only while 'debug_variance' is set
        vierkant::BufferPtr variance;
    } m_storage;

    //! owns raytracing pipelines and shader-bindingtables
    vierkant::RayTracer m_ray_tracer;

    //! owns compute pipelines
    vierkant::Compute m_compute;

    //! information for a raytracing pipeline
    raytracing_shader_map_t m_shader_stages = {}, m_shader_stages_env = {};

    std::vector<raytracing_hit_group_t> m_hit_groups = {};

    std::vector<frame_context_t> m_frame_contexts;

    vierkant::DrawContext m_draw_context;

    vierkant::ImagePtr m_environment, m_empty_img;

    vierkant::drawable_t m_drawable_tonemap;

    std::chrono::steady_clock::time_point m_start_time = std::chrono::steady_clock::now();

    std::default_random_engine m_random_engine;

    std::deque<statistics_t> m_statistics;
};

}// namespace vierkant
