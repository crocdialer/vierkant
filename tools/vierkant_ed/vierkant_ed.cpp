#include <crocore/Image.hpp>

#include <vierkant/NoiseGenerator.hpp>
#include <vierkant/PBRDeferred.hpp>
#include <vierkant/Visitor.hpp>
#include <vierkant/cubemap_utils.hpp>
#include <vierkant/follow_path.hpp>

#include "spdlog/sinks/base_sink.h"
#include "spdlog/sinks/basic_file_sink.h"
#include "spdlog/sinks/stdout_color_sinks.h"

#include "vierkant_ed.hpp"

#include <ranges>

using log_delegate_fn_t = std::function<void(const std::string &msg, spdlog::level::level_enum log_level,
                                             const std::string &logger_name)>;

namespace
{
class delegate_sink_t : public spdlog::sinks::base_sink<std::mutex>
{
public:
    std::unordered_map<std::string, log_delegate_fn_t> log_delegates;

protected:
    void sink_it_(const spdlog::details::log_msg &msg) override
    {
        // log_msg is a struct containing the log entry info like level, timestamp, thread id etc.
        // msg.raw contains pre formatted log

        // If needed (very likely but not mandatory), the sink formats the message before sending it to its final destination:
        spdlog::memory_buf_t formatted;
        spdlog::sinks::base_sink<std::mutex>::formatter_->format(msg, formatted);

        // bounce out via delegates
        for(const auto &delegate: log_delegates | std::views::values)
        {
            if(delegate)
            {
                delegate(fmt::to_string(formatted), msg.level,
                         std::string(msg.logger_name.begin(), msg.logger_name.end()));
            }
        }
    }

    void flush_() override {}
};
}// namespace

// gcc15 acting up weirdly here
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
VierkantEd::VierkantEd(const crocore::Application::create_info_t &create_info) : crocore::Application(create_info)
{
    // try to read settings
    if(auto settings = load_settings()) { m_settings = std::move(*settings); }
    else
    {
        // initial pos
        m_settings.orbit_camera->spherical_coords = {-0.5f, 1.1f};
        m_settings.orbit_camera->distance = 4.f;
    }
    this->loop_throttling = !m_settings.window_info.vsync;
    this->target_loop_frequency = m_settings.target_fps;

    m_scene->physics_context().mesh_provider = m_scene->asset_provider()->mesh_provider();
#ifndef NDEBUG
    m_settings.use_validation = true;
#endif
}
// gcc15 acting up weirdly here
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

void VierkantEd::setup()
{
    init_logger();

    create_context_and_window();

    // create ui and inputs
    create_ui();

    create_texture_image();
    create_graphics_pipeline();

    // load a scene, the default one if the command-line did not provide any
    std::optional<vierkant::scene_data_t> scene_data = m_scene_data;
    if(m_scene_data.nodes.empty() && m_scene_data.environment_path.empty())
    {
        scene_data = vierkant::load_scene_data(std::filesystem::path(s_default_scene_path));
    }
    build_scene(scene_data, true, m_scene_key);
}

void VierkantEd::teardown()
{
    spdlog::debug("joining background tasks ...");

    // before the background-queue, running loads wait for tasks in there
    m_pending_loads.clear();
    m_scene_loader.reset();
    background_queue().join_all();
    main_queue().poll();

    // clear scene, free referenced gpu-resources
    m_scene.reset();

    m_device->wait_idle();
    spdlog::info("ciao {}", name());
}

void VierkantEd::poll_events()
{
    if(m_window) { m_window->poll_events(); }
}

void VierkantEd::create_context_and_window()
{
    vierkant::Instance::create_info_t instance_info = {};
    instance_info.extensions = vierkant::Window::required_extensions();
    instance_info.use_validation_layers = m_settings.use_validation;
    instance_info.use_debug_labels = m_settings.use_debug_labels;
    m_instance = vierkant::Instance(instance_info);

    m_settings.window_info.title = name();
    m_settings.window_info.instance = m_instance.handle();
    m_window = vierkant::Window::create(m_settings.window_info);

    VkPhysicalDevice physical_device = vierkant::select_physical_device(m_instance);
    spdlog::info(vierkant::device_info(physical_device));

    // create device
    vierkant::Device::create_info_t device_info = {};
    device_info.instance = m_instance.handle();
    device_info.physical_device = physical_device;
    device_info.use_validation = m_instance.use_validation_layers();
    device_info.direct_function_pointers = true;
    device_info.surface = m_window->surface();

    // limit number of queues
    device_info.max_num_queues = 4;

    // optional features, as far as supported
    m_settings.device_features = vierkant::supported_features(physical_device, m_settings.device_features);
    device_info.extensions = vierkant::required_extensions(m_settings.device_features);

    m_device = vierkant::Device::create(device_info);
    m_window->create_swapchain(m_device, std::min(m_device->max_usable_samples(), m_settings.window_info.sample_count),
                               m_settings.window_info.vsync, m_settings.window_info.color_mode);
    m_window->display_settings() = m_settings.render.display;

    // create a WindowDelegate
    vierkant::window_delegate_t window_delegate = {};
    window_delegate.draw_fn = [this](const vierkant::WindowPtr &w) { return draw(w); };
    window_delegate.resize_fn = [this](uint32_t w, uint32_t h) {
        VkViewport viewport = {0.f, 0.f, static_cast<float>(w), static_cast<float>(h), 0.f, 1.f};
        m_renderer.viewport = m_renderer_overlay.viewport = m_renderer_gui.viewport = viewport;
        m_renderer.sample_count = m_renderer_overlay.sample_count = m_renderer_gui.sample_count =
                m_window->swapchain().sample_count();
        m_camera_control.current->screen_size = {w, h};
    };
    window_delegate.close_fn = [this]() { running = false; };
    m_window->window_delegates[name()] = window_delegate;

    // create a draw context
    m_draw_context = vierkant::DrawContext(m_device);

    // with a descriptor-heap, users of the pipeline-cache bind descriptors through it
    vierkant::DescriptorHeapPtr descriptor_heap;
    if(m_settings.device_features.descriptor_heap)
    {
        vierkant::DescriptorHeap::create_info_t heap_info = {};
        heap_info.device = m_device;
        heap_info.name = "vierkant_ed";
        descriptor_heap = vierkant::DescriptorHeap::create(heap_info);
    }
    m_pipeline_cache = vierkant::PipelineCache::create(m_device, descriptor_heap);
    spdlog::debug("descriptor-heap: {}", m_settings.device_features.descriptor_heap);

    // set some separate queues for background stuff
    uint32_t i = 1;
    auto num_queues = m_device->queues(vierkant::Device::Queue::GRAPHICS).size();
    auto *queue_model_loading = m_device->queues(vierkant::Device::Queue::GRAPHICS)[i++ % num_queues].queue;
    m_queue_image_loading = m_device->queues(vierkant::Device::Queue::GRAPHICS)[i++ % num_queues].queue;
    m_queue_render = m_device->queues(vierkant::Device::Queue::GRAPHICS)[i++ % num_queues].queue;

    vierkant::SceneLoader::create_info_t loader_info = {};
    loader_info.device = m_device;
    loader_info.model_queue = queue_model_loading;
    loader_info.image_queue = m_queue_image_loading;
    loader_info.mesh_buffer_flags = vierkant::mesh_buffer_flags(m_settings.device_features);
    loader_info.project = m_project;
    loader_info.pool = &background_queue();
    m_scene_loader = vierkant::SceneLoader::create(loader_info);
}

void VierkantEd::create_graphics_pipeline()
{
    m_pipeline_cache->clear();

    const auto &framebuffers = m_window->swapchain().framebuffers();
    auto fb_extent = framebuffers.front().extent();

    vierkant::Rasterizer::create_info_t create_info = {};
    create_info.num_frames_in_flight = framebuffers.size();
    create_info.sample_count = m_window->swapchain().sample_count();
    create_info.viewport.width = static_cast<float>(fb_extent.width);
    create_info.viewport.height = static_cast<float>(fb_extent.height);
    create_info.viewport.maxDepth = static_cast<float>(fb_extent.depth);
    create_info.pipeline_cache = m_pipeline_cache;

    m_renderer = vierkant::Rasterizer(m_device, create_info);
    m_renderer_overlay = vierkant::Rasterizer(m_device, create_info);
    m_renderer_overlay.indirect_draw = true;

    m_renderer_gui = vierkant::Rasterizer(m_device, create_info);
    m_renderer_gui.debug_label = {.text = "imgui"};

    vierkant::create_scene_renderers_params_t renderer_params = {};
    renderer_params.device = m_device;
    renderer_params.pipeline_cache = m_pipeline_cache;
    renderer_params.queue = m_queue_render;
    renderer_params.num_frames_in_flight = framebuffers.size();
    renderer_params.hdr_format = m_hdr_render_format;
    renderer_params.features = m_settings.device_features;
    renderer_params.settings = m_settings.render;
    renderer_params.environment = m_environment_texture;
    renderer_params.omm_cache = &m_scene_loader->omm_cache();
    renderer_params.pbr_logger_name = "pbr_deferred";
    auto renderers = vierkant::create_scene_renderers(renderer_params);
    m_pbr_renderer = std::move(renderers.pbr_deferred);
    m_path_tracer = std::move(renderers.path_tracer);

    if(m_settings.render.path_tracing && m_path_tracer) { m_scene_renderer = m_path_tracer; }
    else
    {
        m_scene_renderer = m_pbr_renderer;
    }

    // object-overlay assets per frame
    m_overlay_assets.resize(framebuffers.size());
    for(auto &overlay_asset: m_overlay_assets)
    {
        overlay_asset.semaphore = vierkant::Semaphore(m_device);
        overlay_asset.command_buffer = vierkant::CommandBuffer(m_device, m_device->command_pool_transient());
        overlay_asset.object_overlay_context = vierkant::create_object_overlay_context(
                m_device, glm::vec2(m_pbr_renderer->settings.resolution) / 2.f, m_pipeline_cache);
    }

    // physics debug-drawing
    vierkant::PhysicsDebugRenderer::create_info_t physics_debug_info = {};
    physics_debug_info.device = m_device;
    physics_debug_info.queue = m_queue_render;
    physics_debug_info.num_frames_in_flight = framebuffers.size();
    physics_debug_info.pipeline_cache = m_pipeline_cache;
    m_physics_debug = vierkant::PhysicsDebugRenderer::create(physics_debug_info);
}

void VierkantEd::create_texture_image()
{
    m_environment_texture =
            vierkant::cubemap_neutral_environment(m_device, 256, m_device->queue(), true, m_hdr_texture_format);
    m_scene->set_environment(m_environment_texture);
    scene_loader().register_primitives(*m_scene->asset_provider());

    // test noise-gen
    auto noisegen = vierkant::NoiseGenerator::create(m_device, {.size = {1024, 1024, 1}, .use_mipmap = true});
    vierkant::CommandBuffer cmd_buf(m_device, m_device->command_pool_transient());
    cmd_buf.begin();
    m_noise_texture = noisegen->generate(cmd_buf.handle(), glm::vec3(15.f), glm::vec3(0.f));
    cmd_buf.submit(m_queue_image_loading, true);
    m_scene->asset_provider()->add_texture({m_noise_texture_id, vierkant::SamplerId::nil()}, m_noise_texture);
}

//! line-list of a decal's box in object-space, the unit-box [-1, 1]^3
static const std::vector<glm::vec3> &decal_box_lines()
{
    static const auto lines = vierkant::Geometry::BoxOutline(glm::vec3(1.f))->positions;
    return lines;
}

//! a baked curve as a line-list, in the curve's space
static std::vector<glm::vec3> path_line_list(const vierkant::baked_curve_t &baked)
{
    constexpr uint32_t steps_per_segment = 16;
    const float length = vierkant::curve_length(baked);
    if(length <= 0.f) { return {}; }

    const auto num_steps = static_cast<uint32_t>(baked.segments.size()) * steps_per_segment;
    std::vector<glm::vec3> ret;
    ret.reserve(2 * num_steps);
    glm::vec3 last = vierkant::sample_curve(baked, 0.f).position;

    for(uint32_t i = 1; i <= num_steps; ++i)
    {
        const glm::vec3 p = vierkant::sample_curve(baked, length * static_cast<float>(i) / num_steps).position;
        ret.push_back(last);
        ret.push_back(p);
        last = p;
    }
    return ret;
}

//! circle or arc around 'center' in the plane of 'u' and 'v', as a line-list
static void add_circle(std::vector<glm::vec3> &lines, const glm::vec3 &center, const glm::vec3 &u, const glm::vec3 &v,
                       float radius, float start_angle = 0.f, float end_angle = glm::two_pi<float>())
{
    constexpr uint32_t num_segments = 48;
    const auto steps = std::max<uint32_t>(
            1, static_cast<uint32_t>(std::ceil(num_segments * (end_angle - start_angle) / glm::two_pi<float>())));
    auto point = [&](uint32_t i) {
        const float a = start_angle + (end_angle - start_angle) * static_cast<float>(i) / static_cast<float>(steps);
        return center + radius * (std::cos(a) * u + std::sin(a) * v);
    };
    for(uint32_t i = 0; i < steps; ++i)
    {
        lines.push_back(point(i));
        lines.push_back(point(i + 1));
    }
}

//! arrow from the origin along -z, as a line-list
static void add_arrow(std::vector<glm::vec3> &lines, float length)
{
    const glm::vec3 tip = {0.f, 0.f, -length};
    const float head = .2f * length;
    lines.push_back(glm::vec3(0.f));
    lines.push_back(tip);
    for(const auto &dir: {glm::vec3(1, 0, 0), glm::vec3(-1, 0, 0), glm::vec3(0, 1, 0), glm::vec3(0, -1, 0)})
    {
        lines.push_back(tip);
        lines.push_back(tip + glm::vec3(0.f, 0.f, head) + .5f * head * dir);
    }
}

//! a light's shape as a line-list in light-space (-z: direction, x: tangent).
//! 'screen_length' is the world-length of a fixed on-screen size, used where the light has no finite size
static std::vector<glm::vec3> light_line_list(const vierkant::lightsource_t &light, float screen_length, bool selected)
{
    constexpr glm::vec3 x = {1, 0, 0}, y = {0, 1, 0}, z = {0, 0, 1};
    const bool has_range = light.range > 0.f && std::isfinite(light.range);
    std::vector<glm::vec3> lines;

    switch(light.type)
    {
        case vierkant::LightType::Omni:
            if(selected && has_range)
            {
                add_circle(lines, {}, x, y, light.range);
                add_circle(lines, {}, x, z, light.range);
                add_circle(lines, {}, y, z, light.range);
            }
            break;

        case vierkant::LightType::Spot:
        {
            // slant length of the cone is the range, as a sphere-cap
            const float length = selected && has_range ? light.range : screen_length;
            auto cone_circle = [&](float angle) {
                add_circle(lines, {0.f, 0.f, -length * std::cos(angle)}, x, y, length * std::sin(angle));
            };
            cone_circle(light.outer_cone_angle);
            if(selected && light.inner_cone_angle > 0.f) { cone_circle(light.inner_cone_angle); }

            const float r = length * std::sin(light.outer_cone_angle), d = -length * std::cos(light.outer_cone_angle);
            for(const auto &dir: {x, -x, y, -y})
            {
                lines.push_back(glm::vec3(0.f));
                lines.push_back(r * dir + glm::vec3(0.f, 0.f, d));
            }
            lines.push_back(glm::vec3(0.f));
            lines.push_back(-length * z);
            break;
        }

        case vierkant::LightType::Directional: add_arrow(lines, screen_length); break;

        case vierkant::LightType::Rect:
        {
            const glm::vec3 corners[] = {{-light.size.x, -light.size.y, 0.f},
                                         {light.size.x, -light.size.y, 0.f},
                                         {light.size.x, light.size.y, 0.f},
                                         {-light.size.x, light.size.y, 0.f}};
            for(uint32_t i = 0; i < 4; ++i)
            {
                lines.push_back(corners[i]);
                lines.push_back(corners[(i + 1) % 4]);
            }
            add_arrow(lines, .5f * screen_length);
            break;
        }

        case vierkant::LightType::Disk:
            add_circle(lines, {}, x, y, light.size.x);
            add_arrow(lines, .5f * screen_length);
            break;

        case vierkant::LightType::Sphere:
            add_circle(lines, {}, x, y, light.size.x);
            add_circle(lines, {}, x, z, light.size.x);
            add_circle(lines, {}, y, z, light.size.x);
            break;

        case vierkant::LightType::Tube:
        {
            // axis along z, half-spheres as caps
            const float r = light.size.x, h = light.size.y;
            for(const float side: {1.f, -1.f})
            {
                const glm::vec3 center = side * h * z;
                add_circle(lines, center, x, y, r);
                add_circle(lines, center, x, side * z, r, 0.f, glm::pi<float>());
                add_circle(lines, center, y, side * z, r, 0.f, glm::pi<float>());
            }
            for(const auto &dir: {x, -x, y, -y})
            {
                lines.push_back(r * dir + h * z);
                lines.push_back(r * dir - h * z);
            }
            break;
        }

        case vierkant::LightType::Area: break;
    }
    return lines;
}

//! a camera's frustum as a line-list in camera-space, with a triangle on its upper side.
//! 'screen_length' is the world-length of a fixed on-screen size, used as depth
static std::vector<glm::vec3> camera_line_list(const vierkant::Object3D &camera, float screen_length, bool selected)
{
    const auto &cam_cmp = camera.get_component<vierkant::camera_component_t>();
    std::vector<glm::vec3> lines;

    auto add_loop = [&lines](const auto &points) {
        for(size_t i = 0; i < points.size(); ++i)
        {
            lines.push_back(points[i]);
            lines.push_back(points[(i + 1) % points.size()]);
        }
    };
    auto add_up_triangle = [&add_loop](const glm::vec2 &min, const glm::vec2 &max, float z) {
        const glm::vec2 center = .5f * (min + max), half = .5f * (max - min);
        const float base = max.y + .1f * half.y;
        add_loop(std::array{glm::vec3(center.x - .4f * half.x, base, z), glm::vec3(center.x + .4f * half.x, base, z),
                            glm::vec3(center.x, base + .5f * half.y, z)});
    };
    auto rect = [](const glm::vec2 &min, const glm::vec2 &max, float z) {
        return std::array{glm::vec3(min.x, min.y, z), glm::vec3(max.x, min.y, z), glm::vec3(max.x, max.y, z),
                          glm::vec3(min.x, max.y, z)};
    };

    // extents from the projection the camera renders with. perspective: at unit depth
    const auto projection = vierkant::camera::projection_matrix(&camera);
    const glm::vec2 half = {1.f / std::abs(projection[0][0]), 1.f / std::abs(projection[1][1])};

    if(cam_cmp.projection == vierkant::camera_component_t::ORTHO)
    {
        const auto &ortho = cam_cmp.ortho;
        const glm::vec2 center = {-projection[3][0] / projection[0][0], -projection[3][1] / projection[1][1]};
        const glm::vec2 min = center - half, max = center + half;
        const auto front = rect(min, max, -ortho.near_);
        const auto back = rect(min, max, -std::min(ortho.near_ + screen_length, ortho.far_));
        add_loop(front);
        add_loop(back);
        for(uint32_t i = 0; i < 4; ++i)
        {
            lines.push_back(front[i]);
            lines.push_back(back[i]);
        }
        add_up_triangle(min, max, back[0].z);
        return lines;
    }

    const auto frame = rect(-screen_length * half, screen_length * half, -screen_length);
    add_loop(frame);
    for(const auto &corner: frame)
    {
        lines.push_back(glm::vec3(0.f));
        lines.push_back(corner);
    }
    add_up_triangle(-screen_length * half, screen_length * half, -screen_length);

    // plane in focus
    if(selected)
    {
        const float distance = cam_cmp.physical.focal_distance;
        add_loop(rect(-distance * half, distance * half, -distance));
    }
    return lines;
}

//! first object carrying a camera-component below 'root', excluding 'root' itself
static vierkant::Object3D *find_eye(vierkant::Object3D *root)
{
    vierkant::SelectVisitor<vierkant::Object3D> visitor(vierkant::LAYER_ALL, false);
    root->accept(visitor);

    for(auto *obj: visitor.objects)
    {
        if(obj != root && obj->has_component<vierkant::camera_component_t>()) { return obj; }
    }
    return nullptr;
}

void VierkantEd::update_player_input(double time_delta)
{
    m_player_control->update(time_delta);

    vierkant::SelectVisitor<vierkant::Object3D> visitor(vierkant::LAYER_ALL, false);
    m_scene->root()->accept(visitor);

    for(auto *obj: visitor.objects)
    {
        auto *phys_cmp = obj->get_component_ptr<vierkant::physics_component_t>();
        if(!phys_cmp || !phys_cmp->character) { continue; }

        auto &character = *phys_cmp->character;
        m_player_control->apply(character);

        // the view-rotation is authoritative and each axis lands on exactly one transform.
        // yaw is either taken by the body or by the eye, never both, or a parented eye rotates twice.
        const glm::quat yaw_rotation(glm::vec3(0.f, character.yaw, 0.f));
        const glm::quat pitch_rotation(glm::vec3(character.pitch, 0.f, 0.f));

        if(m_settings.body_use_view_yaw)
        {
            // the physics-readback owns the object-transform, so the body has to be rotated
            const auto &body_interface = m_scene->physics_context().body_interface();
            if(vierkant::transform_t transform; body_interface.get_transform(obj->id(), transform))
            {
                transform.rotation = yaw_rotation;
                body_interface.set_transform(obj->id(), transform);
            }
        }

        // the eye is attached manually, keep whatever offset it was given
        if(auto *eye = find_eye(obj))
        {
            const auto *eye_transform = eye->transform();
            auto transform = eye_transform ? *eye_transform : vierkant::transform_t{};
            transform.rotation = m_settings.body_use_view_yaw ? pitch_rotation : yaw_rotation * pitch_rotation;
            eye->set_transform(transform);
        }

        // with a drift-budget set, the path-tracer sizes its own window from the camera-motion
        if(m_path_tracer && m_path_tracer->settings.max_accumulation_drift <= 0.f)
        {
            m_path_tracer->reset_accumulator();
        }
        break;
    }
}

void VierkantEd::update(double time_delta)
{
    poll_pending_loads();

    // camera-controls run before the scene-update: the player-controller's input is turned into
    // forces there, applying it afterwards would be one frame late
    m_camera_control.current->update(time_delta);
    if(m_settings.character_input) { update_player_input(time_delta); }

    // animations and the simulation are paced independently, both off the real frame-time
    m_scene->animation_speed = m_settings.animation_playback ? m_settings.playback_speed : 0.0;
    m_scene->simulation_playback = m_settings.physics_playback;

    // update animated objects, step the simulation, clear flags
    m_scene->update(time_delta);

    if(m_settings.draw_ui) { m_gui_context.update(time_delta, m_window->size(), m_window->framebuffer_size()); }

    update_js(time_delta);

    // issue top-level draw-command
    m_window->draw();
}

vierkant::window_delegate_t::draw_result_t VierkantEd::draw(const vierkant::WindowPtr & /*w*/)
{
    // the render-camera can change at any time, keep its aspect in sync with the window
    m_render_camera->get_component<vierkant::camera_component_t>().physical.aspect = m_window->aspect_ratio();

    const auto &framebuffer = m_window->swapchain().current_framebuffer();
    const auto &scene_framebuffer = m_window->swapchain().current_scene_framebuffer();
    std::vector<vierkant::semaphore_submit_info_t> semaphore_infos;

    // tmp testing of overlay-drizzling
    auto &overlay_assets = m_overlay_assets[m_renderer_overlay.current_index()];

    auto render_scene = [this, &scene_framebuffer, &semaphore_infos, &overlay_assets]() -> VkCommandBuffer {
        auto render_result =
                m_scene_renderer->render_scene(m_renderer, m_scene, m_render_camera, ~vierkant::LAYER_EDITOR);
        {
            const auto overlay_submit_info = generate_overlay(overlay_assets, render_result.object_ids);
            std::unique_lock lock(m_mutex_semaphore_submit);
            semaphore_infos.insert(semaphore_infos.end(), render_result.semaphore_infos.begin(),
                                   render_result.semaphore_infos.end());
            semaphore_infos.push_back(overlay_submit_info);
        }
        overlay_assets.object_by_index_fn = render_result.object_by_index_fn;
        overlay_assets.indices_by_id_fn = render_result.indices_by_id_fn;
        return m_renderer.render(scene_framebuffer);
    };

    auto render_scene_overlays = [this, &framebuffer, &semaphore_infos, selected_objects = m_selected_objects,
                                  &overlay_assets]() -> VkCommandBuffer {
        // draw silhouette/mask for selected indices
        m_draw_context.draw_image(m_renderer_overlay, overlay_assets.overlay, {}, glm::vec4(.8f, .5f, .1f, .7f));

        // physics debug overlay
        if(m_settings.helper_flags & HELPER_PHYSICS)
        {
            auto render_result = m_physics_debug->render_scene(m_renderer_overlay, m_scene, m_render_camera,
                                                               ~vierkant::LAYER_EDITOR);
            std::unique_lock lock(m_mutex_semaphore_submit);
            semaphore_infos.insert(semaphore_infos.end(), render_result.semaphore_infos.begin(),
                                   render_result.semaphore_infos.end());
        }

        auto view_transform = vierkant::camera::view_transform(m_render_camera.get());
        auto cam_projection = vierkant::camera::projection_matrix(m_render_camera.get());

        for(const auto &obj: selected_objects)
        {
            auto modelview = view_transform * obj->global_transform();

            if(m_settings.helper_flags & HELPER_AABBS)
            {
                m_draw_context.draw_boundingbox(m_renderer_overlay, obj->aabb(), modelview, cam_projection);

                auto sub_aabbs = obj->sub_aabbs();

                for(const auto &aabb: sub_aabbs)
                {
                    m_draw_context.draw_boundingbox(m_renderer_overlay, aabb, modelview, cam_projection);
                }
            }

            if(m_settings.helper_flags & HELPER_NODE_HIERARCHY)
            {

                if(obj->has_component<vierkant::animation_component_t>())
                {
                    const auto &mesh = obj->get_component<vierkant::mesh_component_t>().mesh;
                    auto node = mesh->root_bone ? mesh->root_bone : mesh->root_node;
                    auto &animation_state = obj->get_component<vierkant::animation_component_t>();
                    const auto &animation = mesh->node_animations[animation_state.index];

                    // bone-transforms are relative to the skinned node,
                    // node-hierarchy already carries model-space transforms
                    auto node_transform = mesh->root_bone ? modelview * mesh->skin_transform : modelview;
                    m_draw_context.draw_node_hierarchy(m_renderer_overlay, node, animation,
                                                       animation_state.current_time, animation_state.interpolation_mode,
                                                       node_transform, cam_projection);
                }
            }
        }

        // world-length of 'px' pixels at a view-space position (perspective: w = -z, ortho: w = 1)
        auto world_length = [&cam_projection, height = m_renderer_overlay.viewport.height](const glm::vec3 &view_pos,
                                                                                           float px) {
            const float w = cam_projection[2][3] * view_pos.z + cam_projection[3][3];
            return px * 2.f * std::abs(w) / (std::abs(cam_projection[1][1]) * height);
        };

        // paths, decal-boxes, lights and cameras: all of them, the selected ones brighter
        vierkant::LambdaVisitor path_visitor;
        path_visitor.traverse(*m_scene->root(), [&](vierkant::Object3D &obj) -> bool {
            if(!obj.enabled || (obj.layers & vierkant::LAYER_EDITOR)) { return false; }

            const bool selected = selected_objects.contains(obj.shared_from_this());
            constexpr glm::vec4 dimmed = {1.f, 1.f, 1.f, .4f};

            const auto *path_cmp = obj.get_component_ptr<vierkant::path_component_t>();
            if(path_cmp && (m_settings.helper_flags & HELPER_PATHS))
            {
                constexpr glm::vec4 path_color = {1.f, .8f, .2f, 1.f};
                m_draw_context.draw_lines(m_renderer_overlay, path_line_list(vierkant::baked_path(*path_cmp)),
                                          selected ? path_color : path_color * dimmed,
                                          view_transform * obj.global_transform(), cam_projection);
            }
            if((m_settings.helper_flags & HELPER_DECALS) && obj.has_component<vierkant::decal_component_t>())
            {
                constexpr glm::vec4 decal_color = {.3f, .8f, 1.f, 1.f};
                m_draw_context.draw_lines(m_renderer_overlay, decal_box_lines(),
                                          selected ? decal_color : decal_color * dimmed,
                                          view_transform * obj.global_transform(), cam_projection);
            }
            const auto *light_cmp = obj.get_component_ptr<vierkant::lightsource_component_t>();
            const auto *light = light_cmp ? m_scene->asset_provider()->light(light_cmp->light_id) : nullptr;
            if(light && (m_settings.helper_flags & HELPER_LIGHTS))
            {
                // scale has no effect on lights
                auto transform = obj.global_transform();
                transform.scale = glm::vec3(1.f);
                const auto modelview = view_transform * transform;

                // light-color at full brightness
                const float max_color = std::max({light->color.x, light->color.y, light->color.z});
                const glm::vec4 color = max_color > 0.f ? glm::vec4(light->color / max_color, 1.f) : glm::vec4(1.f);

                constexpr float length_px = 80.f;
                m_draw_context.draw_lines(
                        m_renderer_overlay,
                        light_line_list(*light, world_length(modelview.translation, length_px), selected),
                        selected ? color : color * dimmed, modelview, cam_projection);
            }

            // the render-camera is the view itself
            if((m_settings.helper_flags & HELPER_CAMERAS) && &obj != m_render_camera.get() &&
               obj.has_component<vierkant::camera_component_t>())
            {
                // scale has no effect on cameras
                auto transform = obj.global_transform();
                transform.scale = glm::vec3(1.f);
                const auto modelview = view_transform * transform;

                constexpr glm::vec4 camera_color = {.8f, .6f, 1.f, 1.f};
                constexpr float length_px = 80.f;
                m_draw_context.draw_lines(
                        m_renderer_overlay,
                        camera_line_list(obj, world_length(modelview.translation, length_px), selected),
                        selected ? camera_color : camera_color * dimmed, modelview, cam_projection);
            }
            return true;
        });

        if(m_settings.helper_flags & HELPER_GRID)
        {
            const auto &cam_cmp = m_render_camera->get_component<vierkant::camera_component_t>();
            bool is_ortho = cam_cmp.projection == vierkant::camera_component_t::ORTHO;

            m_draw_context.draw_grid(m_renderer_overlay, glm::vec4(glm::vec3(0.8f), 1.f), 1.f, 1.f, is_ortho, true,
                                     view_transform, cam_projection);
        }

        if(m_selection_area)
        {
            m_draw_context.draw_rect(m_renderer_overlay, *m_selection_area, glm::vec4(.3f, 0.25f, .8f, 0.3f));
        }
        return m_renderer_overlay.render(framebuffer);
    };

    auto render_gui = [this, &framebuffer]() -> VkCommandBuffer {
        m_gui_context.draw_gui(m_renderer_gui);
        return m_renderer_gui.render(framebuffer);
    };

    vierkant::window_delegate_t::draw_result_t ret;

    // submit and wait for all command-creation tasks to complete
    auto scene_future = background_queue().post<crocore::ThreadPoolClassic::Priority::High>(render_scene);
    std::vector<std::future<VkCommandBuffer>> cmd_futures;
    cmd_futures.push_back(background_queue().post<crocore::ThreadPoolClassic::Priority::High>(render_scene_overlays));
    if(m_settings.draw_ui)
    {
        cmd_futures.push_back(background_queue().post<crocore::ThreadPoolClassic::Priority::High>(render_gui));
    }
    crocore::wait_all(cmd_futures);

    // get values from completed futures
    if(VkCommandBuffer commandbuffer = scene_future.get()) { ret.scene_command_buffers.push_back(commandbuffer); }
    for(auto &f: cmd_futures)
    {
        if(VkCommandBuffer commandbuffer = f.get()) { ret.command_buffers.push_back(commandbuffer); }
    }

    // get semaphore infos
    ret.semaphore_infos = std::move(semaphore_infos);
    return ret;
}

vierkant::semaphore_submit_info_t VierkantEd::generate_overlay(VierkantEd::overlay_assets_t &overlay_asset,
                                                               const vierkant::ImagePtr &id_img)
{
    constexpr uint64_t overlay_semaphore_done = 1;
    overlay_asset.semaphore.wait(overlay_asset.semaphore_value);
    overlay_asset.semaphore_value += overlay_semaphore_done;

    overlay_asset.command_buffer.begin(0);

    vierkant::object_overlay_params_t overlay_params = {};
    overlay_params.mode = m_settings.object_overlay_mode;
    overlay_params.commandbuffer = overlay_asset.command_buffer.handle();
    overlay_params.object_id_img = id_img;

    if(overlay_asset.indices_by_id_fn)
    {
        vierkant::LambdaVisitor visitor;

        for(auto &obj: m_selected_objects)
        {
            visitor.traverse(*obj, [&overlay_asset, &overlay_params](const auto &obj) -> bool {
                auto draw_indices = overlay_asset.indices_by_id_fn(obj.id());
                overlay_params.object_ids.insert(draw_indices.begin(), draw_indices.end());
                return true;
            });
        }
    }

    overlay_asset.overlay = vierkant::object_overlay(overlay_asset.object_overlay_context, overlay_params);

    vierkant::semaphore_submit_info_t overlay_signal_info = {};
    overlay_signal_info.semaphore = overlay_asset.semaphore.handle();
    overlay_signal_info.signal_value = overlay_asset.semaphore_value + overlay_semaphore_done;
    overlay_signal_info.signal_stage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    overlay_asset.command_buffer.submit(m_queue_render, false, VK_NULL_HANDLE, {overlay_signal_info});

    vierkant::semaphore_submit_info_t overlay_wait_info = {};
    overlay_wait_info.semaphore = overlay_asset.semaphore.handle();
    overlay_wait_info.wait_value = overlay_asset.semaphore_value + overlay_semaphore_done;
    overlay_wait_info.wait_stage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    m_object_id_image = id_img;
    return overlay_wait_info;
}

void VierkantEd::init_logger()
{
    spdlog::set_level(m_settings.log_level);

    // create logger for renderers
    constexpr char pbr_logger_name[] = "pbr_deferred";
    _loggers[pbr_logger_name] = spdlog::stdout_color_mt(pbr_logger_name);
    _loggers[spdlog::default_logger()->name()] = spdlog::default_logger();

    std::shared_ptr<spdlog::sinks::basic_file_sink_mt> file_sink;
    if(!m_settings.log_file.empty())
    {
        try
        {
            file_sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(m_settings.log_file);
        } catch(spdlog::spdlog_ex &e)
        {
            spdlog::error("could not open log-file: {} -> {}", m_settings.log_file, e.what());
        }
    }

    const auto scroll_log_sink = std::make_shared<delegate_sink_t>();
    scroll_log_sink->log_delegates[name()] = [this](const std::string &msg, spdlog::level::level_enum log_level,
                                                    const std::string & /*logger_name*/) {
        std::unique_lock lock(m_log_queue_mutex);
        m_log_queue.emplace_back(msg, log_level);
        while(m_log_queue.size() > m_max_log_queue_size) { m_log_queue.pop_front(); }
    };
    for(const auto &logger: _loggers | std::views::values)
    {
        logger->sinks().push_back(scroll_log_sink);
        if(file_sink) { logger->sinks().push_back(file_sink); }
    }
}

int main(const int argc, char *argv[])
{
    crocore::Application::create_info_t create_info = {};
    create_info.arguments = {argv, argv + argc};
    create_info.num_background_threads = std::max<uint32_t>(1, std::thread::hardware_concurrency() - 1);

    auto app = std::make_shared<VierkantEd>(create_info);
    if(app->parse_override_settings(argc, argv)) { return app->run(); }
    return EXIT_FAILURE;
}