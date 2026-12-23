#pragma once

#include <atomic>
#include <future>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <crocore/ThreadPoolClassic.hpp>

#include <vierkant/project.hpp>
#include <vierkant/scene_data.hpp>

namespace vierkant
{

DEFINE_CLASS_PTR(SceneLoader)

//! a loaded model, not part of a scene yet
struct loaded_model_t
{
    std::string key;

    //! set for built-in primitives. they have no assets, their mesh is provided by the AssetProvider
    std::optional<vierkant::primitive_type> primitive;

    vierkant::model::load_mesh_result_t assets;

    //! host-side geometry, required for physics-shapes
    vierkant::mesh_buffer_bundle_t bundle;
};

//! a loaded image-file, not part of a scene yet
struct loaded_texture_t
{
    std::string key;
    vierkant::ImagePtr image;
};

//! cubemaps for a loaded environment-map
struct loaded_environment_t
{
    std::string key;
    vierkant::ImagePtr skybox;

    //! diffuse and specular convolutions, used by PBRDeferred::set_environment
    vierkant::ImagePtr conv_lambert, conv_ggx;
};

//! a loaded scene with everything it references, not part of a scene yet
struct loaded_scene_t
{
    //! contents of one scene-file
    struct source_t
    {
        vierkant::SceneId scene_id;
        std::string key;
        vierkant::scene_data_t scene_data;

        //! contents of the scene's material-bundle
        vierkant::material_data_t material_data;

        //! textures from the material-bundle and from image-files
        std::unordered_map<vierkant::texture_key_t, vierkant::ImagePtr> textures;

        //! keys of loaded image-files
        std::map<vierkant::TextureId, std::string> texture_paths;
    };

    //! the top scene first, then its sub-scenes
    std::vector<source_t> sources;

    //! keys of all sub-scenes, including those that failed to load
    std::map<vierkant::SceneId, std::string> scene_paths;

    //! models used by any source. those that failed to load are missing
    std::unordered_map<std::string, loaded_model_t> models;

    //! environment of the top scene, if requested and available
    std::optional<loaded_environment_t> environment;
};

/**
 * @brief   SceneLoader loads and saves scenes of a project, along with their models, textures and environments.
 *          everything expensive is stored in the project's asset-cache.
 *
 * loading is split in two halves:
 * - load_xxx: returns immediately. the work happens on other threads, and does not touch any scene.
 * - commit: hands a finished load to a scene. cheap, all transfers are done by then.
 *
 * all member-functions are expected to be called from one thread, the one that updates and renders the scene.
 * a failed load logs the reason and yields an empty optional. destruction drops queued loads (their futures throw)
 * and waits for running ones.
 */
class SceneLoader
{
public:
    struct settings_t
    {
        vierkant::bake_settings_t bake = {};

        //! store baked assets in the project's cache
        bool write_cache = false;

        //! move them into the project's zip-archive
        bool zip_cache = false;
    };

    struct create_info_t
    {
        vierkant::DevicePtr device;

        //! used for transfers of meshes, default: device-queue
        VkQueue model_queue = VK_NULL_HANDLE;

        //! used for transfers of images, default: device-queue
        VkQueue image_queue = VK_NULL_HANDLE;

        //! additional flags for mesh-buffers
        VkBufferUsageFlags mesh_buffer_flags = 0;

        vierkant::project_paths_t project = {};

        settings_t settings = {};

        //! optional pool for tasks that never wait: image-decoding, texture-compression and writing cache-files.
        //! has to outlive this object, and keep its threads running until then.
        crocore::ThreadPoolClassic *pool = nullptr;
    };

    //! what to do with existing content of a scene
    enum class CommitMode
    {
        //! remove all objects, and assets that are not used anymore. also replaces the environment
        Replace,

        //! keep everything including the environment, add the loaded scene as one object
        Add
    };

    struct scene_instance_t
    {
        //! contains all loaded objects. the scene's root when replacing
        vierkant::Object3DPtr root;

        //! optional camera the scene was saved with
        vierkant::Object3DPtr active_camera;

        //! the new environment, already set for the scene. renderers might need its convolutions
        std::optional<loaded_environment_t> environment;
    };

    static SceneLoaderPtr create(const create_info_t &create_info);

    ~SceneLoader();
    SceneLoader(const SceneLoader &) = delete;
    SceneLoader &operator=(const SceneLoader &) = delete;

    //! load a scene-file and everything it references. missing models, images and sub-scenes are skipped.
    //! the environment is only useful with CommitMode::Replace.
    std::future<std::optional<loaded_scene_t>> load_scene(const std::string &key, bool with_environment = true);

    //! as above, for existing scene-data. an empty key means there is no scene-file.
    std::future<std::optional<loaded_scene_t>> load_scene(vierkant::scene_data_t scene_data, const std::string &key,
                                                          bool with_environment = true);

    //! load a model-file, or a primitive by its name.
    std::future<std::optional<loaded_model_t>> load_model(const std::string &key);

    //! load an image-file. use BC5 for normal-maps and BC7 otherwise.
    std::future<std::optional<loaded_texture_t>> load_texture(const std::string &key,
                                                              vierkant::bcn::CompressionMode mode);

    //! load an equirectangular environment-map, and derive cubemaps for rendering.
    std::future<std::optional<loaded_environment_t>> load_environment(const std::string &key);

    //! create objects for a loaded scene and register its assets.
    scene_instance_t commit(vierkant::Scene &scene, loaded_scene_t &&loaded, CommitMode mode);

    //! register the assets of a loaded model. returns them, creating objects is up to the caller.
    vierkant::model::load_mesh_result_t commit(vierkant::Scene &scene, loaded_model_t &&loaded);

    //! register a loaded texture. returns the id to reference it with.
    vierkant::TextureId commit(vierkant::Scene &scene, loaded_texture_t &&loaded);

    //! use a loaded environment for a scene.
    loaded_environment_t commit(vierkant::Scene &scene, loaded_environment_t &&loaded);

    //! save a scene-file, a material-bundle with textures that have no image-file, and the project's bake-settings.
    //! paths are stored for everything that was committed before. returns false if the scene-file could not be written.
    bool save_scene(const vierkant::Scene &scene, const std::string &key,
                    const vierkant::Object3D *active_camera = nullptr) const;

    //! register what built-in primitives need: a default-material and a factory for their meshes.
    void register_primitives(vierkant::AssetProvider &provider) const;

    //! keys of everything that was committed
    [[nodiscard]] const std::map<vierkant::MeshId, std::string> &model_paths() const { return m_model_paths; }
    [[nodiscard]] const std::map<vierkant::SceneId, std::string> &scene_paths() const { return m_scene_paths; }
    [[nodiscard]] const std::map<vierkant::TextureId, std::string> &texture_paths() const { return m_texture_paths; }

    [[nodiscard]] const std::string &environment_path() const { return m_environment_path; }

    //! opacity-micromaps of all committed models. the reference stays valid, e.g. for PBRPathTracer::settings_t
    [[nodiscard]] const vierkant::model::mesh_omm_cache_t &omm_cache() const { return m_omm_cache; }

    //! used by subsequent loads, running ones keep theirs
    settings_t settings;

private:
    explicit SceneLoader(const create_info_t &create_info);

    //! the following run on any thread and only use 'm_info' and their arguments
    [[nodiscard]] std::optional<loaded_scene_t> load_scene_impl(vierkant::scene_data_t scene_data,
                                                                const std::string &key, bool with_environment,
                                                                const settings_t &params);
    [[nodiscard]] std::optional<loaded_environment_t> load_environment_impl(const std::string &key,
                                                                            const settings_t &params) const;
    [[nodiscard]] std::optional<vierkant::environment_assets_t>
    bake_environment(const std::filesystem::path &path) const;
    [[nodiscard]] std::optional<loaded_model_t> load_model_impl(const std::string &key, const settings_t &params) const;
    [[nodiscard]] vierkant::ImagePtr load_texture_impl(const std::string &key, vierkant::bcn::CompressionMode mode,
                                                       const settings_t &params) const;
    [[nodiscard]] vierkant::ImagePtr upload(const vierkant::texture_variant_t &texture) const;

    //! zip-archive to save to, if enabled
    [[nodiscard]] std::optional<std::filesystem::path> zip_archive(const settings_t &params) const;

    template<typename T>
    void save_bundle(T assets, const std::filesystem::path &path, const settings_t &params) const;

    //! register a model, returns its mesh
    vierkant::MeshPtr commit_model(vierkant::AssetProvider &provider, loaded_model_t &model);

    //! immutable after construction, m_info.settings is unused
    create_info_t m_info;
    vierkant::primitive_assets_t m_primitive_assets;

    std::map<vierkant::MeshId, std::string> m_model_paths;
    std::map<vierkant::SceneId, std::string> m_scene_paths;
    std::map<vierkant::TextureId, std::string> m_texture_paths;
    std::string m_environment_path;

    //! host-side textures and samplers from material-bundles, kept for saving
    vierkant::material_data_t m_material_data;
    vierkant::model::mesh_omm_cache_t m_omm_cache;

    //! a task must never wait for another one in the same pool, or all threads can end up waiting.
    //! scenes wait for assets, assets wait for m_info.pool. destroyed in reverse order: scenes first.
    std::atomic<bool> m_stop = false;
    crocore::ThreadPoolClassic m_asset_pool, m_scene_pool;
};

}// namespace vierkant
