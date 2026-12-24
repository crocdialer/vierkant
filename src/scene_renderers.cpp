#include <fstream>

#include <spdlog/spdlog.h>

#include <serialization/components.hpp>
#include <serialization/optional_nvp_json.hpp>
#include <vierkant/cubemap_utils.hpp>
#include <vierkant/project.hpp>
#include <vierkant/scene_renderers.hpp>

namespace vierkant
{

template<class Archive>
void serialize(Archive &archive, render_settings_t &settings)
{
    archive(cereal::make_nvp("path_tracing", settings.path_tracing),
            cereal::make_nvp("path_tracer", settings.path_tracer),
            cereal::make_nvp("pbr_deferred", settings.pbr_deferred), cereal::make_nvp("display", settings.display));
}

bool save_render_settings(const render_settings_t &settings, const std::filesystem::path &path)
{
    std::ofstream file_stream(path);
    if(file_stream)
    {
        // the archive's destructor completes the JSON-document
        cereal::JSONOutputArchive archive(file_stream);
        archive(cereal::make_nvp("render_settings", settings));
    }
    file_stream.close();

    if(!file_stream) { spdlog::error("could not write render-settings: {}", path.string()); }
    return static_cast<bool>(file_stream);
}

std::optional<render_settings_t> load_render_settings(const std::filesystem::path &path)
{
    std::ifstream file_stream(path);
    if(!file_stream) { return {}; }

    try
    {
        render_settings_t settings;
        cereal::JSONInputArchive archive(file_stream);
        archive(cereal::make_nvp("render_settings", settings));
        return settings;
    } catch(const std::exception &e)
    {
        spdlog::error("could not parse render-settings '{}': {}", path.string(), e.what());
        return {};
    }
}

scene_renderers_t create_scene_renderers(const create_scene_renderers_params_t &params)
{
    scene_renderers_t ret;

    vierkant::PBRDeferred::create_info_t pbr_info = {};
    pbr_info.queue = params.queue;
    pbr_info.num_frames_in_flight = params.num_frames_in_flight;
    pbr_info.hdr_format = params.hdr_format;
    pbr_info.pipeline_cache = params.pipeline_cache;
    pbr_info.settings = params.settings.pbr_deferred;
    pbr_info.settings.use_ray_queries &= params.features.ray_queries;
    pbr_info.logger_name = params.pbr_logger_name;

    // the convolutions render into this format, block-compressed formats are not renderable
    constexpr VkFormat environment_format = VK_FORMAT_R16G16B16A16_SFLOAT;
    pbr_info.conv_lambert = vierkant::create_convolution_lambert(
            params.device, params.environment, vierkant::environment_lambert_size, environment_format, params.queue);
    pbr_info.conv_ggx = vierkant::create_convolution_ggx(params.device, params.environment, params.environment->width(),
                                                         environment_format, params.queue);
    pbr_info.conv_lambert->transition_layout(VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, VK_NULL_HANDLE);
    pbr_info.conv_ggx->transition_layout(VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, VK_NULL_HANDLE);
    ret.pbr_deferred = vierkant::PBRDeferred::create(params.device, pbr_info);

    // the path-tracer's shaders require both
    if(params.features.raytracing_pipeline && params.features.ray_queries)
    {
        vierkant::PBRPathTracer::create_info_t path_tracer_info = {};
        path_tracer_info.queue = params.queue;
        path_tracer_info.num_frames_in_flight = params.num_frames_in_flight;
        path_tracer_info.pipeline_cache = params.pipeline_cache;
        path_tracer_info.settings = params.settings.path_tracer;
        path_tracer_info.settings.omm_cache = params.omm_cache;
        ret.path_tracer = vierkant::PBRPathTracer::create(params.device, path_tracer_info);
    }
    return ret;
}

}// namespace vierkant
