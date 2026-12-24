//
// Created by crocdialer on 11/20/20.
//

#pragma once

//! serializers for engine components and renderer/window settings - the vierkant types that an
//! application's own documents embed. the asset-bundle on-disk format lives in bundle_format.hpp.
//!
//! cereal is an implementation detail of vierkant and is never shipped, so this lives under src/
//! rather than include/. in-tree consumers reach it the way tests/ reach the platform backends:
//! by putting src/ on their include-path.

#include <cereal/cereal.hpp>
#include <cereal/types/map.hpp>     // material_t::texture_data
#include <cereal/types/optional.hpp>// std::optional members + make_optional_nvp
#include <cereal/types/vector.hpp>  // crocore::set_lru is archived as a vector

#include "glm_cereal.hpp"
#include "optional_nvp_cereal.hpp"

#include <crocore/NamedId.hpp>
#include <crocore/set_lru.hpp>

#include <vierkant/CameraControl.hpp>
#include <vierkant/Material.hpp>
#include <vierkant/Mesh.hpp>
#include <vierkant/PBRDeferred.hpp>
#include <vierkant/PBRPathTracer.hpp>
#include <vierkant/Scene.hpp>
#include <vierkant/Window.hpp>
#include <vierkant/camera_params.hpp>
#include <vierkant/decal.hpp>
#include <vierkant/punctual_light.hpp>
#include <vierkant/transform.hpp>

namespace crocore
{

template<class Archive, class T>
std::string save_minimal(Archive const &, const crocore::NamedUUID<T> &named_id)
{ return named_id.str(); }

template<class Archive, class T>
void load_minimal(Archive const &, crocore::NamedUUID<T> &named_id, const std::string &uuid_str)
{ named_id = crocore::NamedUUID<T>::from_string(uuid_str); }
template<class Archive, class T>
void serialize(Archive &archive, crocore::set_lru<T> &set_lru)
{
    std::vector<T> array(set_lru.begin(), set_lru.end());
    archive(array);
    set_lru = {array.begin(), array.end()};
}

}// namespace crocore

namespace vierkant
{

template<class Archive, class T>
void serialize(Archive &archive, vierkant::transform_t_<T> &t)
{
    archive(cereal::make_nvp("translation", t.translation), cereal::make_nvp("rotation", t.rotation),
            cereal::make_nvp("scale", t.scale));
}

template<class Archive>
void serialize(Archive &archive, vierkant::texture_data_t &tex_data)
{
    archive(cereal::make_nvp("texture_id", tex_data.texture_id), cereal::make_nvp("sampler_id", tex_data.sampler_id),
            cereal::make_optional_nvp("texture_transform", tex_data.texture_transform));
}

template<class Archive>
void serialize(Archive &archive, vierkant::material_t &material)
{
    // fields use make_optional_nvp so authored scene-JSON tolerates future field add/remove
    // (missing key -> default). the binary model-bundle path reuses this same function; cereal's
    // binary NVP handler matches OptionalNameValuePair via its NameValuePair base and serializes
    // positionally, so field-order (unchanged) is all that matters there.
    archive(cereal::make_nvp("id", material.id), cereal::make_optional_nvp("name", material.name),
            cereal::make_optional_nvp("base_color", material.base_color, glm::vec4(1.f)),
            cereal::make_optional_nvp("emission", material.emission, glm::vec3(0.f)),
            cereal::make_optional_nvp("emissive_strength", material.emissive_strength, 1.f),
            cereal::make_optional_nvp("roughness", material.roughness, 1.f),
            cereal::make_optional_nvp("metalness", material.metalness, 0.f),
            cereal::make_optional_nvp("occlusion", material.occlusion, 1.f),
            cereal::make_optional_nvp("null_surface", material.null_surface, false),
            cereal::make_optional_nvp("twosided", material.twosided, false),
            cereal::make_optional_nvp("ior", material.ior, 1.5f),
            cereal::make_optional_nvp("dispersion", material.dispersion, 0.f),
            cereal::make_optional_nvp("attenuation_color", material.attenuation_color, glm::vec3(1.f)),
            cereal::make_optional_nvp("transmission", material.transmission, 0.f),
            cereal::make_optional_nvp("attenuation_distance", material.attenuation_distance,
                                      std::numeric_limits<float>::infinity()),
            cereal::make_optional_nvp("phase_asymmetry_g", material.phase_asymmetry_g, 0.f),
            cereal::make_optional_nvp("scatter_factor", material.scatter_factor, 0.f),
            cereal::make_optional_nvp("scatter_color", material.scatter_color, glm::vec3(1.f)),
            cereal::make_optional_nvp("diffuse_transmission", material.diffuse_transmission, 0.f),
            cereal::make_optional_nvp("diffuse_transmission_color", material.diffuse_transmission_color,
                                      glm::vec3(1.f)),
            cereal::make_optional_nvp("thickness", material.thickness, 1.f),
            cereal::make_optional_nvp("blend_mode", material.blend_mode, vierkant::BlendMode::Opaque),
            cereal::make_optional_nvp("alpha_cutoff", material.alpha_cutoff, 0.5f),
            cereal::make_optional_nvp("specular_factor", material.specular_factor, 1.f),
            cereal::make_optional_nvp("specular_color", material.specular_color, glm::vec3(1.f)),
            cereal::make_optional_nvp("clearcoat_factor", material.clearcoat_factor, 0.f),
            cereal::make_optional_nvp("clearcoat_roughness_factor", material.clearcoat_roughness_factor, 0.f),
            cereal::make_optional_nvp("sheen_color", material.sheen_color, glm::vec3(0.f)),
            cereal::make_optional_nvp("sheen_roughness", material.sheen_roughness, 0.f),
            cereal::make_optional_nvp("iridescence_factor", material.iridescence_factor, 0.f),
            cereal::make_optional_nvp("iridescence_ior", material.iridescence_ior, 1.3f),
            cereal::make_optional_nvp("iridescence_thickness_range", material.iridescence_thickness_range,
                                      glm::vec2(100.f, 400.f)),
            cereal::make_optional_nvp("texture_data", material.texture_data));
}

template<class Archive>
void serialize(Archive &archive, vierkant::texture_sampler_t &state)
{
    archive(cereal::make_nvp("min_filter", state.min_filter), cereal::make_nvp("mag_filter", state.mag_filter),
            cereal::make_nvp("address_mode_u", state.address_mode_u),
            cereal::make_nvp("address_mode_v", state.address_mode_v), cereal::make_nvp("transform", state.transform));
}

template<class Archive>
void serialize(Archive &archive, vierkant::mesh_buffer_params_t &params)
{
    archive(cereal::make_nvp("remap_indices", params.remap_indices),
            cereal::make_nvp("optimize_vertex_cache", params.optimize_vertex_cache),
            cereal::make_nvp("generate_lods", params.generate_lods),
            cereal::make_nvp("max_num_lods", params.max_num_lods),
            cereal::make_nvp("lod_shrink_factor", params.lod_shrink_factor),
            cereal::make_nvp("lod_target_error", params.lod_target_error),
            cereal::make_nvp("generate_meshlets", params.generate_meshlets),
            cereal::make_nvp("use_vertex_colors", params.use_vertex_colors),
            cereal::make_nvp("pack_vertices", params.pack_vertices),
            cereal::make_nvp("meshlet_max_vertices", params.meshlet_max_vertices),
            cereal::make_nvp("meshlet_max_triangles", params.meshlet_max_triangles),
            cereal::make_nvp("meshlet_cone_weight", params.meshlet_cone_weight));
}

template<class Archive>
void serialize(Archive &archive, vierkant::Window::create_info_t &createInfo)
{
    archive(cereal::make_nvp("size", createInfo.size), cereal::make_nvp("position", createInfo.position),
            cereal::make_nvp("fullscreen", createInfo.fullscreen), cereal::make_nvp("vsync", createInfo.vsync),
            cereal::make_optional_nvp("color_mode", createInfo.color_mode),
            cereal::make_optional_nvp("joysticks", createInfo.joysticks, true),
            cereal::make_nvp("monitor_index", createInfo.monitor_index),
            cereal::make_nvp("sample_count", createInfo.sample_count), cereal::make_nvp("title", createInfo.title));
}

template<class Archive>
void serialize(Archive &archive, vierkant::DisplayOutput::settings_t &settings)
{
    archive(cereal::make_nvp("exposure", settings.exposure), cereal::make_nvp("gamma", settings.gamma),
            cereal::make_nvp("peak_nits", settings.peak_nits),
            cereal::make_nvp("paper_white_nits", settings.paper_white_nits));
}

template<class Archive>
void serialize(Archive &archive, vierkant::PBRDeferred::settings_t &render_settings)
{
    archive(cereal::make_nvp("resolution", render_settings.resolution),
            cereal::make_nvp("output_resolution", render_settings.output_resolution),
            cereal::make_nvp("disable_material", render_settings.disable_material),
            cereal::make_nvp("debug_draw_flags", render_settings.debug_draw_flags),
            cereal::make_nvp("frustum_culling", render_settings.frustum_culling),
            cereal::make_nvp("occlusion_culling", render_settings.occlusion_culling),
            cereal::make_nvp("enable_lod", render_settings.enable_lod),
            cereal::make_nvp("indirect_draw", render_settings.indirect_draw),
            cereal::make_nvp("use_meshlet_pipeline", render_settings.use_meshlet_pipeline),
            cereal::make_nvp("use_ray_queries", render_settings.use_ray_queries),
            cereal::make_nvp("tesselation", render_settings.tesselation),
            cereal::make_nvp("wireframe", render_settings.wireframe),
            cereal::make_nvp("draw_skybox", render_settings.draw_skybox),
            cereal::make_nvp("use_taa", render_settings.use_taa),
            cereal::make_nvp("use_fxaa", render_settings.use_fxaa),
            cereal::make_nvp("ambient_occlusion", render_settings.ambient_occlusion),
            cereal::make_nvp("max_ao_distance", render_settings.max_ao_distance),
            cereal::make_nvp("bloom", render_settings.bloom),
            cereal::make_nvp("depth_of_field", render_settings.depth_of_field),
            cereal::make_nvp("use_dof_focus_overlay", render_settings.use_dof_focus_overlay),
            cereal::make_optional_nvp("motionblur", render_settings.motionblur),
            cereal::make_optional_nvp("motionblur_gain", render_settings.motionblur_gain));
}

template<class Archive>
void serialize(Archive &archive, vierkant::medium_params_t &medium)
{
    archive(cereal::make_nvp("attenuation_color", medium.attenuation_color),
            cereal::make_nvp("attenuation_distance", medium.attenuation_distance),
            cereal::make_nvp("scatter_factor", medium.scatter_factor),
            cereal::make_nvp("scatter_color", medium.scatter_color),
            cereal::make_nvp("phase_asymmetry_g", medium.phase_asymmetry_g), cereal::make_nvp("ior", medium.ior));
}

template<class Archive>
void serialize(Archive &archive, vierkant::sunlight_params_t &sunlight)
{
    archive(cereal::make_nvp("color", sunlight.color), cereal::make_nvp("intensity", sunlight.intensity),
            cereal::make_nvp("spherical_coords", sunlight.spherical_coords),
            cereal::make_nvp("angular_size", sunlight.angular_size));
}

template<class Archive>
void serialize(Archive &archive, vierkant::PBRPathTracer::settings_t &render_settings)
{
    archive(cereal::make_nvp("resolution", render_settings.resolution),
            cereal::make_nvp("max num batches", render_settings.max_num_batches),
            cereal::make_nvp("num_samples", render_settings.num_samples),
            cereal::make_nvp("max_trace_depth", render_settings.max_trace_depth),
            cereal::make_nvp("max_path_beta", render_settings.max_path_beta),
            cereal::make_nvp("suspend_trace_when_done", render_settings.suspend_trace_when_done),
            cereal::make_nvp("disable_material", render_settings.disable_material),
            cereal::make_nvp("draw_skybox", render_settings.draw_skybox),
            cereal::make_nvp("compaction", render_settings.compaction),
            cereal::make_nvp("use_denoiser", render_settings.denoising),
            cereal::make_nvp("bloom", render_settings.bloom),
            cereal::make_nvp("depth_of_field", render_settings.depth_of_field),
            cereal::make_optional_nvp("suppress_reset", render_settings.suppress_reset),
            cereal::make_optional_nvp("camera_medium", render_settings.camera_medium),
            cereal::make_optional_nvp("sunlight_params", render_settings.sunlight_params),
            cereal::make_optional_nvp("mis_mode", render_settings.mis_mode),
            cereal::make_optional_nvp("max_accumulation_drift", render_settings.max_accumulation_drift),
            cereal::make_optional_nvp("light_selection_uniform_mix",
                                      render_settings.light_selection_uniform_mix),
            cereal::make_optional_nvp("rr_threshold", render_settings.rr_threshold),
            cereal::make_optional_nvp("nee_beta_scale", render_settings.nee_beta_scale),
            cereal::make_optional_nvp("debug_variance", render_settings.debug_variance));
}

template<class Archive>
void serialize(Archive &archive, vierkant::ortho_camera_params_t &cam)
{
    archive(cereal::make_nvp("left", cam.left), cereal::make_nvp("right", cam.right),
            cereal::make_nvp("bottom", cam.bottom), cereal::make_nvp("top", cam.top),
            cereal::make_nvp("near", cam.near_), cereal::make_nvp("far", cam.far_));
}

template<class Archive>
void serialize(Archive &archive, vierkant::physical_camera_params_t &params)
{
    archive(cereal::make_nvp("focal_length", params.focal_length),
            cereal::make_nvp("sensor_width", params.sensor_width),
            cereal::make_nvp("clipping_distances", params.clipping_distances),
            cereal::make_nvp("focal_distance", params.focal_distance), cereal::make_nvp("fstop", params.fstop));
}

template<class Archive>
void serialize(Archive &archive, vierkant::camera_component_t &c)
{
    archive(cereal::make_nvp("projection", c.projection), cereal::make_nvp("physical", c.physical),
            cereal::make_optional_nvp("ortho", c.ortho));
}

template<class Archive>
void serialize(Archive &archive, vierkant::lightsource_t &light)
{
    archive(cereal::make_nvp("id", light.id), cereal::make_nvp("name", light.name),
            cereal::make_nvp("type", light.type), cereal::make_nvp("color", light.color),
            cereal::make_nvp("intensity", light.intensity), cereal::make_nvp("range", light.range),
            cereal::make_nvp("inner_cone_angle", light.inner_cone_angle),
            cereal::make_nvp("outer_cone_angle", light.outer_cone_angle),
            cereal::make_optional_nvp("size", light.size, glm::vec2(1.f)),
            cereal::make_optional_nvp("cookie", light.cookie));
}

template<class Archive>
void serialize(Archive &archive, vierkant::lightsource_component_t &light_cmp)
{
    archive(cereal::make_nvp("light_id", light_cmp.light_id));
}

template<class Archive>
void serialize(Archive &archive, vierkant::decal_component_t &decal_cmp)
{
    archive(cereal::make_nvp("material", decal_cmp.material),
            cereal::make_optional_nvp("channels", decal_cmp.channels, vierkant::DECAL_CHANNELS_ALL),
            cereal::make_optional_nvp("albedo_mix", decal_cmp.albedo_mix, 1.f),
            cereal::make_optional_nvp("normal_fade", decal_cmp.normal_fade, 0.f),
            cereal::make_optional_nvp("upper_fade", decal_cmp.upper_fade, .3f),
            cereal::make_optional_nvp("lower_fade", decal_cmp.lower_fade, .3f),
            cereal::make_optional_nvp("sort_order", decal_cmp.sort_order, 0));
}

template<class Archive>
void serialize(Archive &archive, vierkant::lifetime_component_t &lifetime_cmp)
{
    archive(cereal::make_nvp("remaining", lifetime_cmp.remaining));
}

template<class Archive>
std::string save_minimal(Archive const &, const vierkant::id_component_t &id_cmp)
{ return id_cmp.id.str(); }

template<class Archive>
void load_minimal(Archive const &, vierkant::id_component_t &id_cmp, const std::string &uuid_str)
{ id_cmp.id = vierkant::ObjectId::from_string(uuid_str); }

template<class Archive>
void serialize(Archive &archive, vierkant::look_at_component_t &look_at_cmp)
{
    archive(cereal::make_optional_nvp("target", look_at_cmp.target, vierkant::ObjectId::nil()),
            cereal::make_optional_nvp("point", look_at_cmp.point),
            cereal::make_optional_nvp("up", look_at_cmp.up, glm::vec3(0.f, 1.f, 0.f)),
            cereal::make_optional_nvp("auto_focus", look_at_cmp.auto_focus));
}

template<class Archive>
void serialize(Archive &archive, vierkant::curve_point_t &point)
{
    archive(cereal::make_nvp("position", point.position), cereal::make_optional_nvp("in_handle", point.in_handle),
            cereal::make_optional_nvp("out_handle", point.out_handle),
            cereal::make_optional_nvp("auto_handles", point.auto_handles, true));
}

template<class Archive>
void serialize(Archive &archive, vierkant::path_component_t &path_cmp)
{
    archive(cereal::make_nvp("points", path_cmp.curve.points),
            cereal::make_optional_nvp("closed", path_cmp.curve.closed));
}

template<class Archive>
void serialize(Archive &archive, vierkant::follow_path_component_t &follow_cmp)
{
    archive(cereal::make_optional_nvp("path", follow_cmp.path, vierkant::ObjectId::nil()),
            cereal::make_optional_nvp("duration", follow_cmp.duration, 10.f),
            cereal::make_optional_nvp("ease_in", follow_cmp.ease_in),
            cereal::make_optional_nvp("ease_out", follow_cmp.ease_out),
            cereal::make_optional_nvp("current_time", follow_cmp.current_time),
            cereal::make_optional_nvp("playing", follow_cmp.playing, true),
            cereal::make_optional_nvp("loop", follow_cmp.loop), cereal::make_optional_nvp("orient", follow_cmp.orient));
}

template<class Archive>
void serialize(Archive &archive, vierkant::emitter_component_t &emitter_cmp)
{
    archive(cereal::make_nvp("rate", emitter_cmp.rate), cereal::make_nvp("burst", emitter_cmp.burst),
            cereal::make_nvp("extents", emitter_cmp.extents), cereal::make_nvp("seed", emitter_cmp.seed),
            cereal::make_optional_nvp("lifetime", emitter_cmp.lifetime),
            cereal::make_optional_nvp("speed", emitter_cmp.speed),
            cereal::make_optional_nvp("direction", emitter_cmp.direction, glm::vec3(0.f, 1.f, 0.f)),
            cereal::make_optional_nvp("cone_angle", emitter_cmp.cone_angle),
            cereal::make_optional_nvp("angular_speed", emitter_cmp.angular_speed));
}

template<class Archive>
void serialize(Archive &archive, vierkant::CameraControl &camera_control)
{
    archive(cereal::make_nvp("enabled", camera_control.enabled),
            cereal::make_nvp("mouse_sensitivity", camera_control.mouse_sensitivity),
            cereal::make_optional_nvp("mouse_wheel_sensitivity", camera_control.mouse_wheel_sensitivity,
                                      glm::vec2(1.f)),
            cereal::make_optional_nvp("joystick_sensitivity", camera_control.joystick_sensitivity, glm::vec2(1.f)));
}

template<class Archive>
void serialize(Archive &archive, vierkant::FlyCamera &fly_camera)
{
    archive(cereal::base_class<vierkant::CameraControl>(&fly_camera), cereal::make_nvp("position", fly_camera.position),
            cereal::make_nvp("spherical_coords", fly_camera.spherical_coords),
            cereal::make_nvp("move_speed", fly_camera.move_speed));
}

template<class Archive>
void serialize(Archive &archive, vierkant::OrbitCamera &orbit_camera)
{
    archive(cereal::base_class<vierkant::CameraControl>(&orbit_camera),
            cereal::make_nvp("spherical_coords", orbit_camera.spherical_coords),
            cereal::make_nvp("distance", orbit_camera.distance), cereal::make_nvp("look_at", orbit_camera.look_at));
}
}// namespace vierkant
