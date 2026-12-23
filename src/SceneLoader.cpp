#include <algorithm>
#include <fstream>
#include <ranges>

#include <crocore/Image.hpp>
#include <spdlog/spdlog.h>

#include <vierkant/SceneLoader.hpp>

namespace vierkant
{

//! enough to keep the shared pool busy, but limits the number of models held in memory while baking
constexpr size_t g_max_asset_threads = 8;

//! post a load-task. exceptions are logged and yield an empty result.
template<typename Fn>
static auto post_load(crocore::ThreadPoolClassic &pool, const std::string &key, Fn &&fn)
{
    return pool.post([key, fn = std::forward<Fn>(fn)]() mutable -> std::invoke_result_t<Fn> {
        try
        {
            return fn();
        } catch(const std::exception &e)
        {
            spdlog::error("loading '{}' failed: {}", key, e.what());
            return {};
        }
    });
}

static std::optional<vierkant::scene_data_t> load_scene_file(const std::filesystem::path &path)
{
    std::ifstream file_stream(path);
    if(!file_stream) { return {}; }
    spdlog::debug("loading scene: {}", path.string());
    return vierkant::load_scene_data(file_stream);
}

static std::optional<vierkant::primitive_type> find_primitive(const std::string &key)
{
    for(const auto &[type, name]: vierkant::AssetProvider::primitive_names())
    {
        if(key == name) { return type; }
    }
    return {};
}

SceneLoaderPtr SceneLoader::create(const create_info_t &create_info)
{ return SceneLoaderPtr(new SceneLoader(create_info)); }

SceneLoader::SceneLoader(const create_info_t &create_info)
    : settings(create_info.settings), m_info(create_info),
      m_primitive_assets(vierkant::create_primitive_assets(create_info.device)),
      m_asset_pool(std::clamp<size_t>(create_info.pool ? create_info.pool->num_threads() : 1, 1, g_max_asset_threads)),
      m_scene_pool(1)
{
    for(const auto &name: vierkant::AssetProvider::primitive_names() | std::views::values)
    {
        m_model_paths[vierkant::MeshId::from_name(name)] = name;
    }
    if(!m_info.model_queue) { m_info.model_queue = m_info.device->queue(); }
    if(!m_info.image_queue) { m_info.image_queue = m_info.device->queue(); }
}

SceneLoader::~SceneLoader() { m_stop = true; }

void SceneLoader::register_primitives(vierkant::AssetProvider &provider) const
{
    provider.add_material(m_primitive_assets.material);
    provider.add_texture(m_primitive_assets.texture_key, m_primitive_assets.texture);

    vierkant::Mesh::create_info_t mesh_create_info = {};
    mesh_create_info.mesh_buffer_params = settings.bake.mesh_buffer_params;
    mesh_create_info.buffer_usage_flags = m_info.mesh_buffer_flags;
    provider.set_mesh_factory([device = m_info.device, mesh_create_info](const vierkant::GeometryConstPtr &geom) {
        return vierkant::Mesh::create_from_geometry(device, geom, mesh_create_info);
    });
}

std::future<std::optional<loaded_scene_t>> SceneLoader::load_scene(const std::string &key)
{
    return post_load(m_scene_pool, key, [this, key, params = settings]() -> std::optional<loaded_scene_t> {
        auto scene_data = load_scene_file(m_info.project.resolve(key));
        if(!scene_data)
        {
            spdlog::warn("could not load scene: {}", key);
            return {};
        }
        return load_scene_impl(std::move(*scene_data), key, params);
    });
}

std::future<std::optional<loaded_scene_t>> SceneLoader::load_scene(vierkant::scene_data_t scene_data,
                                                                   const std::string &key)
{
    return post_load(m_scene_pool, key, [this, scene_data = std::move(scene_data), key, params = settings]() mutable {
        return load_scene_impl(std::move(scene_data), key, params);
    });
}

std::future<std::optional<loaded_model_t>> SceneLoader::load_model(const std::string &key)
{
    return post_load(m_asset_pool, key, [this, key, params = settings] { return load_model_impl(key, params); });
}

std::future<std::optional<loaded_texture_t>> SceneLoader::load_texture(const std::string &key,
                                                                       vierkant::bcn::CompressionMode mode)
{
    return post_load(m_asset_pool, key, [this, key, mode, params = settings]() -> std::optional<loaded_texture_t> {
        if(auto image = load_texture_impl(key, mode, params)) { return loaded_texture_t{key, std::move(image)}; }
        return {};
    });
}

std::optional<loaded_scene_t> SceneLoader::load_scene_impl(vierkant::scene_data_t scene_data, const std::string &key,
                                                           const settings_t &params)
{
    loaded_scene_t ret;
    auto &top_scene = ret.sources.emplace_back();
    top_scene.key = key;
    top_scene.scene_data = std::move(scene_data);

    // a path is kept even if its file fails to load, so a save keeps the reference.
    auto sub_scenes = vierkant::load_sub_scenes(top_scene.scene_data,
                                                [this, &ret](vierkant::SceneId id, const std::string &sub_scene_key) {
                                                    ret.scene_paths[id] = sub_scene_key;
                                                    return load_scene_file(m_info.project.resolve(sub_scene_key));
                                                });
    for(auto &sub_scene: sub_scenes)
    {
        auto &source = ret.sources.emplace_back();
        source.scene_id = sub_scene.scene_id;
        source.key = std::move(sub_scene.path);
        source.scene_data = std::move(sub_scene.scene_data);
    }

    // models load concurrently, each only once
    std::unordered_map<std::string, std::future<std::optional<loaded_model_t>>> model_futures;
    for(const auto &source: ret.sources)
    {
        for(const auto &model_key: source.scene_data.model_paths | std::views::values)
        {
            if(model_futures.contains(model_key)) { continue; }
            model_futures[model_key] = post_load(
                    m_asset_pool, model_key, [this, model_key, params] { return load_model_impl(model_key, params); });
        }
    }

    for(auto &source: ret.sources)
    {
        // the bundle's path derives from the scene's key. older scene-files store it
        const auto bundle_path = source.key.empty() ? std::filesystem::path(source.scene_data.material_bundle_path)
                                                    : m_info.project.material_bundle(source.key);
        if(auto material_data = vierkant::load_material_bundle_file(bundle_path, m_info.project.zip_archive()))
        {
            source.material_data = std::move(*material_data);
            for(const auto &[tex_id, texture]: source.material_data.textures)
            {
                source.textures[{tex_id, vierkant::SamplerId::nil()}] = upload(texture);
            }
        }

        // image-files. the stored id is the one this scene's materials reference
        for(const auto &[tex_id, image_key]: source.scene_data.texture_paths)
        {
            if(m_stop) { return {}; }

            // like the model-loader: BC5 if any material uses the image as normal-map
            const bool is_normal_map =
                    std::ranges::any_of(source.scene_data.materials | std::views::values,
                                        [&id = tex_id](const auto &m) { return vierkant::binds_normal_map(m, id); });

            if(auto image =
                       load_texture_impl(image_key, is_normal_map ? vierkant::bcn::BC5 : vierkant::bcn::BC7, params))
            {
                source.textures[{tex_id, vierkant::SamplerId::nil()}] = std::move(image);
                source.texture_paths[tex_id] = image_key;
            }
        }
    }

    for(auto &[model_key, model_future]: model_futures)
    {
        if(auto model = model_future.get()) { ret.models[model_key] = std::move(*model); }
    }
    if(m_stop) { return {}; }
    return ret;
}

std::optional<loaded_model_t> SceneLoader::load_model_impl(const std::string &key, const settings_t &params) const
{
    if(m_stop) { return {}; }

    loaded_model_t ret = {};
    ret.key = key;
    ret.primitive = find_primitive(key);
    if(ret.primitive) { return ret; }

    // identity is seeded from the portable key, while file-I/O uses the resolved path
    const auto path = m_info.project.resolve(key);
    const auto bundle_path = m_info.project.model_bundle(key, params.bake);
    spdlog::debug("loading model '{}'", path.string());

    auto model_assets = vierkant::load_model_bundle_file(bundle_path, m_info.project.zip_archive());
    const bool cached = model_assets.has_value();

    if(!cached)
    {
        // bake a self-contained asset-bundle (lods/meshlets/texture-compression)
        model_assets = vierkant::create_model_bundle(path, {.mesh_buffer_params = params.bake.mesh_buffer_params,
                                                            .compress_textures = params.bake.compress_textures,
                                                            .omm_params = params.bake.omm_params(),
                                                            .id_seed = key,
                                                            .pool = m_info.pool});
        if(!model_assets) { return {}; }
    }

    vierkant::model::load_mesh_params_t load_params = {};
    load_params.device = m_info.device;
    load_params.load_queue = m_info.model_queue;
    load_params.mesh_buffers_params = params.bake.mesh_buffer_params;
    load_params.buffer_flags = m_info.mesh_buffer_flags;
    load_params.omm_params = params.bake.omm_params();
    ret.assets = vierkant::model::load_mesh(load_params, *model_assets);

    // load_mesh assigns a random mesh-id, replace it by a stable one
    ret.assets.mesh->id = vierkant::MeshId::from_name(key);
    vierkant::model::mesh_omm_cache_t omm_cache;
    for(auto &[omm_key, omm_entry]: ret.assets.omm_cache)
    {
        omm_cache[{ret.assets.mesh->id, omm_key.entry_index, omm_key.color_texture_id}] = std::move(omm_entry);
    }
    ret.assets.omm_cache = std::move(omm_cache);

    if(!cached && params.write_cache)
    {
        ret.bundle = std::get<vierkant::mesh_buffer_bundle_t>(model_assets->geometry_data);
        save_bundle(std::move(*model_assets), bundle_path, params);
    }
    else
    {
        ret.bundle = std::get<vierkant::mesh_buffer_bundle_t>(std::move(model_assets->geometry_data));
    }
    return ret;
}

vierkant::ImagePtr SceneLoader::load_texture_impl(const std::string &key, vierkant::bcn::CompressionMode mode,
                                                  const settings_t &params) const
{
    const auto cache_path = m_info.project.texture_bundle(key, params.bake, mode);
    if(auto texture = vierkant::load_texture_bundle_file(cache_path, m_info.project.zip_archive()))
    {
        return upload(*texture);
    }

    spdlog::debug("loading image '{}'", key);
    const bool compress = params.bake.compress_textures;
    auto img = crocore::create_image_from_file(m_info.project.resolve(key).string(), compress ? 0 : 4);
    if(!img)
    {
        spdlog::warn("could not load image: {}", key);
        return nullptr;
    }

    vierkant::texture_variant_t texture = img;
    if(compress)
    {
        vierkant::bcn::compress_info_t compress_info = {};
        compress_info.image = img;
        compress_info.mode = mode;
        compress_info.generate_mipmaps = true;
        if(m_info.pool)
        {
            compress_info.delegate_fn = [pool = m_info.pool](const auto &fn) { return pool->post(fn); };
        }
        texture = vierkant::bcn::compress(compress_info);
    }
    auto ret = upload(texture);
    if(params.write_cache) { save_bundle(std::move(texture), cache_path, params); }
    return ret;
}

vierkant::ImagePtr SceneLoader::upload(const vierkant::texture_variant_t &texture) const
{
    vierkant::Image::Format fmt;
    fmt.sampler_state.max_anisotropy = m_info.device->properties().core.limits.maxSamplerAnisotropy;

    return std::visit(
            [this, &fmt](const auto &img) -> vierkant::ImagePtr {
                using T = std::decay_t<decltype(img)>;

                if constexpr(std::is_same_v<T, vierkant::bcn::compress_result_t>)
                {
                    return vierkant::model::create_compressed_texture(m_info.device, img, fmt, m_info.image_queue);
                }
                else
                {
                    return vierkant::model::create_texture(m_info.device, img, fmt, m_info.image_queue);
                }
            },
            texture);
}

template<typename T>
void SceneLoader::save_bundle(T assets, const std::filesystem::path &path, const settings_t &params) const
{
    std::optional<std::filesystem::path> zip_archive;
    if(params.zip_cache) { zip_archive = m_info.project.zip_archive(); }

    auto save_fn = [assets = std::move(assets), path, zip_archive = std::move(zip_archive)] {
        vierkant::save_bundle_file(assets, path, zip_archive);
    };
    if(m_info.pool) { m_info.pool->post(std::move(save_fn)); }
    else
    {
        save_fn();
    }
}

vierkant::MeshPtr SceneLoader::commit_model(vierkant::AssetProvider &provider, loaded_model_t &model)
{
    auto &assets = model.assets;
    if(model.primitive)
    {
        assets.mesh = provider.primitive_mesh(*model.primitive);
        assets.materials = {{m_primitive_assets.material.id, m_primitive_assets.material}};
        return assets.mesh;
    }

    for(auto &[omm_key, omm_entry]: assets.omm_cache) { m_omm_cache[omm_key] = std::move(omm_entry); }
    assets.omm_cache.clear();

    // populate stores the gpu-mesh only; attach the bundle for physics
    provider.populate(assets);
    provider.add_mesh(assets.mesh->id, {.mesh = assets.mesh, .bundle = std::move(model.bundle)});
    m_model_paths[assets.mesh->id] = model.key;
    return assets.mesh;
}

vierkant::model::load_mesh_result_t SceneLoader::commit(vierkant::Scene &scene, loaded_model_t &&loaded)
{
    commit_model(*scene.asset_provider(), loaded);
    return std::move(loaded.assets);
}

vierkant::TextureId SceneLoader::commit(vierkant::Scene &scene, loaded_texture_t &&loaded)
{
    // the image stays referenced by its key, even while no material binds it yet
    const auto texture_id = vierkant::TextureId::from_name(loaded.key);
    scene.asset_provider()->add_texture({texture_id, vierkant::SamplerId::nil()}, std::move(loaded.image));
    m_texture_paths[texture_id] = std::move(loaded.key);
    return texture_id;
}

SceneLoader::scene_instance_t SceneLoader::commit(vierkant::Scene &scene, loaded_scene_t &&loaded, CommitMode mode)
{
    assert(!loaded.sources.empty());
    auto &provider = *scene.asset_provider();

    for(auto &model: loaded.models | std::views::values) { commit_model(provider, model); }

    // objects for all (sub-)scenes, with sub-scene instances attached
    std::vector<std::unordered_map<vierkant::MeshId, vierkant::MeshPtr>> meshes(loaded.sources.size());
    std::vector<vierkant::scene_source_t> sources;
    for(uint32_t i = 0; i < loaded.sources.size(); ++i)
    {
        const auto &source = loaded.sources[i];
        for(const auto &[mesh_id, key]: source.scene_data.model_paths)
        {
            // nodes using a missing model become plain objects
            if(auto it = loaded.models.find(key); it != loaded.models.end() && it->second.assets.mesh)
            {
                meshes[i][mesh_id] = it->second.assets.mesh;
            }
        }
        sources.push_back({source.scene_id, &source.scene_data, &meshes[i]});
    }
    const auto scene_objects = vierkant::create_scene_objects(scene, sources);
    const auto &top_objects = scene_objects.front();
    const auto &top_source = loaded.sources.front();

    scene_instance_t ret = {};

    if(const auto &index = top_source.scene_data.active_camera)
    {
        if(*index < top_objects.objects.size() &&
           top_objects.objects[*index]->has_component<vierkant::camera_component_t>())
        {
            ret.active_camera = top_objects.objects[*index];
        }
        else
        {
            spdlog::warn("scene-data: active_camera ({}) does not resolve to a camera", *index);
        }
    }

    if(mode == CommitMode::Replace)
    {
        scene.clear();
        for(const auto children = top_objects.root->children; const auto &child: children) { scene.add_object(child); }
        scene.root()->name = top_objects.root->name.empty() ? "scene" : top_objects.root->name;
        scene.environment_factor = top_source.scene_data.environment_factor;
        ret.root = scene.root();

        m_material_data = {};
        m_texture_paths.clear();
    }
    else
    {
        scene.add_object(top_objects.root);
        ret.root = top_objects.root;
    }

    for(auto &[id, key]: loaded.scene_paths) { m_scene_paths[id] = std::move(key); }
    if(!top_source.key.empty()) { m_scene_paths[top_source.scene_id] = top_source.key; }

    // assets that belong to the project, even if no object references them
    std::unordered_set<vierkant::MaterialId> library_materials;
    std::unordered_set<vierkant::LightId> library_lights;
    std::unordered_set<vierkant::texture_key_t> library_textures;

    for(auto &source: loaded.sources)
    {
        auto &material_data = source.material_data;

        // materials by precedence: scene-file, material-bundle, model
        for(const auto &key: source.scene_data.model_paths | std::views::values)
        {
            if(auto it = loaded.models.find(key); it != loaded.models.end())
            {
                const auto &model_materials = it->second.assets.materials;
                material_data.materials.insert(model_materials.begin(), model_materials.end());
            }
        }
        for(const auto *materials: {&material_data.materials, &source.scene_data.materials})
        {
            for(const auto &[id, material]: *materials)
            {
                provider.add_material(material);
                library_materials.insert(id);
            }
        }

        for(const auto &[key, image]: source.textures) { provider.add_texture(key, image); }

        for(auto &[tex_id, key]: source.texture_paths)
        {
            library_textures.insert({tex_id, vierkant::SamplerId::nil()});
            m_texture_paths[tex_id] = std::move(key);
        }

        for(const auto &[id, light]: source.scene_data.lights)
        {
            provider.add_light(light);
            library_lights.insert(id);
        }

        m_material_data.textures.merge(material_data.textures);
        m_material_data.texture_samplers.merge(material_data.texture_samplers);
        m_material_data.texture_samplers.insert(source.scene_data.texture_samplers.begin(),
                                                source.scene_data.texture_samplers.end());
    }

    if(mode == CommitMode::Replace)
    {
        // drop assets of the previous scene
        scene.prune_assets(library_materials, library_lights, library_textures);
        register_primitives(provider);
    }
    return ret;
}

}// namespace vierkant
