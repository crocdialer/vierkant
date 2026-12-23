#include <algorithm>
#include <fstream>
#include <ranges>

#include <crocore/Image.hpp>
#include <spdlog/spdlog.h>

#include <vierkant/SceneLoader.hpp>
#include <vierkant/cubemap_utils.hpp>

namespace vierkant
{

//! enough to keep the shared pool busy, but limits the number of models held in memory while baking
constexpr size_t g_max_asset_threads = 8;

//! format the environment-cubemaps are baked in. has to be renderable, they are stored and sampled block-compressed.
constexpr VkFormat g_environment_bake_format = VK_FORMAT_R16G16B16A16_SFLOAT;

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

std::future<std::optional<loaded_scene_t>> SceneLoader::load_scene(const std::string &key, bool with_environment)
{
    return post_load(m_scene_pool, key,
                     [this, key, with_environment, params = settings]() -> std::optional<loaded_scene_t> {
                         auto scene_data = vierkant::load_scene_data(m_info.project.resolve(key));
                         if(!scene_data)
                         {
                             spdlog::warn("could not load scene: {}", key);
                             return {};
                         }
                         return load_scene_impl(std::move(*scene_data), key, with_environment, params);
                     });
}

std::future<std::optional<loaded_scene_t>> SceneLoader::load_scene(vierkant::scene_data_t scene_data,
                                                                   const std::string &key, bool with_environment)
{
    return post_load(m_scene_pool, key,
                     [this, scene_data = std::move(scene_data), key, with_environment, params = settings]() mutable {
                         return load_scene_impl(std::move(scene_data), key, with_environment, params);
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

std::future<std::optional<loaded_environment_t>> SceneLoader::load_environment(const std::string &key)
{
    return post_load(m_asset_pool, key, [this, key, params = settings] { return load_environment_impl(key, params); });
}

std::optional<loaded_scene_t> SceneLoader::load_scene_impl(vierkant::scene_data_t scene_data, const std::string &key,
                                                           bool with_environment, const settings_t &params)
{
    loaded_scene_t ret;
    auto &top_scene = ret.sources.emplace_back();
    top_scene.key = key;
    top_scene.scene_data = std::move(scene_data);

    // a path is kept even if its file fails to load, so a save keeps the reference.
    auto sub_scenes = vierkant::load_sub_scenes(
            top_scene.scene_data, [this, &ret](vierkant::SceneId id, const std::string &sub_scene_key) {
                ret.scene_paths[id] = sub_scene_key;
                return vierkant::load_scene_data(m_info.project.resolve(sub_scene_key));
            });
    for(auto &sub_scene: sub_scenes)
    {
        auto &source = ret.sources.emplace_back();
        source.scene_id = sub_scene.scene_id;
        source.key = std::move(sub_scene.path);
        source.scene_data = std::move(sub_scene.scene_data);
    }

    std::future<std::optional<loaded_environment_t>> environment_future;
    if(const auto &env_key = ret.sources.front().scene_data.environment_path; with_environment && !env_key.empty())
    {
        environment_future = post_load(m_asset_pool, env_key,
                                       [this, env_key, params] { return load_environment_impl(env_key, params); });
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
    if(environment_future.valid()) { ret.environment = environment_future.get(); }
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

std::optional<loaded_environment_t> SceneLoader::load_environment_impl(const std::string &key,
                                                                       const settings_t &params) const
{
    if(m_stop) { return {}; }

    // the ggx roughness-cascade takes 1024 importance-samples per texel, so a cache-hit here
    // skips by far the most expensive part of opening a scene.
    const auto cache_path = m_info.project.environment_bundle(key);
    auto assets = vierkant::load_environment_bundle_file(cache_path, m_info.project.zip_archive());
    const bool cached = assets.has_value();

    if(!cached) { assets = bake_environment(m_info.project.resolve(key)); }
    if(!assets)
    {
        spdlog::warn("could not load environment: {}", key);
        return {};
    }

    loaded_environment_t ret;
    ret.key = key;
    {
        auto lock = std::lock_guard(*m_info.device->queue_asset(m_info.image_queue)->mutex);
        ret.skybox = vierkant::upload_cubemap(m_info.device, assets->skybox, m_info.image_queue);
        ret.conv_lambert = vierkant::upload_cubemap(m_info.device, assets->conv_lambert, m_info.image_queue);
        ret.conv_ggx = vierkant::upload_cubemap(m_info.device, assets->conv_ggx, m_info.image_queue);
    }
    if(!cached && params.write_cache) { save_bundle(std::move(*assets), cache_path, params); }
    return ret;
}

std::optional<vierkant::environment_assets_t> SceneLoader::bake_environment(const std::filesystem::path &path) const
{
    const auto &device = m_info.device;
    auto *const queue = m_info.image_queue;
    constexpr auto format = g_environment_bake_format;

    auto img = crocore::create_image_from_file(path.string(), 4);
    if(!img) { return {}; }
    const bool use_float = (img->num_bytes() / (img->width() * img->height() * img->num_components())) > 1;

    // TODO: a bit more fine-grained!?
    auto lock = std::lock_guard(*device->queue_asset(queue)->mutex);

    auto command_pool = vierkant::create_command_pool(device, vierkant::Device::Queue::GRAPHICS,
                                                      VK_COMMAND_POOL_CREATE_TRANSIENT_BIT);
    vierkant::ImagePtr skybox;
    {
        auto cmd_buf = vierkant::CommandBuffer(device, command_pool.get());
        cmd_buf.begin();

        vierkant::Image::Format fmt = {};
        fmt.extent = {img->width(), img->height(), 1};
        fmt.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        fmt.format = use_float ? VK_FORMAT_R32G32B32A32_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
        fmt.initial_layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        fmt.initial_cmd_buffer = cmd_buf.handle();
        auto panorama = vierkant::Image::create(device, nullptr, fmt);

        auto buf = vierkant::Buffer::create(device, img->data(), img->num_bytes(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                            VMA_MEMORY_USAGE_CPU_ONLY);

        // copy and layout transition
        panorama->copy_from(buf, cmd_buf.handle());
        panorama->transition_layout(VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, cmd_buf.handle());
        cmd_buf.submit(queue);

        // derive sane resolution for cube from panorama-width
        const uint32_t res = crocore::next_pow_2(std::max(img->width(), img->height()) / 4);
        skybox = vierkant::cubemap_from_panorama(device, panorama, queue, res, true, format);
    }
    if(!skybox) { return {}; }

    auto conv_lambert = vierkant::create_convolution_lambert(device, skybox, environment_lambert_size, format, queue);
    auto conv_ggx = vierkant::create_convolution_ggx(device, skybox, skybox->width(), format, queue);

    auto cmd_buf = vierkant::CommandBuffer(device, command_pool.get());
    cmd_buf.begin();
    conv_lambert->transition_layout(VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, cmd_buf.handle());
    conv_ggx->transition_layout(VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, cmd_buf.handle());
    cmd_buf.submit(queue, true);

    // block-compress on the gpu, where the cubemaps already are: only the blocks are read back,
    // and rendering from them makes this first run match every cached one.
    return vierkant::environment_assets_t{.skybox = vierkant::compress_cubemap(skybox, queue),
                                          .conv_lambert = vierkant::compress_cubemap(conv_lambert, queue),
                                          .conv_ggx = vierkant::compress_cubemap(conv_ggx, queue)};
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

std::optional<std::filesystem::path> SceneLoader::zip_archive(const settings_t &params) const
{
    if(params.zip_cache) { return m_info.project.zip_archive(); }
    return {};
}

template<typename T>
void SceneLoader::save_bundle(T assets, const std::filesystem::path &path, const settings_t &params) const
{
    auto save_fn = [assets = std::move(assets), path, zip = zip_archive(params)] {
        vierkant::save_bundle_file(assets, path, zip);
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

loaded_environment_t SceneLoader::commit(vierkant::Scene &scene, loaded_environment_t &&loaded)
{
    scene.set_environment(loaded.skybox);
    m_environment_path = loaded.key;
    return std::move(loaded);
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

        // without an own environment, a scene keeps the current one
        if(loaded.environment) { ret.environment = commit(scene, std::move(*loaded.environment)); }

        // the path is kept even if its file fails to load, so a save keeps the reference
        if(const auto &path = top_source.scene_data.environment_path; !path.empty()) { m_environment_path = path; }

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

bool SceneLoader::save_scene(const vierkant::Scene &scene, const std::string &key,
                             const vierkant::Object3D *active_camera) const
{
    const auto path = m_info.project.resolve(key);
    const auto &provider = *scene.asset_provider();
    spdlog::debug("save scene: {}", path.string());

    auto data = vierkant::create_scene_data(*scene.root(), active_camera);
    data.environment_path = m_environment_path;
    data.environment_factor = scene.environment_factor;
    data.lights = provider.lights();
    data.materials = provider.materials();
    data.texture_samplers = m_material_data.texture_samplers;
    data.texture_paths = {m_texture_paths.begin(), m_texture_paths.end()};

    // paths of the sub-scenes and models the nodes reference
    for(const auto &node: data.nodes)
    {
        if(node.scene_id)
        {
            if(auto it = m_scene_paths.find(*node.scene_id); it != m_scene_paths.end())
            {
                data.scene_paths.insert(*it);
            }
        }
        if(node.mesh_state)
        {
            if(auto it = m_model_paths.find(node.mesh_state->mesh_id); it != m_model_paths.end())
            {
                data.model_paths.insert(*it);
            }
        }
    }

    bool success = false;
    {
        std::ofstream file_stream(path);
        try
        {
            vierkant::save_scene_data(file_stream, data);
            file_stream.close();
            success = static_cast<bool>(file_stream);
        } catch(const std::exception &e) { spdlog::error(e.what()); }
    }
    if(!success) { spdlog::error("could not write scene: {}", path.string()); }

    // applications sharing this project need the same settings to find its cached assets
    vierkant::save_bake_settings(settings.bake, m_info.project.bake_settings());

    // image-files are loaded again, so the bundle only keeps textures without one (e.g. procedural ones).
    vierkant::material_data_t texture_bundle;
    for(const auto &[tex_id, texture]: m_material_data.textures)
    {
        if(!m_texture_paths.contains(tex_id)) { texture_bundle.textures[tex_id] = texture; }
    }
    vierkant::save_bundle_file(texture_bundle, m_info.project.material_bundle(key), zip_archive(settings));
    return success;
}

}// namespace vierkant
