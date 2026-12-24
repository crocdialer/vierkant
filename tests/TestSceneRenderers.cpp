#include <algorithm>
#include <fstream>
#include <random>

#include "test_context.hpp"

#include <vierkant/cubemap_utils.hpp>
#include <vierkant/scene_renderers.hpp>
#include <vierkant/vierkant.hpp>

namespace
{

bool contains(const std::vector<const char *> &extensions, const std::string_view name)
{
    return std::ranges::any_of(extensions, [name](const char *ext) { return name == ext; });
}

//! a device with exactly the provided features, counts validation-errors
struct feature_context_t
{
    vierkant::Instance instance;
    vierkant::DevicePtr device;
    vierkant::device_features_t features;
    size_t num_errors = 0;

    explicit feature_context_t(const vierkant::device_features_t &wanted)
    {
        vierkant::Instance::create_info_t instance_info = {};
        instance_info.use_validation_layers = true;
        instance = vierkant::Instance(instance_info);
        instance.set_debug_fn([this](VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                                     const VkDebugUtilsMessengerCallbackDataEXT *data) {
            num_errors++;
            std::cerr << data->pMessage << "\n";
        });

        vierkant::Device::create_info_t device_info = {};
        device_info.instance = instance.handle();
        device_info.physical_device = vierkant::select_physical_device(instance);
        device_info.use_validation = true;
        features = vierkant::supported_features(device_info.physical_device, wanted);
        device_info.extensions = vierkant::required_extensions(features);
        device = vierkant::Device::create(device_info);
    }
};

//! a few frames of a box, with every available renderer
void render_frames(const feature_context_t &context)
{
    constexpr uint32_t width = 160, height = 90;
    const auto &device = context.device;

    vierkant::Mesh::entry_create_info_t entry_info = {};
    entry_info.geometry = vierkant::Geometry::Box();
    vierkant::Mesh::create_info_t mesh_info = {};
    mesh_info.buffer_usage_flags = vierkant::mesh_buffer_flags(context.features);
    auto mesh = vierkant::Mesh::create_with_entries(device, {entry_info}, mesh_info);

    auto scene = vierkant::Scene::create();
    auto cam = scene->create_object();
    cam->add_component<vierkant::camera_component_t>();
    vierkant::transform_t cam_transform = {};
    cam_transform.translation = {0.f, 0.f, 3.f};
    cam->set_transform(cam_transform);
    scene->add_object(scene->create_mesh_object({mesh}));
    scene->set_environment(
            vierkant::cubemap_neutral_environment(device, 64, device->queue(), true, VK_FORMAT_R16G16B16A16_SFLOAT));

    vierkant::create_scene_renderers_params_t params = {};
    params.device = device;
    params.pipeline_cache = vierkant::PipelineCache::create(device);
    params.queue = device->queue();
    params.num_frames_in_flight = 2;
    params.features = context.features;
    params.environment = scene->environment();
    params.settings.path_tracer.resolution = {width, height};
    params.settings.pbr_deferred.resolution = params.settings.pbr_deferred.output_resolution = {width, height};

    // builds acceleration-structures, if ray-queries are available
    params.settings.pbr_deferred.ambient_occlusion = true;

    // indirect drawing copies into a buffer without TRANSFER_DST
    params.settings.pbr_deferred.indirect_draw = false;
    const auto renderers = vierkant::create_scene_renderers(params);
    ASSERT_TRUE(renderers.pbr_deferred);
    EXPECT_EQ(static_cast<bool>(renderers.path_tracer),
              context.features.ray_queries && context.features.raytracing_pipeline);

    vierkant::Rasterizer::create_info_t create_info = {};
    create_info.num_frames_in_flight = 2;
    create_info.viewport = {0.f, 0.f, float(width), float(height), 0.f, 1.f};
    create_info.pipeline_cache = params.pipeline_cache;

    vierkant::Framebuffer::create_info_t framebuffer_info = {};
    framebuffer_info.size = {width, height, 1};
    vierkant::Framebuffer framebuffer(device, framebuffer_info);

    for(const vierkant::SceneRendererPtr &scene_renderer:
        std::initializer_list<vierkant::SceneRendererPtr>{renderers.pbr_deferred, renderers.path_tracer})
    {
        if(!scene_renderer) { continue; }
        vierkant::Rasterizer renderer(device, create_info);

        for(uint32_t i = 0; i < 3; ++i)
        {
            auto result = scene_renderer->render_scene(renderer, scene, cam, vierkant::LAYER_ALL);
            framebuffer.submit({renderer.render(framebuffer)}, device->queue(), result.semaphore_infos);
            framebuffer.wait_fence();
        }
        device->wait_idle();
    }
}

}// namespace

TEST(DeviceFeatures, required_extensions)
{
    constexpr vierkant::device_features_t none = {false, false, false, false, false};
    EXPECT_TRUE(vierkant::required_extensions(none).empty());

    // acceleration-structures are required by ray-queries and by the raytracing-pipeline, but only listed once
    for(const auto &[ray_queries, pipeline]: {std::pair(true, false), std::pair(false, true), std::pair(true, true)})
    {
        auto features = none;
        features.ray_queries = ray_queries;
        features.raytracing_pipeline = pipeline;
        const auto extensions = vierkant::required_extensions(features);
        EXPECT_EQ(std::ranges::count_if(extensions,
                                        [](const std::string_view ext) {
                                            return ext == VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME;
                                        }),
                  1);
        EXPECT_EQ(contains(extensions, VK_KHR_RAY_QUERY_EXTENSION_NAME), ray_queries);
        EXPECT_EQ(contains(extensions, VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME), pipeline);
        EXPECT_TRUE(vierkant::mesh_buffer_flags(features) &
                    VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR);
    }
    EXPECT_FALSE(vierkant::mesh_buffer_flags(none) &
                 VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR);
}

TEST(DeviceFeatures, no_raytracing)
{
    // micromaps depend on acceleration-structures. they have to go too, or device-creation is invalid
    feature_context_t context({.ray_queries = false, .raytracing_pipeline = false});
    EXPECT_FALSE(context.features.opacity_micromaps);
    EXPECT_EQ(context.num_errors, 0);
}

TEST(SceneRenderers, settings_roundtrip)
{
    const auto dir =
            std::filesystem::temp_directory_path() / ("vierkant_test_" + std::to_string(std::random_device{}()));
    std::filesystem::create_directories(dir);
    const auto path = dir / "render_settings.json";
    EXPECT_FALSE(vierkant::load_render_settings(path));

    vierkant::model::mesh_omm_cache_t omm_cache;
    vierkant::render_settings_t settings = {};
    settings.path_tracing = true;
    settings.path_tracer.max_num_batches = 24;
    settings.path_tracer.suspend_trace_when_done = false;
    settings.path_tracer.camera_medium = vierkant::medium_params_t{.scatter_factor = 0.25f};
    settings.path_tracer.omm_cache = &omm_cache;
    settings.pbr_deferred.motionblur = false;
    settings.pbr_deferred.motionblur_gain = 0.5f;
    settings.display.exposure = 1.5f;
    ASSERT_TRUE(vierkant::save_render_settings(settings, path));

    const auto loaded = vierkant::load_render_settings(path);
    ASSERT_TRUE(loaded);
    EXPECT_TRUE(loaded->path_tracing);
    EXPECT_EQ(loaded->path_tracer.max_num_batches, 24);
    EXPECT_FALSE(loaded->path_tracer.suspend_trace_when_done);
    ASSERT_TRUE(loaded->path_tracer.camera_medium);
    EXPECT_EQ(loaded->path_tracer.camera_medium->scatter_factor, 0.25f);
    EXPECT_FALSE(loaded->path_tracer.omm_cache);
    EXPECT_FALSE(loaded->pbr_deferred.motionblur);
    EXPECT_EQ(loaded->pbr_deferred.motionblur_gain, 0.5f);
    EXPECT_EQ(loaded->display.exposure, 1.5f);

    // broken file, not writable
    std::ofstream(path) << "{ nope";
    EXPECT_FALSE(vierkant::load_render_settings(path));
    EXPECT_FALSE(vierkant::save_render_settings(settings, dir / "missing_dir" / "render_settings.json"));
    std::filesystem::remove_all(dir);
}

class SceneRenderersFeatures : public testing::TestWithParam<vierkant::device_features_t>
{
};

TEST_P(SceneRenderersFeatures, render)
{
    feature_context_t context(GetParam());
    if(context.features != GetParam()) { GTEST_SKIP() << "device lacks a feature"; }
    if(!vierkant::check_device_extension_support(context.device->physical_device(),
                                                 {VK_KHR_FRAGMENT_SHADER_BARYCENTRIC_EXTENSION_NAME}))
    {
        GTEST_SKIP() << "device lacks VK_KHR_fragment_shader_barycentric";
    }
    render_frames(context);
    EXPECT_EQ(context.num_errors, 0);
}

INSTANTIATE_TEST_SUITE_P(raytracing, SceneRenderersFeatures,
                         testing::Values(vierkant::device_features_t{.descriptor_heap = false},
                                         vierkant::device_features_t{.raytracing_pipeline = false,
                                                                     .descriptor_heap = false},
                                         vierkant::device_features_t{.ray_queries = false, .descriptor_heap = false}));
