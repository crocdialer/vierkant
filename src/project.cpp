#include <format>
#include <fstream>

#include <spdlog/spdlog.h>

#include <serialization/components.hpp>
#include <serialization/optional_nvp_json.hpp>
#include <vierkant/project.hpp>

namespace vierkant
{

constexpr char g_cache_path[] = "cache";
constexpr char g_model_store_path[] = "models";
constexpr char g_material_store_path[] = "materials";
constexpr char g_texture_store_path[] = "textures";
constexpr char g_environment_store_path[] = "environments";
constexpr char g_zip_path[] = "cache.zip";
constexpr char g_bake_settings_path[] = "project.json";

template<class Archive>
void serialize(Archive &archive, bake_settings_t &settings)
{
    archive(cereal::make_nvp("mesh_buffer_params", settings.mesh_buffer_params),
            cereal::make_nvp("compress_textures", settings.compress_textures),
            cereal::make_nvp("opacity_micromaps", settings.opacity_micromaps));
}

std::optional<vierkant::model::omm_gen_params_t> bake_settings_t::omm_params() const
{
    if(opacity_micromaps) { return vierkant::model::omm_gen_params_t{}; }
    return {};
}

bool save_bake_settings(const bake_settings_t &settings, const std::filesystem::path &path)
{
    std::ofstream file_stream(path);
    if(file_stream)
    {
        // the archive's destructor completes the JSON-document
        cereal::JSONOutputArchive archive(file_stream);
        archive(cereal::make_nvp("bake_settings", settings));
    }
    file_stream.close();

    if(!file_stream) { spdlog::error("could not write bake-settings: {}", path.string()); }
    return static_cast<bool>(file_stream);
}

std::optional<bake_settings_t> load_bake_settings(const std::filesystem::path &path)
{
    std::ifstream file_stream(path);
    if(!file_stream) { return {}; }

    try
    {
        bake_settings_t settings;
        cereal::JSONInputArchive archive(file_stream);
        archive(cereal::make_nvp("bake_settings", settings));
        return settings;
    } catch(const std::exception &e)
    {
        spdlog::error("could not parse bake-settings '{}': {}", path.string(), e.what());
        return {};
    }
}

std::string project_paths_t::key(const std::filesystem::path &path) const
{
    if(path.empty()) { return {}; }

    auto abs = std::filesystem::weakly_canonical(std::filesystem::absolute(path));

    // lexically under the root? -> portable, root-relative key. else keep absolute + warn.
    auto rel = abs.lexically_relative(root);
    if(!rel.empty() && *rel.begin() != "..") { return rel.generic_string(); }

    spdlog::warn("asset outside project-root, not portable: {}", abs.string());
    return abs.generic_string();
}

std::filesystem::path project_paths_t::resolve(const std::string &key) const
{
    std::filesystem::path k(key);
    return k.is_absolute() ? k : (root / k);
}

std::filesystem::path project_paths_t::model_bundle(const std::string &model_key, const bake_settings_t &bake) const
{
    return root / g_cache_path / g_model_store_path /
           vierkant::model_bundle_filename(model_key, bake.mesh_buffer_params, bake.compress_textures,
                                           bake.omm_params());
}

std::filesystem::path project_paths_t::material_bundle(const std::string &scene_key) const
{
    auto file_name = std::format("{}.{}", std::filesystem::path(scene_key).stem().string(), bundle_file_suffix);
    return root / g_cache_path / g_material_store_path / file_name;
}

std::filesystem::path project_paths_t::texture_bundle(const std::string &image_key, const bake_settings_t &bake,
                                                      vierkant::bcn::CompressionMode mode) const
{
    return root / g_cache_path / g_texture_store_path /
           vierkant::texture_bundle_filename(image_key, bake.compress_textures, mode);
}

std::filesystem::path project_paths_t::environment_bundle(const std::string &image_key) const
{
    return root / g_cache_path / g_environment_store_path /
           vierkant::environment_bundle_filename(image_key, environment_storage_format, environment_lambert_size);
}

std::filesystem::path project_paths_t::zip_archive() const { return root / g_zip_path; }

std::filesystem::path project_paths_t::bake_settings() const { return root / g_bake_settings_path; }

}// namespace vierkant
