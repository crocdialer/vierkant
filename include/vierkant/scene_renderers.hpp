#pragma once

#include <filesystem>
#include <optional>
#include <string>

#include <vierkant/DisplayOutput.hpp>
#include <vierkant/PBRDeferred.hpp>
#include <vierkant/PBRPathTracer.hpp>
#include <vierkant/device_features.hpp>

namespace vierkant
{

//! everything that shapes the rendered image. can be stored as file, e.g. for presets.
struct render_settings_t
{
    //! use the path-tracer, if available
    bool path_tracing = false;

    //! 'omm_cache' is not stored
    vierkant::PBRPathTracer::settings_t path_tracer = {};

    vierkant::PBRDeferred::settings_t pbr_deferred = {};

    vierkant::DisplayOutput::settings_t display = {};
};

//! writes render-settings as JSON-file. logs an error and returns false on failure.
bool save_render_settings(const render_settings_t &settings, const std::filesystem::path &path);

//! reads render-settings from a JSON-file. returns nothing if the file is missing, or can not be parsed (logs an error).
std::optional<render_settings_t> load_render_settings(const std::filesystem::path &path);

struct scene_renderers_t
{
    vierkant::PBRDeferredPtr pbr_deferred;

    //! empty, if the device lacks support
    vierkant::PBRPathTracerPtr path_tracer;
};

struct create_scene_renderers_params_t
{
    vierkant::DevicePtr device;
    vierkant::PipelineCachePtr pipeline_cache;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t num_frames_in_flight = 1;

    //! format for HDR render-targets
    VkFormat hdr_format = VK_FORMAT_R16G16B16A16_SFLOAT;

    //! features the device was created with
    device_features_t features = {};

    render_settings_t settings = {};

    //! environment-cubemap, convolved for the rasterizer
    vierkant::ImagePtr environment;

    //! optional, non-owning cache of opacity-micromaps, see 'SceneLoader::omm_cache'
    const vierkant::model::mesh_omm_cache_t *omm_cache = nullptr;

    //! optional logger for the rasterizer, has to be registered with spdlog
    std::string pbr_logger_name;
};

//! creates the rasterizer and, if supported, the path-tracer.
scene_renderers_t create_scene_renderers(const create_scene_renderers_params_t &params);

}// namespace vierkant
