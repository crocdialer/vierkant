#pragma once

#include <filesystem>
#include <optional>
#include <string>

#include <vierkant/bundle.hpp>

namespace vierkant
{

//! environment-cubemaps are baked into a renderable float-format, then stored block-compressed.
//! BC6H is 8x smaller than RGBA16F and, unlike B10G11R11, does not band on smooth sky-gradients.
constexpr VkFormat environment_storage_format = VK_FORMAT_BC6H_UFLOAT_BLOCK;

//! edge-length of the diffuse (lambert) environment-convolution
constexpr uint32_t environment_lambert_size = 128;

//! settings that shape baked assets. all of them are part of a cache-filename, so every application
//! using the same project has to agree on them.
struct bake_settings_t
{
    vierkant::mesh_buffer_params_t mesh_buffer_params = {.remap_indices = false,
                                                         .optimize_vertex_cache = true,
                                                         .generate_lods = false,
                                                         .generate_meshlets = false,
                                                         .pack_vertices = true};

    //! block-compress textures (BC7/BC5)
    bool compress_textures = false;

    //! bake opacity-micromaps (OMM) for alpha-masked geometry
    bool opacity_micromaps = false;

    //! parameters for OMM-baking, empty if disabled
    [[nodiscard]] std::optional<vierkant::model::omm_gen_params_t> omm_params() const;

    bool operator==(const bake_settings_t &other) const = default;
};

//! writes bake-settings as JSON-file. logs an error and returns false on failure.
bool save_bake_settings(const bake_settings_t &settings, const std::filesystem::path &path);

//! reads bake-settings from a JSON-file. returns nothing if the file is missing, or can not be parsed (logs an error).
std::optional<bake_settings_t> load_bake_settings(const std::filesystem::path &path);

//! file-keys and cache-layout of a project, all derived from its root-directory.
struct project_paths_t
{
    //! all asset-keys are stored relative to and resolved against this directory. expected absolute and canonical.
    std::filesystem::path root = std::filesystem::current_path();

    //! convert an on-disk path into a portable, root-relative asset-key (forward-slashes). paths
    //! outside the project-root are kept absolute and a warning is logged. this is the single string
    //! persisted in scene-data and fed to `from_name`. only apply to freshly-ingested filesystem paths.
    [[nodiscard]] std::string key(const std::filesystem::path &path) const;

    //! resolve an asset-key back to an openable path (relative keys join the project-root).
    [[nodiscard]] std::filesystem::path resolve(const std::string &key) const;

    //! cache-path for a baked model.
    [[nodiscard]] std::filesystem::path model_bundle(const std::string &model_key, const bake_settings_t &bake) const;

    //! cache-path for the textures of a scene.
    [[nodiscard]] std::filesystem::path material_bundle(const std::string &scene_key) const;

    //! cache-path for an imported image.
    [[nodiscard]] std::filesystem::path texture_bundle(const std::string &image_key, const bake_settings_t &bake,
                                                       vierkant::bcn::CompressionMode mode) const;

    //! cache-path for the cubemaps of an environment-map.
    [[nodiscard]] std::filesystem::path environment_bundle(const std::string &image_key) const;

    //! optional zip-archive, containing cached files.
    [[nodiscard]] std::filesystem::path zip_archive() const;

    //! the project's bake-settings, see 'load_bake_settings'.
    [[nodiscard]] std::filesystem::path bake_settings() const;
};

}// namespace vierkant
