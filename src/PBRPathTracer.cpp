#include "vierkant/PBRPathTracer.hpp"

#include <ranges>
#include <vierkant/Visitor.hpp>
#include <vierkant/gpu_timestamp_util.hpp>
#include <vierkant/punctual_light.hpp>
#include <vierkant/shaders_slang.hpp>

namespace vierkant
{

//! mirrors ray::LIGHT_ENTITY_INDEX_TOP in shaders/slang/ray/ray_common.slang: light-bodies count down from
//! here, scene-entries count up from zero, so only the lights that exist take space away from geometry
static constexpr uint32_t LIGHT_ENTITY_INDEX_TOP = 0xFFFE;

//! marks a light that came from no object, such as the sun
static constexpr uint32_t NO_OBJECT_ID = std::numeric_limits<uint32_t>::max();

using duration_t = std::chrono::duration<float>;

struct alignas(16) pixel_buffer_t
{
    glm::vec3 radiance;
    float coverage;
    float depth;

    // normal in octahedral encoding
    uint32_t normal;

    uint32_t object_id;
    uint32_t albedo = 0;
};

constexpr std::array<uint32_t, 5> atrous_steps = {1, 2, 4, 8, 16};

static glm::mat4 projection_view(const vierkant::Object3DPtr &cam)
{ return camera::projection_matrix(cam.get()) * mat4_cast(camera::view_transform(cam.get())); }

PBRPathTracerPtr PBRPathTracer::create(const DevicePtr &device, const PBRPathTracer::create_info_t &create_info)
{ return vierkant::PBRPathTracerPtr(new PBRPathTracer(device, create_info)); }

PBRPathTracer::PBRPathTracer(const DevicePtr &device, const PBRPathTracer::create_info_t &create_info)
    : m_device(device), m_pipeline_cache(create_info.pipeline_cache), m_random_engine(create_info.seed)
{
    settings = create_info.settings;

    // set queue, fallback to first graphics-queue
    m_queue = create_info.queue ? create_info.queue : device->queue();

    m_command_pool = vierkant::create_command_pool(device, vierkant::Device::Queue::GRAPHICS,
                                                   VK_COMMAND_POOL_CREATE_TRANSIENT_BIT |
                                                           VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT);

    // create a DescriptorPool
    vierkant::descriptor_count_t descriptor_counts = {{VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 32},
                                                      {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2048},
                                                      {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 256},
                                                      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 256},
                                                      {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 256}};
    m_descriptor_pool = vierkant::create_descriptor_pool(m_device, descriptor_counts, 128);

    // memorypool
    VmaPoolCreateInfo pool_create_info = {};
    pool_create_info.minAllocationAlignment = 256;

    auto pool = vierkant::Buffer::create_pool(m_device, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VMA_MEMORY_USAGE_GPU_ONLY,
                                              pool_create_info);

    // create our raytracing-thingies
    vierkant::RayTracer::create_info_t ray_tracer_create_info = {};
    ray_tracer_create_info.num_frames_in_flight = create_info.num_frames_in_flight;
    ray_tracer_create_info.descriptor_pool = m_descriptor_pool;
    ray_tracer_create_info.pipeline_cache = create_info.pipeline_cache;
    m_ray_tracer = vierkant::RayTracer(device, ray_tracer_create_info);
    m_ray_builder = vierkant::RayBuilder(device, m_queue, pool, create_info.pipeline_cache);

    // denoise compute
    vierkant::Compute::create_info_t compute_info = {};
    // 5 atrous passes per frame × num_frames_in_flight slots prevents descriptor-set cache
    // collisions when dispatch() is called multiple times within the same command buffer.
    compute_info.num_frames_in_flight = 5 * create_info.num_frames_in_flight;
    compute_info.descriptor_pool = m_descriptor_pool;
    compute_info.pipeline_cache = create_info.pipeline_cache;
    m_compute = vierkant::Compute(device, compute_info);

    VkExtent3D size = {create_info.settings.resolution.x, create_info.settings.resolution.y, 1};

    vierkant::Compute::computable_t denoise_computable = {};
    glm::uvec3 group_count;
    denoise_computable.pipeline_info.shader_stage =
            vierkant::create_shader_module(vierkant::slang_shaders::slang::denoise_slang);
    group_count =
            *denoise_computable.pipeline_info.shader_stage.entry_points.at(VK_SHADER_STAGE_COMPUTE_BIT)[0].group_count;

    denoise_computable.extent = size;
    denoise_computable.extent.width = vierkant::group_count(size.width, group_count.x);
    denoise_computable.extent.height = vierkant::group_count(size.height, group_count.y);

    VkPushConstantRange push_constant_range = {};
    push_constant_range.size = sizeof(denoise_params_t);
    push_constant_range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    denoise_computable.pipeline_info.push_constant_ranges = {push_constant_range};

    vierkant::Compute::computable_t variance_computable = {};
    variance_computable.pipeline_info.shader_stage =
            vierkant::create_shader_module(vierkant::slang_shaders::slang::variance_view_slang);
    variance_computable.pipeline_info.push_constant_ranges = {{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(glm::uvec2)}};
    variance_computable.push_constants.resize(sizeof(glm::uvec2));

    m_frame_contexts.resize(create_info.num_frames_in_flight);

    for(auto &frame_context: m_frame_contexts)
    {
        frame_context.semaphore = vierkant::Semaphore(m_device);
        frame_context.variance_computable = variance_computable;

        frame_context.denoise_ping_pong[0].computable = denoise_computable;

        frame_context.composition_ubo =
                vierkant::Buffer::create(device, nullptr, sizeof(composition_ubo_t), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                         VMA_MEMORY_USAGE_CPU_TO_GPU);
        frame_context.trace_data_ubo =
                vierkant::Buffer::create(m_device, nullptr, sizeof(trace_data_t), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                         VMA_MEMORY_USAGE_CPU_TO_GPU);
        frame_context.lights_buffer =
                vierkant::Buffer::create(m_device, nullptr, sizeof(vierkant::light_t),
                                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                         VMA_MEMORY_USAGE_CPU_TO_GPU);
        frame_context.light_alias_buffer =
                vierkant::Buffer::create(m_device, nullptr, sizeof(vierkant::light_alias_bin_t),
                                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                         VMA_MEMORY_USAGE_CPU_TO_GPU);
        frame_context.decals_buffer =
                vierkant::Buffer::create(m_device, nullptr, sizeof(vierkant::decal_t),
                                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                         VMA_MEMORY_USAGE_CPU_TO_GPU);
        frame_context.decal_indices_buffer =
                vierkant::Buffer::create(m_device, nullptr, sizeof(uint32_t),
                                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                         VMA_MEMORY_USAGE_CPU_TO_GPU);

        vierkant::CommandBuffer::create_info_t cmd_buffer_info = {};
        cmd_buffer_info.device = m_device;
        cmd_buffer_info.command_pool = m_command_pool.get();

        cmd_buffer_info.name = "cmd_pre_render";
        frame_context.cmd_pre_render = vierkant::CommandBuffer(cmd_buffer_info);

        cmd_buffer_info.name = "cmd_trace";
        frame_context.cmd_trace = vierkant::CommandBuffer(cmd_buffer_info);

        cmd_buffer_info.name = "cmd_denoise";
        frame_context.cmd_denoise = vierkant::CommandBuffer(cmd_buffer_info);

        cmd_buffer_info.name = "cmd_post_fx";
        frame_context.cmd_post_fx = vierkant::CommandBuffer(cmd_buffer_info);

        cmd_buffer_info.name = "cmd_copy_object_id";
        frame_context.cmd_copy_object_id = vierkant::CommandBuffer(cmd_buffer_info);

        frame_context.scene_acceleration_context = m_ray_builder.create_scene_acceleration_context();

        frame_context.query_pool =
                vierkant::create_query_pool(m_device, 2 * SemaphoreValue::MAX_VALUE, VK_QUERY_TYPE_TIMESTAMP);
    }

    auto rt_shader_stages = vierkant::create_shader_module(vierkant::slang_shaders::slang::raypipeline_slang);
    auto ray_miss_env = rt_shader_stages;
    ray_miss_env.entry_point_name = "miss_environment";

    m_shader_stages = {{VK_SHADER_STAGE_RAYGEN_BIT_KHR, rt_shader_stages},
                       {VK_SHADER_STAGE_MISS_BIT_KHR, rt_shader_stages}};

    m_shader_stages_env = {{VK_SHADER_STAGE_RAYGEN_BIT_KHR, rt_shader_stages},
                           {VK_SHADER_STAGE_MISS_BIT_KHR, ray_miss_env}};

    // entry-points are matched by substring, so no hit-group name may contain another's
    auto ray_closest_hit = rt_shader_stages;
    ray_closest_hit.entry_point_name = "closest_hit";
    auto ray_light_hit = rt_shader_stages;
    ray_light_hit.entry_point_name = "hit_light_body";
    auto ray_light_intersection = rt_shader_stages;
    ray_light_intersection.entry_point_name = "intersect_light_body";

    // record-offset 0: scene-geometry. record-offset 1: the analytic light-bodies
    m_hit_groups = {{.closest_hit = ray_closest_hit, .any_hit = rt_shader_stages},
                    {.closest_hit = ray_light_hit, .intersection = ray_light_intersection}};

    // create drawables for post-fx-pass
    {
        m_drawable_tonemap = {};

        m_drawable_tonemap.num_vertices = 3;
        m_drawable_tonemap.use_own_buffers = true;
        m_drawable_tonemap.pipeline_format.depth_test = false;
        m_drawable_tonemap.pipeline_format.depth_write = false;
        m_drawable_tonemap.pipeline_format.primitive_topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

        // composition/fullscreen pass
        m_drawable_tonemap.pipeline_format.shader_stages[VK_SHADER_STAGE_VERTEX_BIT] =
                vierkant::create_shader_module(vierkant::slang_shaders::fullscreen::texture_slang);
        m_drawable_tonemap.pipeline_format.shader_stages[VK_SHADER_STAGE_FRAGMENT_BIT] =
                vierkant::create_shader_module(vierkant::slang_shaders::fullscreen::bloom_composition_slang);

        // descriptors
        m_drawable_tonemap.descriptors[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        m_drawable_tonemap.descriptors[0].stage_flags = VK_SHADER_STAGE_FRAGMENT_BIT;
        m_drawable_tonemap.descriptors[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        m_drawable_tonemap.descriptors[1].stage_flags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }

    m_draw_context = vierkant::DrawContext(m_device);

    // solid black color
    uint32_t v = 0x00000000;
    vierkant::Image::Format fmt;
    fmt.extent = {1, 1, 1};
    fmt.format = VK_FORMAT_R8G8B8A8_UNORM;
    m_empty_img = vierkant::Image::create(m_device, &v, fmt);
}

SceneRenderer::render_result_t PBRPathTracer::render_scene(Rasterizer &renderer, const SceneConstPtr &scene,
                                                           const Object3DPtr &cam, uint32_t layer_mask)
{
    m_last_frame_index = renderer.current_index();
    auto &frame_context = m_frame_contexts[m_last_frame_index];
    frame_context.statistics.timestamp = std::chrono::steady_clock::now();

    // sync and reset semaphore
    frame_context.semaphore.wait(frame_context.semaphore_value + frame_context.semaphore_value_done);
    frame_context.semaphore_value += frame_context.semaphore_value_done;

    // timing/query-pool, resize storage-assets
    pre_render(frame_context);

    // cpu-time of this frame's work. starts after the wait above, so it measures what the renderer
    // does rather than how long it blocked on the previous frame
    const auto cpu_start = std::chrono::steady_clock::now();

    // copy settings for next frame
    frame_context.settings = settings;

    // motion-adaptive accumulation: a moving camera is never 'done', its content keeps drifting.
    // the per-pixel drift-limit in raygen does the actual weighting, this only keeps tracing alive.
    bool camera_moved = frame_context.settings.max_accumulation_drift > 0.f && m_prev_projection_view &&
                        *m_prev_projection_view != projection_view(cam);

    // max num batches reached, bail out
    if(!frame_context.settings.max_num_batches || !frame_context.settings.suspend_trace_when_done ||
       m_batch_index < frame_context.settings.max_num_batches || camera_moved)
    {
        // create/update/compact bottom-lvl acceleration-structures
        update_acceleration_structures(frame_context, scene, layer_mask);

        // pathtracing pass
        path_trace_pass(frame_context, scene, cam, layer_mask);

        // increase batch index
        m_batch_index = std::min<size_t>(m_batch_index + 1, frame_context.settings.max_num_batches);
    }
    else
    {
        frame_context.semaphore.signal(frame_context.semaphore_value + SemaphoreValue::RAYTRACING);
    }

    // image-composition, denoising
    denoise_pass(frame_context);

    // bloom
    post_fx_pass(frame_context);

    // stage final output
    m_draw_context.draw_image_fullscreen(renderer, frame_context.out_image, frame_context.out_depth, true,
                                         !frame_context.settings.draw_skybox);

    render_result_t ret;
    ret.object_ids = m_storage.object_ids;
    ret.object_by_index_fn = [&scene_asset = frame_context.scene_ray_acceleration,
                              &light_object_ids =
                                      frame_context.light_object_ids](uint32_t draw_id) -> vierkant::id_entry_t {
        // a light-body resolves to the object its lightsource-component sits on
        if(draw_id <= LIGHT_ENTITY_INDEX_TOP && draw_id > LIGHT_ENTITY_INDEX_TOP - light_object_ids.size())
        {
            if(const uint32_t light_index = LIGHT_ENTITY_INDEX_TOP - draw_id;
               light_object_ids[light_index].id != NO_OBJECT_ID)
            {
                return light_object_ids[light_index];
            }
            return {};
        }
        if(const auto it = scene_asset.entry_idx_to_object_id.find(draw_id);
           it != scene_asset.entry_idx_to_object_id.end())
        {
            return it->second;
        }
        return {};
    };
    ret.indices_by_id_fn = [&scene_asset = frame_context.scene_ray_acceleration,
                            &light_object_ids =
                                    frame_context.light_object_ids](uint32_t object_id) -> std::vector<uint32_t> {
        std::vector<uint32_t> out_indices;

        if(const auto it = scene_asset.object_id_to_entry_indices.find(object_id);
           it != scene_asset.object_id_to_entry_indices.end())
        {
            out_indices = it->second;
        }

        // an object can carry geometry and a lightsource at once, so both index-sets apply
        for(uint32_t i = 0; i < light_object_ids.size(); ++i)
        {
            if(light_object_ids[i].id == object_id) { out_indices.push_back(LIGHT_ENTITY_INDEX_TOP - i); }
        }
        return out_indices;
    };

    // pass semaphore wait/signal information
    vierkant::semaphore_submit_info_t semaphore_submit_info = {};
    semaphore_submit_info.semaphore = frame_context.semaphore.handle();
    semaphore_submit_info.wait_value = frame_context.semaphore_value + frame_context.semaphore_value_done;
    semaphore_submit_info.wait_stage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    ret.semaphore_infos = {semaphore_submit_info};

    frame_context.cpu_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cpu_start).count();
    return ret;
}

void PBRPathTracer::pre_render(PBRPathTracer::frame_context_t &frame_context)
{
    constexpr size_t query_count = 2 * SemaphoreValue::MAX_VALUE;
    uint64_t timestamps[query_count] = {};
    auto query_result = vkGetQueryPoolResults(m_device->handle(), frame_context.query_pool.get(), 0, query_count,
                                              sizeof(timestamps), timestamps, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);

    double timing_millis[SemaphoreValue::MAX_VALUE] = {};

    auto &timings = frame_context.statistics.timings;
    timings = {};

    if(query_result == VK_SUCCESS || query_result == VK_NOT_READY)
    {
        auto timestamp_period = m_device->properties().core.limits.timestampPeriod;

        for(uint32_t i = 1; i < SemaphoreValue::MAX_VALUE; ++i)
        {
            const auto val = static_cast<SemaphoreValue>(i);
            const auto measurement = vierkant::timestamp_millis(timestamps, val, timestamp_period);
            timing_millis[val] = measurement;
        }
    }

    timings.raybuilder_timings = m_ray_builder.timings(frame_context.scene_acceleration_context);
    timings.cpu_ms = frame_context.cpu_ms;

    timings.raytrace_ms = timing_millis[SemaphoreValue::RAYTRACING];
    timings.denoise_ms = timing_millis[SemaphoreValue::DENOISER];
    timings.bloom_ms = timing_millis[SemaphoreValue::BLOOM];
    timings.tonemap_ms = timing_millis[SemaphoreValue::TONEMAP];

    // raytracing may be skipped (suspended trace) -> no valid start-timestamp; only sum gpu-stages then
    const uint64_t gpu_start = timestamps[2 * RAYTRACING];
    const uint64_t gpu_end = timestamps[2 * frame_context.semaphore_value_done + 1];
    timings.total_ms = timings.raybuilder_timings.total_ms;
    if(gpu_start && gpu_end >= gpu_start)
    {
        timings.total_ms += timestamp_diff(gpu_start, gpu_end, m_device->properties().core.limits.timestampPeriod);
    }

    m_statistics.push_back(frame_context.statistics);
    while(m_statistics.size() > frame_context.settings.timing_history_size) { m_statistics.pop_front(); }

    spdlog::trace("pathtracer timings (ms) | raytrace {:.3f} | denoise {:.3f} | bloom {:.3f} | tonemap {:.3f} | "
                  "mesh_compute {:.3f} | update_bottom {:.3f} | update_top {:.3f} | total {:.3f} | cpu {:.3f} | "
                  "batch {} | lights {}",
                  timings.raytrace_ms, timings.denoise_ms, timings.bloom_ms, timings.tonemap_ms,
                  timings.raybuilder_timings.mesh_compute_ms, timings.raybuilder_timings.update_bottom_ms,
                  timings.raybuilder_timings.update_top_ms, timings.total_ms, timings.cpu_ms, m_batch_index,
                  frame_context.lights.size());

    // reset query-pool
    vkResetQueryPool(m_device->handle(), frame_context.query_pool.get(), 0, query_count);

    frame_context.cmd_pre_render.begin(0);

    // resize storage-assets if necessary
    resize_storage(frame_context, frame_context.settings.resolution);
    frame_context.variance = m_storage.variance;

    frame_context.cmd_pre_render.submit(m_queue);
}

void PBRPathTracer::path_trace_pass(frame_context_t &frame_context, const vierkant::SceneConstPtr &scene,
                                    const Object3DPtr &cam, uint32_t layer_mask)
{
    update_trace_descriptors(frame_context, scene, cam, layer_mask);

    frame_context.cmd_trace.begin(0);
    vkCmdWriteTimestamp2(frame_context.cmd_trace.handle(), VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
                         frame_context.query_pool.get(), 2 * SemaphoreValue::RAYTRACING);

    // barrier for top-lvl build
    vierkant::stage_barrier(frame_context.cmd_trace.handle(),
                            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                                    VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                            VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR);

    // run path-tracer
    m_ray_tracer.trace_rays(frame_context.tracable, frame_context.cmd_trace.handle());

    // barrier after writing buffers
    vierkant::stage_barrier(frame_context.cmd_trace.handle(), VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR,
                            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);

    vkCmdWriteTimestamp2(frame_context.cmd_trace.handle(), VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
                         frame_context.query_pool.get(), 2 * SemaphoreValue::RAYTRACING + 1);
    frame_context.cmd_trace.end();

    // wait for raybuilder, signal main semaphore
    vierkant::semaphore_submit_info_t semaphore_info = {};
    semaphore_info.semaphore = frame_context.semaphore.handle();
    semaphore_info.signal_value = frame_context.semaphore_value + SemaphoreValue::RAYTRACING;
    frame_context.cmd_trace.submit(m_queue, false, VK_NULL_HANDLE,
                                   {frame_context.scene_ray_acceleration.semaphore_info, semaphore_info});
    frame_context.semaphore_value_done = SemaphoreValue::RAYTRACING;
}

void PBRPathTracer::denoise_pass(PBRPathTracer::frame_context_t &frame_context)
{
    frame_context.cmd_denoise.begin(0);
    vkCmdWriteTimestamp2(frame_context.cmd_denoise.handle(), VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
                         frame_context.query_pool.get(), 2 * SemaphoreValue::DENOISER);

    // transition storage images to GENERAL
    frame_context.denoise_ping_pong[0].image->transition_layout(VK_IMAGE_LAYOUT_GENERAL,
                                                                frame_context.cmd_denoise.handle());
    frame_context.denoise_ping_pong[1].image->transition_layout(VK_IMAGE_LAYOUT_GENERAL,
                                                                frame_context.cmd_denoise.handle());

    // variance-mask, dispatched with denoise-pass 0: both only read the pixel-buffer
    auto &variance_image = frame_context.internal_images.variance;
    if(variance_image)
    {
        variance_image->transition_layout(VK_IMAGE_LAYOUT_GENERAL, frame_context.cmd_denoise.handle());
        auto &computable = frame_context.variance_computable;
        auto &desc_pixels = computable.descriptors[0];
        desc_pixels.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        desc_pixels.stage_flags = VK_SHADER_STAGE_COMPUTE_BIT;
        desc_pixels.buffers = {m_storage.pixel_buffer};

        auto &desc_variance = computable.descriptors[1];
        desc_variance.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        desc_variance.stage_flags = VK_SHADER_STAGE_COMPUTE_BIT;
        desc_variance.buffers = {frame_context.variance};

        auto &desc_image = computable.descriptors[2];
        desc_image.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        desc_image.stage_flags = VK_SHADER_STAGE_COMPUTE_BIT;
        desc_image.images = {variance_image};
        *reinterpret_cast<glm::uvec2 *>(computable.push_constants.data()) = frame_context.settings.resolution;
    }

    // write-after-write hazard
    vierkant::stage_barrier(frame_context.cmd_denoise.handle(),
                            VK_PIPELINE_STAGE_2_TRANSFER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);

    const bool denoising = frame_context.settings.denoising;

    for(uint32_t pass = 0; pass < atrous_steps.size(); ++pass)
    {
        auto &computable = frame_context.denoise_ping_pong[pass % 2].computable;
        auto &params = *reinterpret_cast<denoise_params_t *>(computable.push_constants.data());
        params = {frame_context.settings.resolution, denoising ? VK_TRUE : VK_FALSE, atrous_steps[pass], pass};

        if(pass == 0 && variance_image)
        {
            m_compute.dispatch({computable, frame_context.variance_computable}, frame_context.cmd_denoise.handle());
        }
        else
        {
            m_compute.dispatch({computable}, frame_context.cmd_denoise.handle());
        }

        // skip remaining passes when not denoising (pass 0 writes raw radiance + depth + object_ids)
        if(!denoising) { break; }

        if(pass + 1 < atrous_steps.size())
        {
            vierkant::stage_barrier(frame_context.cmd_denoise.handle(), VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
        }
    }

    vierkant::stage_barrier(frame_context.cmd_denoise.handle(), VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                            VK_PIPELINE_STAGE_2_TRANSFER_BIT);

    const uint32_t final_slot = denoising ? (atrous_steps.size() - 1) % 2 : 0;
    frame_context.denoise_ping_pong[final_slot].image->transition_layout(VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
                                                                         frame_context.cmd_denoise.handle());

    frame_context.out_depth->copy_from(m_storage.depth, frame_context.cmd_denoise.handle());
    frame_context.out_depth->transition_layout(VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, frame_context.cmd_denoise.handle());

    if(variance_image)
    {
        variance_image->transition_layout(VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, frame_context.cmd_denoise.handle());
    }

    frame_context.internal_images.radiance = frame_context.denoise_ping_pong[final_slot].image;
    frame_context.internal_images.depth = frame_context.out_depth;
    frame_context.internal_images.object_ids = m_storage.object_ids;

    vierkant::semaphore_submit_info_t semaphore_info = {};
    semaphore_info.semaphore = frame_context.semaphore.handle();
    semaphore_info.wait_stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    semaphore_info.wait_value = frame_context.semaphore_value + SemaphoreValue::RAYTRACING;
    semaphore_info.signal_value = frame_context.semaphore_value + SemaphoreValue::DENOISER;

    vkCmdWriteTimestamp2(frame_context.cmd_denoise.handle(), VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
                         frame_context.query_pool.get(), 2 * SemaphoreValue::DENOISER + 1);
    frame_context.cmd_denoise.submit(m_queue, false, VK_NULL_HANDLE, {semaphore_info});
    frame_context.semaphore_value_done = SemaphoreValue::DENOISER;
}

void PBRPathTracer::post_fx_pass(frame_context_t &frame_context)
{
    const uint32_t final_slot = frame_context.settings.denoising ? (atrous_steps.size() - 1) % 2 : 0;
    frame_context.out_image = frame_context.denoise_ping_pong[final_slot].image;

    // bloom
    if(frame_context.settings.bloom)
    {
        // generate bloom image
        auto bloom_img = m_empty_img;

        // motion shortcut
        auto motion_img = m_empty_img;

        frame_context.cmd_post_fx.begin(0);

        if(frame_context.settings.bloom)
        {
            vkCmdWriteTimestamp2(frame_context.cmd_post_fx.handle(), VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
                                 frame_context.query_pool.get(), 2 * SemaphoreValue::BLOOM);
            bloom_img = frame_context.bloom->apply(frame_context.out_image, frame_context.cmd_post_fx.handle());
            vkCmdWriteTimestamp2(frame_context.cmd_post_fx.handle(), VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
                                 frame_context.query_pool.get(), 2 * SemaphoreValue::BLOOM + 1);
        }

        composition_ubo_t comp_ubo = {};
        frame_context.composition_ubo->set_data(&comp_ubo, sizeof(composition_ubo_t));

        auto drawable = m_drawable_tonemap;
        drawable.descriptors[0].images = {frame_context.out_image, bloom_img, motion_img};
        drawable.descriptors[1].buffers = {frame_context.composition_ubo};

        vierkant::semaphore_submit_info_t tonemap_semaphore_info = {};
        tonemap_semaphore_info.semaphore = frame_context.semaphore.handle();
        tonemap_semaphore_info.wait_value = frame_context.semaphore_value + SemaphoreValue::DENOISER;
        tonemap_semaphore_info.wait_stage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        tonemap_semaphore_info.signal_value = frame_context.semaphore_value + SemaphoreValue::TONEMAP;

        frame_context.out_image = frame_context.post_fx_ping_pongs[0].color_attachment();

        vkCmdWriteTimestamp2(frame_context.cmd_post_fx.handle(), VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
                             frame_context.query_pool.get(), 2 * SemaphoreValue::TONEMAP);

        frame_context.post_fx_ping_pongs[0].begin_rendering(frame_context.cmd_post_fx.handle(), {});

        vierkant::Rasterizer::rendering_info_t rendering_info = {};
        rendering_info.command_buffer = frame_context.cmd_post_fx.handle();
        rendering_info.color_attachment_formats = frame_context.post_fx_ping_pongs[0].color_attachment_formats();

        frame_context.post_fx_renderer.stage_drawable(drawable);
        frame_context.post_fx_renderer.render(rendering_info);
        vkCmdEndRendering(frame_context.cmd_post_fx.handle());

        vkCmdWriteTimestamp2(frame_context.cmd_post_fx.handle(), VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
                             frame_context.query_pool.get(), 2 * SemaphoreValue::TONEMAP + 1);
        frame_context.cmd_post_fx.submit(m_queue, false, VK_NULL_HANDLE, {tonemap_semaphore_info});
        frame_context.semaphore_value_done = SemaphoreValue::TONEMAP;
    }
}

namespace
{
//! a detected camera-medium, paired with the ray entry-index of the volume it came from. the shader
//! needs that index to reach the volume's aabb; NO_ENTRY_INDEX keeps the medium analytic
struct camera_medium_t
{
    vierkant::medium_params_t params;
    uint32_t entry_index = vierkant::NO_ENTRY_INDEX;
};
}// namespace

//! ray entry-index for a (object, mesh-entry) pair, mirroring how RayBuilder numbers its entries
static uint32_t find_entry_index(const vierkant::RayBuilder::scene_acceleration_data_t &accel, uint32_t object_id,
                                 uint32_t mesh_entry)
{
    const auto entry_indices_it = accel.object_id_to_entry_indices.find(object_id);
    if(entry_indices_it == accel.object_id_to_entry_indices.end()) { return vierkant::NO_ENTRY_INDEX; }

    for(uint32_t entry_index: entry_indices_it->second)
    {
        auto it = accel.entry_idx_to_object_id.find(entry_index);
        if(it != accel.entry_idx_to_object_id.end() && it->second.entry == mesh_entry) { return entry_index; }
    }
    return vierkant::NO_ENTRY_INDEX;
}

//! auto-detect the media a camera is submerged in: every volumetric object whose world-OBB contains
//! the camera position, returned outermost-first so it can seed the path's media-stack. mirrors the
//! shader's 'has_volume' test (finite attenuation_distance).
//! OBB containment is exact for rotated boxes but still wrong for concave hulls.
//! exactly covers the common 'large box with a volumetric material' case.
static std::vector<camera_medium_t> detect_camera_media(const std::vector<vierkant::Object3D *> &objects,
                                                        const vierkant::SceneConstPtr &scene,
                                                        const vierkant::Object3DPtr &cam,
                                                        const vierkant::RayBuilder::scene_acceleration_data_t &accel)
{
    const glm::vec3 cam_pos = cam->global_transform().translation;

    // (world-OBB volume, medium) pairs; the volume orders the nesting below
    std::vector<std::pair<float, camera_medium_t>> found;

    for(const auto *object: objects)
    {
        if(!object->has_component<vierkant::mesh_component_t>()) { continue; }

        // world-space OBB containment test
        auto world_obb = object->obb().transform(object->global_transform());
        if(!world_obb.contains(cam_pos)) { continue; }

        // find a volumetric material (finite attenuation_distance) among this object's entries
        const auto &mesh_component = object->get_component<vierkant::mesh_component_t>();
        const auto &mesh = mesh_component.mesh;
        if(!mesh) { continue; }
        const auto &material_ids = mesh_component.material_ids ? *mesh_component.material_ids : mesh->material_ids;

        for(uint32_t i = 0; i < mesh->entries.size(); ++i)
        {
            if(mesh_component.entry_indices && !mesh_component.entry_indices->contains(i)) { continue; }
            const auto material_index = mesh->entries[i].material_index;
            if(material_index >= material_ids.size()) { continue; }

            const auto *mat = scene->asset_provider()->material(material_ids[material_index]);
            if(!mat || std::isinf(mat->attenuation_distance)) { continue; }

            vierkant::medium_params_t params;
            params.attenuation_color = mat->attenuation_color;
            params.attenuation_distance = mat->attenuation_distance;
            params.scatter_factor = mat->scatter_factor;
            params.scatter_color = mat->scatter_color;
            params.phase_asymmetry_g = mat->phase_asymmetry_g;
            params.ior = mat->ior;

            // null-surface volumes route material-emission into the medium
            if(mat->null_surface)
            {
                params.emission_color = mat->emission;
                params.emission_intensity = mat->emissive_strength;
            }
            // same bit closest_hit gates on: only a density-grid needs the volume's ray-entry
            const bool grid_density = mat->texture_data.contains(vierkant::TextureType::GridDensity);

            const glm::vec3 &h = world_obb.half_lengths;
            const uint32_t entry_index =
                    grid_density ? find_entry_index(accel, object->id(), i) : vierkant::NO_ENTRY_INDEX;
            found.emplace_back(8.f * h.x * h.y * h.z, camera_medium_t{params, entry_index});
            break;
        }
    }

    // outermost -> innermost, inferring nesting from the enclosing volume. exact for properly
    // nested volumes, arbitrary for merely overlapping ones - same ambiguity the previous
    // innermost-wins policy resolved by silently picking one
    std::ranges::sort(found, [](const auto &lhs, const auto &rhs) { return lhs.first > rhs.first; });

    std::vector<camera_medium_t> result;
    result.reserve(found.size());
    for(const auto &medium: found | std::views::values) { result.push_back(medium); }
    return result;
}

void PBRPathTracer::update_trace_descriptors(frame_context_t &frame_context, const vierkant::SceneConstPtr &scene,
                                             const Object3DPtr &cam, uint32_t layer_mask)
{
    frame_context.tracable.descriptors.clear();

    // descriptors
    auto &desc_acceleration_structure = frame_context.tracable.descriptors[0];
    desc_acceleration_structure.type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    desc_acceleration_structure.stage_flags = VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;
    desc_acceleration_structure.acceleration_structures = {frame_context.scene_ray_acceleration.top_lvl.structure};

    vierkant::descriptor_t &desc_trace_data = frame_context.tracable.descriptors[1];
    desc_trace_data.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    desc_trace_data.stage_flags = VK_SHADER_STAGE_ALL;
    desc_trace_data.buffers = {frame_context.trace_data_ubo};

    if(m_environment)
    {
        vierkant::descriptor_t &desc_environment = frame_context.tracable.descriptors[2];
        desc_environment.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        desc_environment.stage_flags = VK_SHADER_STAGE_MISS_BIT_KHR;
        desc_environment.images = {m_environment};
    }

    // images are assigned during the light-gather below: scene-textures plus any projector-cookies.
    // variable-count -> must stay the highest binding in this set
    vierkant::descriptor_t &desc_textures = frame_context.tracable.descriptors[3];
    desc_textures.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    desc_textures.stage_flags = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR;
    desc_textures.variable_count = true;

    camera_params_t camera_params = {};
    camera_params.projection_view = projection_view(cam);
    camera_params.projection_inverse = glm::inverse(camera::projection_matrix(cam.get()));
    camera_params.view_inverse = vierkant::mat4_cast(cam->global_transform());

    // no previous frame yet: reproject through the current matrix, i.e. zero drift everywhere
    camera_params.prev_projection_view = m_prev_projection_view.value_or(camera_params.projection_view);
    const auto &cam_cmp = cam->get_component<camera_component_t>();
    camera_params.ortho = cam_cmp.projection == vierkant::camera_component_t::ORTHO;

    if(!camera_params.ortho)
    {
        const auto &perspective_params = cam_cmp.physical;
        camera_params.fov = perspective_params.fovy();
        camera_params.aperture =
                frame_context.settings.depth_of_field ? static_cast<float>(perspective_params.aperture_size()) : 0.f;
        camera_params.focal_distance = perspective_params.focal_distance;
    }

    trace_data_t trace_data = {};


    using namespace std::chrono;
    trace_data.trace_params.time = duration_cast<duration_t>(steady_clock::now() - m_start_time).count();
    trace_data.trace_params.batch_index = m_batch_index;
    trace_data.trace_params.num_samples = frame_context.settings.num_samples;
    trace_data.trace_params.max_trace_depth = frame_context.settings.max_trace_depth;
    trace_data.trace_params.max_path_beta = frame_context.settings.max_path_beta;
    trace_data.trace_params.rr_threshold = frame_context.settings.rr_threshold;
    trace_data.trace_params.nee_beta_scale = frame_context.settings.nee_beta_scale;
    trace_data.trace_params.disable_material = frame_context.settings.disable_material;
    trace_data.trace_params.mis_mode = frame_context.settings.mis_mode;
    trace_data.trace_params.max_accumulation_drift = frame_context.settings.max_accumulation_drift;
    trace_data.trace_params.draw_skybox = frame_context.settings.draw_skybox;
    trace_data.trace_params.environment = scene->environment_factor;
    trace_data.trace_params.random_seed = m_random_engine();

    trace_data.camera_params = camera_params;

    // camera-media detection needs the camera, so it keeps its own traversal here
    vierkant::SelectVisitor<Object3D> scene_visitor(layer_mask);
    scene->root()->accept(scene_visitor);

    // media the camera is submerged in, outermost first. an empty stack is air. an explicit global
    // medium (settings override) is the outermost layer - it has no geometry, so nothing pops it -
    // and the auto-detected volumetric objects the camera is inside stack on top of it.
    // the settings-override has no geometry, so it keeps NO_ENTRY_INDEX and stays analytic
    std::vector<camera_medium_t> camera_media;
    if(frame_context.settings.camera_medium) { camera_media.push_back({*frame_context.settings.camera_medium}); }
    auto detected_media = detect_camera_media(scene_visitor.objects, scene, cam, frame_context.scene_ray_acceleration);
    camera_media.insert(camera_media.end(), detected_media.begin(), detected_media.end());

    // keep the innermost entries: those are the media every traced segment actually integrates through
    const size_t num_camera_media = std::min<size_t>(camera_media.size(), vierkant::MAX_MEDIA_STACK_SIZE);
    const size_t media_offset = camera_media.size() - num_camera_media;
    for(size_t i = 0; i < num_camera_media; ++i)
    {
        const auto &medium = camera_media[media_offset + i];
        trace_data.camera_media[i] = vierkant::to_media(medium.params);
        trace_data.camera_media[i].entry_index = medium.entry_index;
    }
    trace_data.trace_params.camera_media_count = static_cast<uint32_t>(num_camera_media);

    // lights and textures were gathered in update_acceleration_structures()
    const auto &lights = frame_context.lights;
    desc_textures.images = frame_context.trace_textures;
    if(!lights.empty()) { frame_context.lights_buffer->set_data(lights); }
    trace_data.trace_params.num_lights = lights.size();
    trace_data.trace_params.num_directional_lights = frame_context.num_directional_lights;

    // selection-distribution for next-event-estimation, O(num_lights) / per frame
    // reference weights for camer-position
    const auto cam_transform = cam->global_transform();
    auto light_alias_table = vierkant::create_light_alias_table(lights, cam_transform.translation,
                                                                frame_context.settings.light_selection_uniform_mix);
    if(!light_alias_table.empty()) { frame_context.light_alias_buffer->set_data(light_alias_table); }

    // assign buffer-addresses
    trace_data.vertex_buffers = frame_context.scene_ray_acceleration.vertex_buffer_addresses->device_address();
    trace_data.index_buffers = frame_context.scene_ray_acceleration.index_buffer_addresses->device_address();
    trace_data.entries = frame_context.scene_ray_acceleration.entry_buffer->device_address();
    trace_data.materials = frame_context.scene_ray_acceleration.material_buffer->device_address();
    trace_data.out_pixels = m_storage.pixel_buffer->device_address();
    trace_data.out_variance = frame_context.variance ? frame_context.variance->device_address() : 0;
    trace_data.lights = frame_context.lights_buffer->device_address();
    trace_data.light_alias_table = frame_context.light_alias_buffer->device_address();

    // decals and the per-entry decal-lists
    const auto &decal_indices = frame_context.scene_ray_acceleration.decal_indices;
    if(!frame_context.decals.empty()) { frame_context.decals_buffer->set_data(frame_context.decals); }
    if(!decal_indices.empty()) { frame_context.decal_indices_buffer->set_data(decal_indices); }
    trace_data.decals = frame_context.decals_buffer->device_address();
    trace_data.decal_indices = frame_context.decal_indices_buffer->device_address();

    // upload data
    frame_context.trace_data_ubo->set_data(&trace_data, sizeof(trace_data_t));

    // only reached for frames that actually trace, so this stays the camera the accumulated
    // radiance was gathered with, even across suspended frames
    m_prev_projection_view = camera_params.projection_view;
}

void PBRPathTracer::update_acceleration_structures(PBRPathTracer::frame_context_t &frame_context,
                                                   const SceneConstPtr &scene, uint32_t layer_mask)
{
    size_t last_index = (m_ray_tracer.current_index() + m_ray_tracer.num_concurrent_frames() - 1) %
                        m_ray_tracer.num_concurrent_frames();
    const auto &last_context = m_frame_contexts[last_index].scene_acceleration_context;

    // set environment
    m_environment = scene->environment();
    bool use_environment = m_environment && frame_context.settings.draw_skybox;
    frame_context.tracable.pipeline_info.shader_stages = use_environment ? m_shader_stages_env : m_shader_stages;
    frame_context.tracable.pipeline_info.hit_groups = m_hit_groups;

    // gather lights into one device-array: optional sunlight (disc-light) folded in as light[0]
    frame_context.lights.clear();
    frame_context.light_object_ids.clear();
    frame_context.num_directional_lights = 0;
    const auto &sun_params = frame_context.settings.sunlight_params;
    if(sun_params && sun_params->intensity > 0.f)
    {
        vierkant::light_t sun = {};
        sun.type = static_cast<uint32_t>(vierkant::LightType::Directional);
        sun.color = sun_params->color;
        sun.intensity = sun_params->intensity;

        // direction from elevation/azimuth angles
        sun.direction = glm::quat(glm::vec3(sun_params->spherical_coords, 0.f)) * glm::vec3(0, 0, 1);

        if(glm::dot(sun.direction, sun.direction) > 0.f) { sun.direction = glm::normalize(sun.direction); }
        sun.range = std::numeric_limits<float>::infinity();
        sun.angular_size = sun_params->angular_size;
        frame_context.lights.push_back(sun);

        // the sun is a setting, not an object. entity 0 is a valid id, so mark it explicitly
        frame_context.light_object_ids.push_back({NO_OBJECT_ID, 0});
    }

    vierkant::SelectVisitor<Object3D> scene_visitor(layer_mask);
    scene->root()->accept(scene_visitor);

    // cookie-indices count from the scene-textures, which only exist after the build below.
    // collect the requests here, resolve them afterwards
    std::vector<std::pair<uint32_t, vierkant::texture_key_t>> cookie_requests;

    // scene lightsources: resolve component light-ids via asset-provider
    auto gather_lights = [&](bool directional) {
        for(const auto *object: scene_visitor.objects)
        {
            const auto *light_cmp = object->get_component_ptr<vierkant::lightsource_component_t>();
            if(!light_cmp) { continue; }
            const auto *light_asset = scene->asset_provider()->light(light_cmp->light_id);

            // Area stays reserved for emissive triangles (extracted, not authored)
            if(!light_asset || light_asset->intensity <= 0.f || light_asset->type == vierkant::LightType::Area)
            {
                continue;
            }
            if((light_asset->type == vierkant::LightType::Directional) != directional) { continue; }

            auto light = vierkant::convert_light(*light_asset, object->global_transform());

            // cookies are sampled for Spot/Omni only. texture-index 0 (solid-white placeholder) means 'none'
            if(light_asset->cookie &&
               (light_asset->type == vierkant::LightType::Spot || light_asset->type == vierkant::LightType::Omni))
            {
                cookie_requests.emplace_back(
                        static_cast<uint32_t>(frame_context.lights.size()),
                        vierkant::texture_key_t{light_asset->cookie->texture_id, light_asset->cookie->sampler_id});
            }
            frame_context.lights.push_back(light);
            frame_context.light_object_ids.push_back({object->id(), 0});
        }
    };

    // directional lights first, so the miss-shader can stop after them. every index taken below
    // (cookies, light-body boxes, the alias-table) is taken against this final order
    gather_lights(true);
    frame_context.num_directional_lights = static_cast<uint32_t>(frame_context.lights.size());
    gather_lights(false);

    RayBuilder::build_scene_acceleration_params_t build_scene_params = {};
    build_scene_params.layer_mask = layer_mask;
    build_scene_params.scene = scene;
    build_scene_params.use_compaction = frame_context.settings.compaction;
    build_scene_params.use_scene_assets = true;
    build_scene_params.omm_cache = frame_context.settings.omm_cache;
    build_scene_params.previous_context = last_context.get();
    // light-bodies: the ray-builder keeps their structure and rebuilds it only when a box moved.
    // a cookie-index never moves a box, so the boxes are final even though the indices below are not
    build_scene_params.lights = &frame_context.lights;

    // each entry lists the decals whose box overlaps it
    const auto gathered_decals = vierkant::gather_decals(scene, layer_mask);
    std::vector<vierkant::AABB> decal_boxes;
    for(const auto &gathered: gathered_decals) { decal_boxes.push_back(gathered.aabb); }
    if(!decal_boxes.empty()) { build_scene_params.decal_boxes = &decal_boxes; }
    frame_context.scene_ray_acceleration =
            m_ray_builder.build_scene_acceleration(frame_context.scene_acceleration_context, build_scene_params);

    // compile out material-features this scene has no material for; constant-id == bit-index
    const uint32_t material_features = frame_context.settings.force_all_material_features
                                               ? ~0u
                                               : frame_context.scene_ray_acceleration.material_features;
    vierkant::pipeline_specialization specialization;
    for(uint32_t bit = 0; bit < RayBuilder::num_material_features; ++bit)
    {
        specialization.set(bit, VkBool32((material_features >> bit) & 1u));
    }
    frame_context.tracable.pipeline_info.specialization = std::move(specialization);

    // different mask, different estimator: accumulated samples are stale
    if(material_features != m_material_features)
    {
        spdlog::debug("material-features: {:#x}", material_features);
        m_material_features = material_features;
    }

    // projector-cookies and decal-textures are appended behind the material-textures the ray-builder collected,
    // so their indices stay valid for the descriptor-array assembled in update_trace_descriptors()
    frame_context.trace_textures = frame_context.scene_ray_acceleration.textures;
    std::unordered_map<vierkant::texture_key_t, uint32_t> extra_texture_indices;

    // texture-index 0 (solid-white placeholder) means 'none'
    auto texture_index = [&](const vierkant::texture_key_t &key) -> uint32_t {
        if(auto it = extra_texture_indices.find(key); it != extra_texture_indices.end()) { return it->second; }
        auto img = scene->asset_provider()->texture(key);
        if(!img) { return 0; }
        auto index = static_cast<uint32_t>(frame_context.trace_textures.size());
        extra_texture_indices[key] = index;
        frame_context.trace_textures.push_back(std::move(img));
        return index;
    };

    for(const auto &[light_index, key]: cookie_requests)
    {
        frame_context.lights[light_index].texture_index = texture_index(key);
    }

    frame_context.decals.clear();
    for(const auto &gathered: gathered_decals)
    {
        auto decal = gathered.decal;
        if(const auto *material = scene->asset_provider()->material(gathered.material))
        {
            auto index_of = [&](vierkant::TextureType type) -> uint32_t {
                auto it = material->texture_data.find(type);
                if(it == material->texture_data.end()) { return 0; }
                return texture_index({it->second.texture_id, it->second.sampler_id});
            };
            decal.base_color_index = index_of(vierkant::TextureType::Color);
            decal.normal_index = index_of(vierkant::TextureType::Normal);
            decal.ao_rough_metal_index = index_of(vierkant::TextureType::Ao_rough_metal);
            decal.emission_index = index_of(vierkant::TextureType::Emission);
        }
        frame_context.decals.push_back(decal);
    }
}

void PBRPathTracer::reset_accumulator()
{
    if(!settings.suppress_reset)
    {
        m_batch_index = 0;
        m_prev_projection_view = {};
    }
}

size_t PBRPathTracer::current_batch() const { return m_batch_index; }

const PBRPathTracer::image_bundle_t &PBRPathTracer::image_bundle() const
{ return m_frame_contexts[m_last_frame_index].internal_images; }

void PBRPathTracer::resize_storage(frame_context_t &frame_context, const glm::uvec2 &resolution)
{
    VkExtent3D size = {resolution.x, resolution.y, 1};

    if(!m_storage.object_ids || m_storage.object_ids->extent() != size)
    {
        // create storage images
        vierkant::Image::Format storage_format = {};
        storage_format.extent = size;
        storage_format.format = VK_FORMAT_R32G32B32A32_SFLOAT;
        storage_format.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        storage_format.initial_layout = VK_IMAGE_LAYOUT_GENERAL;
        storage_format.initial_cmd_buffer = frame_context.cmd_pre_render.handle();

        // shared path-tracer-storage for all frame-assets
        auto object_id_fmt = storage_format;
        object_id_fmt.format = VK_FORMAT_R16_UINT;
        object_id_fmt.name = "PBRPathTracer::m_storage.object_ids";
        m_storage.object_ids = vierkant::Image::create(m_device, object_id_fmt);

        vierkant::Buffer::create_info_t depth_buf_info;
        depth_buf_info.name = "depth storage buffer";
        depth_buf_info.num_bytes = size.width * size.height * sizeof(float);
        depth_buf_info.usage = VK_BUFFER_USAGE_2_STORAGE_BUFFER_BIT_KHR | VK_BUFFER_USAGE_2_TRANSFER_SRC_BIT_KHR;
        depth_buf_info.device = m_device;
        depth_buf_info.mem_usage = VMA_MEMORY_USAGE_GPU_ONLY;
        m_storage.depth = vierkant::Buffer::create(depth_buf_info);

        vierkant::Buffer::create_info_t pix_buf_info;
        pix_buf_info.name = "pixel storage buffer";
        pix_buf_info.num_bytes = size.width * size.height * sizeof(pixel_buffer_t);
        pix_buf_info.usage = VK_BUFFER_USAGE_2_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_2_STORAGE_BUFFER_BIT_KHR;
        pix_buf_info.device = m_device;
        pix_buf_info.mem_usage = VMA_MEMORY_USAGE_GPU_ONLY;
        m_storage.pixel_buffer = vierkant::Buffer::create(pix_buf_info);
        m_storage.variance = nullptr;
        m_batch_index = 0;
        m_prev_projection_view = {};
    }

    if(!frame_context.settings.debug_variance) { m_storage.variance = nullptr; }
    else if(!m_storage.variance)
    {
        vierkant::Buffer::create_info_t variance_buf_info;
        variance_buf_info.name = "variance storage buffer";
        variance_buf_info.num_bytes = size.width * size.height * sizeof(float);
        variance_buf_info.usage = VK_BUFFER_USAGE_2_SHADER_DEVICE_ADDRESS_BIT |
                                  VK_BUFFER_USAGE_2_STORAGE_BUFFER_BIT_KHR | VK_BUFFER_USAGE_2_TRANSFER_DST_BIT_KHR;
        variance_buf_info.device = m_device;
        variance_buf_info.mem_usage = VMA_MEMORY_USAGE_GPU_ONLY;
        m_storage.variance = vierkant::Buffer::create(variance_buf_info);

        // cleared, not reset: the variance starts from the current mean, the image is kept
        vkCmdFillBuffer(frame_context.cmd_pre_render.handle(), m_storage.variance->handle(), 0, VK_WHOLE_SIZE, 0);
        vierkant::stage_barrier(frame_context.cmd_pre_render.handle(), VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                                VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR |
                                        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    }

    auto &variance_image = frame_context.internal_images.variance;
    if(!m_storage.variance) { variance_image = nullptr; }
    else if(!variance_image || variance_image->extent() != size)
    {
        vierkant::Image::Format variance_fmt = {};
        variance_fmt.extent = size;
        variance_fmt.format = VK_FORMAT_R8_UNORM;
        variance_fmt.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        variance_fmt.initial_layout = VK_IMAGE_LAYOUT_GENERAL;
        variance_fmt.initial_cmd_buffer = frame_context.cmd_pre_render.handle();
        variance_fmt.name = "PBRPathTracer::variance";
        variance_image = vierkant::Image::create(m_device, variance_fmt);

        frame_context.internal_images.variance_swizzle = variance_image->clone(
                {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_ONE});

        auto &computable = frame_context.variance_computable;
        auto group_size =
                *computable.pipeline_info.shader_stage.entry_points.at(VK_SHADER_STAGE_COMPUTE_BIT)[0].group_count;
        computable.extent = {vierkant::group_count(size.width, group_size.x),
                             vierkant::group_count(size.height, group_size.y), 1};
    }

    if(!frame_context.denoise_ping_pong[0].image || frame_context.denoise_ping_pong[0].image->extent() != size)
    {
        glm::uvec2 previous_size = {frame_context.tracable.extent.width, frame_context.tracable.extent.height};
        spdlog::trace("resizing storage: {} x {} -> {} x {}", previous_size.x, previous_size.y, resolution.x,
                      resolution.y);

        frame_context.tracable.extent = size;

        // no recursion required, shadow-rays via ray-queries
        frame_context.tracable.pipeline_info.max_recursion = 1;

        auto &denoise_computable = frame_context.denoise_ping_pong[0].computable;
        denoise_computable.extent = size;
        denoise_computable.extent.width = vierkant::group_count(size.width, 16);
        denoise_computable.extent.height = vierkant::group_count(size.height, 16);

        // create denoise images (ping + pong for multi-pass à-trous)
        vierkant::Image::Format denoise_format = {};
        denoise_format.extent = size;
        denoise_format.format = VK_FORMAT_R32G32B32A32_SFLOAT;
        denoise_format.usage =
                VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        denoise_format.initial_layout = VK_IMAGE_LAYOUT_GENERAL;
        denoise_format.initial_cmd_buffer = frame_context.cmd_pre_render.handle();
        frame_context.denoise_ping_pong[0].image = vierkant::Image::create(m_device, denoise_format);
        frame_context.denoise_ping_pong[1].image = vierkant::Image::create(m_device, denoise_format);

        // denoise-compute (ping: even passes — writes to denoise_image, reads prev from ping_pong_image)
        vierkant::descriptor_t &desc_pixel_in = denoise_computable.descriptors[0];
        desc_pixel_in.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        desc_pixel_in.stage_flags = VK_SHADER_STAGE_COMPUTE_BIT;
        desc_pixel_in.buffers = {m_storage.pixel_buffer};

        vierkant::descriptor_t &desc_denoise_output = denoise_computable.descriptors[1];
        desc_denoise_output.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        desc_denoise_output.stage_flags = VK_SHADER_STAGE_COMPUTE_BIT;
        desc_denoise_output.images = {frame_context.denoise_ping_pong[0].image};

        vierkant::descriptor_t &desc_depth_out = denoise_computable.descriptors[2];
        desc_depth_out.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        desc_depth_out.stage_flags = VK_SHADER_STAGE_COMPUTE_BIT;
        desc_depth_out.buffers = {m_storage.depth};

        vierkant::descriptor_t &desc_object_id = denoise_computable.descriptors[3];
        desc_object_id.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        desc_object_id.stage_flags = VK_SHADER_STAGE_COMPUTE_BIT;
        desc_object_id.images = {m_storage.object_ids};

        vierkant::descriptor_t &desc_prev_pass = denoise_computable.descriptors[4];
        desc_prev_pass.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        desc_prev_pass.stage_flags = VK_SHADER_STAGE_COMPUTE_BIT;
        desc_prev_pass.images = {frame_context.denoise_ping_pong[1].image};

        denoise_computable.push_constants.resize(sizeof(denoise_params_t));

        // pong: odd passes — writes to ping_pong_image, reads prev from denoise_image
        frame_context.denoise_ping_pong[1].computable = denoise_computable;
        frame_context.denoise_ping_pong[1].computable.descriptors[1].images = {
                frame_context.denoise_ping_pong[1].image};
        frame_context.denoise_ping_pong[1].computable.descriptors[4].images = {
                frame_context.denoise_ping_pong[0].image};
        frame_context.denoise_ping_pong[1].computable.push_constants.resize(sizeof(denoise_params_t));

        // depth-image
        Image::Format depth_image_format = {};
        depth_image_format.extent = size;
        depth_image_format.format = VK_FORMAT_D32_SFLOAT;
        depth_image_format.aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
        depth_image_format.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                   VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        depth_image_format.initial_layout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
        depth_image_format.name = "depth";
        frame_context.out_depth = {vierkant::Image::create(m_device, depth_image_format)};

        // create bloom
        Bloom::create_info_t bloom_info = {};
        bloom_info.size = {std::max<uint32_t>(size.width / 2, 1), std::max<uint32_t>(size.height / 2, 1), 1};
        bloom_info.num_blur_iterations = 3;
        bloom_info.pipeline_cache = m_pipeline_cache;
        frame_context.bloom = Bloom::create(m_device, bloom_info);

        VkViewport viewport = {};
        viewport.width = static_cast<float>(size.width);
        viewport.height = static_cast<float>(size.height);
        viewport.maxDepth = 1;

        // create renderer for post-fx-passes
        vierkant::Rasterizer::create_info_t post_render_info = {};
        post_render_info.num_frames_in_flight = 1;
        post_render_info.sample_count = VK_SAMPLE_COUNT_1_BIT;
        post_render_info.viewport = viewport;
        post_render_info.pipeline_cache = m_pipeline_cache;
        post_render_info.command_pool = m_command_pool;
        frame_context.post_fx_renderer = vierkant::Rasterizer(m_device, post_render_info);

        vierkant::Framebuffer::create_info_t post_fx_buffer_info = {};
        post_fx_buffer_info.size = size;
        post_fx_buffer_info.color_attachment_format.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        post_fx_buffer_info.color_attachment_format.usage =
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;

        // create post_fx ping pong buffers and renderers
        for(auto &post_fx_ping_pong: frame_context.post_fx_ping_pongs)
        {
            post_fx_ping_pong = vierkant::Framebuffer(m_device, post_fx_buffer_info);
            post_fx_ping_pong.clear_color = glm::vec4(0.f);
        }
    }
}

std::vector<uint16_t> PBRPathTracer::pick(const glm::vec2 &normalized_coord, const glm::vec2 &normalized_size)
{
    size_t frame_index = (m_ray_tracer.current_index() + m_ray_tracer.num_concurrent_frames() - 1) %
                         m_ray_tracer.num_concurrent_frames();
    auto &frame_context = m_frame_contexts[frame_index];

    frame_context.cmd_copy_object_id.begin();

    const auto &id_img = m_storage.object_ids;
    auto img_size = glm::vec2(id_img->width(), id_img->height());
    glm::vec2 adjusted_pos = normalized_coord * img_size;
    glm::vec2 adjusted_size = glm::max(normalized_size * img_size, {1, 1});

    // prevent out-of-bounds sampling
    adjusted_pos = glm::clamp(adjusted_pos, glm::vec2(0), img_size - glm::vec2(1));
    adjusted_size = glm::clamp(adjusted_size, glm::vec2(0), img_size - adjusted_pos - glm::vec2(1));

    VkExtent3D img_extent = {static_cast<uint32_t>(adjusted_size.x), static_cast<uint32_t>(adjusted_size.y), 1};
    VkOffset3D img_offset = {static_cast<int32_t>(adjusted_pos.x), static_cast<int32_t>(adjusted_pos.y), 0};

    uint32_t num_object_ids = img_extent.width * img_extent.height;
    uint32_t num_bytes = std::max<uint32_t>(sizeof(uint16_t) * num_object_ids, 512);
    auto buf = vierkant::Buffer::create(m_device, nullptr, num_bytes, VK_BUFFER_USAGE_2_TRANSFER_DST_BIT_KHR,
                                        VMA_MEMORY_USAGE_CPU_ONLY);
    auto prev_layout = id_img->image_layout();
    id_img->copy_to(buf, frame_context.cmd_copy_object_id.handle(), 0, img_offset, img_extent);
    id_img->transition_layout(prev_layout, frame_context.cmd_copy_object_id.handle());

    // wait for frame, copy draw-ids
    vierkant::semaphore_submit_info_t semaphore_info = {};
    semaphore_info.semaphore = frame_context.semaphore.handle();
    semaphore_info.wait_stage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    semaphore_info.wait_value = frame_context.semaphore_value + frame_context.semaphore_value_done;
    frame_context.cmd_copy_object_id.submit(m_queue, true, VK_NULL_HANDLE, {semaphore_info});

    std::unordered_set<uint16_t> value_set;
    auto ptr = static_cast<const uint16_t *>(buf->map());
    for(uint32_t i = 0; i < num_object_ids; ++i)
    {
        if(ptr[i]) { value_set.insert(std::numeric_limits<uint16_t>::max() - ptr[i]); }
    }
    return {value_set.begin(), value_set.end()};
}

}// namespace vierkant
