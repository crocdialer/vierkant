#include "vierkant_ed.hpp"
#include <crocore/filesystem.hpp>
#include <cxxopts.hpp>
#include <format>
#include <fstream>
#include <vierkant/Visitor.hpp>
#include <vierkant/cubemap_utils.hpp>

#include "vierkant_ed_serialization.hpp"
#include <vierkant/bundle.hpp>

#include <ranges>

using double_second = std::chrono::duration<double>;

constexpr char g_cache_path[] = "cache";
constexpr char g_model_store_path[] = "models";
constexpr char g_material_store_path[] = "materials";
constexpr char g_texture_store_path[] = "textures";
constexpr char g_environment_store_path[] = "environments";
constexpr char g_zip_path[] = "cache.zip";
constexpr char g_file_suffix_model[] = "4km";

//! environment-cubemaps are baked into a renderable float-format, then stored block-compressed.
//! BC6H is 8x smaller than RGBA16F and, unlike B10G11R11, does not band on smooth sky-gradients.
constexpr VkFormat g_environment_storage_format = VK_FORMAT_BC6H_UFLOAT_BLOCK;

std::filesystem::path VierkantEd::material_bundle_path(const std::string &scene_path) const
{
    auto file_name = std::format(
            "{}.{}", crocore::filesystem::remove_extension(crocore::filesystem::get_filename_part(scene_path)),
            g_file_suffix_model);
    return m_project_root / g_cache_path / g_material_store_path / file_name;
}

std::filesystem::path VierkantEd::texture_bundle_path(const std::string &image_key,
                                                      vierkant::bcn::CompressionMode mode) const
{
    return m_project_root / g_cache_path / g_texture_store_path /
           vierkant::texture_bundle_filename(image_key, m_settings.texture_compression, mode);
}

std::filesystem::path VierkantEd::environment_bundle_path(const std::string &image_key) const
{
    return m_project_root / g_cache_path / g_environment_store_path /
           vierkant::environment_bundle_filename(image_key, g_environment_storage_format, s_lambert_size);
}

void VierkantEd::establish_project_root(const std::filesystem::path &top_scene_path)
{
    // an explicit --project-root always wins and is never overridden by a scene-open.
    if(m_project_root_explicit) { return; }

    if(!top_scene_path.empty())
    {
        auto abs = std::filesystem::weakly_canonical(std::filesystem::absolute(top_scene_path));
        m_project_root = abs.parent_path();
    }
    else
    {
        m_project_root = std::filesystem::current_path();
    }
    spdlog::debug("project root: {}", m_project_root.string());
}

std::string VierkantEd::project_key(const std::filesystem::path &p) const
{
    if(p.empty()) { return {}; }

    auto abs = std::filesystem::weakly_canonical(std::filesystem::absolute(p));

    // lexically under the root? -> portable, root-relative key. else keep absolute + warn.
    auto rel = abs.lexically_relative(m_project_root);
    if(!rel.empty() && *rel.begin() != "..") { return rel.generic_string(); }

    spdlog::warn("asset outside project-root, not portable: {}", abs.string());
    return abs.generic_string();
}

std::filesystem::path VierkantEd::resolve(const std::string &key) const
{
    std::filesystem::path k(key);
    return k.is_absolute() ? k : (m_project_root / k);
}

void VierkantEd::add_to_recent_files(const std::filesystem::path &f)
{
    main_queue().post([this, f] {
        m_settings.recent_files.push_back(f.string());
        while(m_settings.recent_files.size() > 10) { m_settings.recent_files.pop_front(); }
    });
};

void VierkantEd::load_model(const load_model_params_t &params)
{
    vierkant::MeshPtr mesh;

    auto load_task = [this, params]() {
        m_num_loading++;
        auto start_time = std::chrono::steady_clock::now();
        auto load_mesh_result = load_mesh(params.path);
        bool success = static_cast<bool>(load_mesh_result.mesh);

        auto done_cb = [this, load_mesh_result = std::move(load_mesh_result), start_time, params]() {
            m_selected_objects.clear();

            vierkant::Object3DPtr object;
            auto mesh = load_mesh_result.mesh;

            if(params.mesh_library)
            {
                object = m_object_store->create_object();

                // iterate mesh-entries, create sub-objects
                vierkant::mesh_component_t mesh_component = {mesh};

                // set library flag
                mesh_component.library = true;
                using filter_key_t = std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>;
                std::set<filter_key_t> duplicate_filter;

                for(uint32_t i = 0; i < mesh->entries.size(); ++i)
                {
                    auto &mesh_entry = mesh->entries[i];

                    if(params.mesh_library_no_dups)
                    {
                        filter_key_t key = {mesh_entry.material_index, mesh_entry.vertex_offset,
                                            mesh_entry.num_vertices, mesh_entry.lods.front().base_index,
                                            mesh_entry.lods.front().num_indices};
                        if(duplicate_filter.contains(key)) { continue; }
                        duplicate_filter.insert(key);
                    }

                    mesh_component.entry_indices = {i};
                    auto entry_obj = m_scene->create_mesh_object(mesh_component);

                    // inherit name and transform from entry
                    entry_obj->name = mesh_entry.name;
                    entry_obj->set_transform(mesh_entry.transform);

                    // add as child-object
                    object->add_child(entry_obj);
                }
            }
            else
            {
                object = m_scene->create_mesh_object({mesh});
            }

            object->name = std::filesystem::path(params.path).filename().string();

            // create child-objects for placed lightsource-instances (assets already registered via populate)
            for(const auto &li: load_mesh_result.light_instances)
            {
                auto light_obj = m_scene->create_object();
                const auto *light_asset = m_scene->asset_provider()->light(li.light_id);
                light_obj->name = light_asset && !light_asset->name.empty() ? light_asset->name : "light";
                light_obj->set_transform(li.transform);
                light_obj->add_component<vierkant::lightsource_component_t>({li.light_id});
                object->add_child(light_obj);
            }

            if(params.normalize_size)
            {
                vierkant::transform_t transform = {};
                // scale
                transform.scale = glm::vec3(5.f / glm::length(object->aabb().half_extents()));

                // center aabb
                auto aabb = object->aabb().transform(transform);
                transform.translation = -aabb.center() + glm::vec3(0.f, aabb.height() / 2.f, 3.f);
                object->set_transform(transform);
            }

            if(params.clear_scene)
            {
                // a scene-camera does not survive the clear, keep rendering through the editor-camera
                m_render_camera = m_editor_camera;
                m_scene->clear();
            }
            m_scene->add_object(object);
            if(m_path_tracer) { m_path_tracer->reset_accumulator(); }

            auto dur = double_second(std::chrono::steady_clock::now() - start_time);
            spdlog::debug("loaded '{}' -- ({:03.2f})", params.path.string(), dur.count());
            --m_num_loading;
        };
        if(success) { main_queue().post(done_cb); }
        else
        {
            spdlog::warn("could not load model: {}", params.path.string());
            --m_num_loading;
        }
    };
    background_queue().post(load_task);
}

VierkantEd::load_texture_result_t VierkantEd::load_texture_asset(const std::string &key,
                                                                 vierkant::bcn::CompressionMode mode)
{
    load_texture_result_t ret = {};
    ret.texture_id = vierkant::TextureId::from_name(key);

    const bool compress = m_settings.texture_compression;
    const auto cache_path = texture_bundle_path(key, mode);

    auto texture = load_texture_bundle(cache_path);
    bool cache_created = false;

    if(!texture)
    {
        spdlog::debug("loading image '{}'", key);
        auto img = crocore::create_image_from_file(resolve(key).string(), compress ? 0 : 4);

        if(!img)
        {
            spdlog::warn("could not load image: {}", key);
            return {};
        }

        if(compress)
        {
            vierkant::bcn::compress_info_t compress_info = {};
            compress_info.image = img;
            compress_info.mode = mode;
            compress_info.generate_mipmaps = true;
            compress_info.delegate_fn = [this](const auto &fn) { return background_queue().post(fn); };
            texture = vierkant::bcn::compress(compress_info);
        }
        else
        {
            texture = img;
        }
        cache_created = true;
    }

    vierkant::Image::Format fmt;
    fmt.sampler_state.max_anisotropy = m_device->properties().core.limits.maxSamplerAnisotropy;

    ret.gpu_texture = std::visit(
            [this, fmt](auto &&img) -> vierkant::ImagePtr {
                using T = std::decay_t<decltype(img)>;

                if constexpr(std::is_same_v<T, crocore::ImagePtr>)
                {
                    return vierkant::model::create_texture(m_device, img, fmt, m_queue_image_loading);
                }
                if constexpr(std::is_same_v<T, vierkant::bcn::compress_result_t>)
                {
                    return vierkant::model::create_compressed_texture(m_device, img, fmt, m_queue_image_loading);
                }
                return nullptr;
            },
            *texture);

    if(cache_created && m_settings.cache_mesh_bundles)
    {
        background_queue().post(
                [this, texture = std::move(*texture), cache_path] { save_texture_bundle(texture, cache_path); });
    }
    return ret;
}

void VierkantEd::load_texture(const std::string &path)
{
    auto key = project_key(path);

    auto load_img_fn = [this, key] {
        ++m_num_loading;
        auto start_time = std::chrono::steady_clock::now();
        // no material binds a fresh import yet. scene-load picks BC5 once one uses it as normal-map
        auto result = load_texture_asset(key, vierkant::bcn::BC7);

        if(!result.gpu_texture)
        {
            --m_num_loading;
            return;
        }

        main_queue().post([this, key, result = std::move(result), start_time] {
            // an imported image is a project-asset: it is referenced by path and kept alive by the
            // texture-roots handed to prune_assets, even while no material binds it yet.
            m_texture_paths[result.texture_id] = key;
            m_scene->asset_provider()->add_texture({result.texture_id, vierkant::SamplerId::nil()}, result.gpu_texture);

            auto dur = double_second(std::chrono::steady_clock::now() - start_time);
            spdlog::debug("loaded image '{}' ({}) -- ({:03.2f})", key, result.texture_id.str(), dur.count());
            --m_num_loading;
        });
    };
    background_queue().post(load_img_fn);
}

void VierkantEd::load_environment(const std::string &path)
{
    auto key = project_key(path);

    auto load_task = [this, key]() {
        ++m_num_loading;

        auto start_time = std::chrono::steady_clock::now();

        vierkant::ImagePtr skybox, conv_lambert, conv_ggx;
        const auto cache_path = environment_bundle_path(key);

        // the ggx roughness-cascade takes 1024 importance-samples per texel, so a cache-hit here
        // skips by far the most expensive part of opening a scene.
        if(auto env_assets = load_environment_bundle(cache_path))
        {
            auto lock = std::lock_guard(*m_device->queue_asset(m_queue_image_loading)->mutex);
            skybox = vierkant::upload_cubemap(m_device, env_assets->skybox, m_queue_image_loading);
            conv_lambert = vierkant::upload_cubemap(m_device, env_assets->conv_lambert, m_queue_image_loading);
            conv_ggx = vierkant::upload_cubemap(m_device, env_assets->conv_ggx, m_queue_image_loading);
        }
        else if(auto img = crocore::create_image_from_file(resolve(key).string(), 4))
        {
            // acquire lock for image-queue // TODO: a bit more fine-grained!?
            auto lock = std::lock_guard(*m_device->queue_asset(m_queue_image_loading)->mutex);

            bool use_float = (img->num_bytes() / (img->width() * img->height() * img->num_components())) > 1;

            // command pool for background transfer
            auto command_pool = vierkant::create_command_pool(m_device, vierkant::Device::Queue::GRAPHICS,
                                                              VK_COMMAND_POOL_CREATE_TRANSIENT_BIT);

            {
                vierkant::ImagePtr panorama;
                auto cmd_buf = vierkant::CommandBuffer(m_device, command_pool.get());
                cmd_buf.begin();

                vierkant::Image::Format fmt = {};
                fmt.extent = {img->width(), img->height(), 1};
                fmt.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
                fmt.format = use_float ? VK_FORMAT_R32G32B32A32_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
                fmt.initial_layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                fmt.initial_cmd_buffer = cmd_buf.handle();
                panorama = vierkant::Image::create(m_device, nullptr, fmt);

                auto buf = vierkant::Buffer::create(m_device, img->data(), img->num_bytes(),
                                                    VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VMA_MEMORY_USAGE_CPU_ONLY);

                // copy and layout transition
                panorama->copy_from(buf, cmd_buf.handle());
                panorama->transition_layout(VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, cmd_buf.handle());

                // submit and sync
                {
                    cmd_buf.submit(m_queue_image_loading);

                    // derive sane resolution for cube from panorama-width
                    uint32_t res = crocore::next_pow_2(std::max(img->width(), img->height()) / 4);
                    skybox = vierkant::cubemap_from_panorama(m_device, panorama, m_queue_image_loading, res, true,
                                                             m_hdr_texture_format);
                }
            }

            if(skybox)
            {
                conv_lambert = vierkant::create_convolution_lambert(m_device, skybox, s_lambert_size,
                                                                    m_hdr_texture_format, m_queue_image_loading);
                conv_ggx = vierkant::create_convolution_ggx(m_device, skybox, skybox->width(), m_hdr_texture_format,
                                                            m_queue_image_loading);

                auto cmd_buf = vierkant::CommandBuffer(m_device, command_pool.get());
                cmd_buf.begin();

                conv_lambert->transition_layout(VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, cmd_buf.handle());
                conv_ggx->transition_layout(VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, cmd_buf.handle());

                // submit and sync
                cmd_buf.submit(m_queue_image_loading, true);

                // block-compress on the gpu, where the cubemaps already are: only the blocks are
                // read back, and rendering from them makes this first run match every cached one.
                vierkant::environment_assets_t env_assets = {};
                env_assets.skybox = vierkant::compress_cubemap(skybox, m_queue_image_loading);
                env_assets.conv_lambert = vierkant::compress_cubemap(conv_lambert, m_queue_image_loading);
                env_assets.conv_ggx = vierkant::compress_cubemap(conv_ggx, m_queue_image_loading);

                skybox = vierkant::upload_cubemap(m_device, env_assets.skybox, m_queue_image_loading);
                conv_lambert = vierkant::upload_cubemap(m_device, env_assets.conv_lambert, m_queue_image_loading);
                conv_ggx = vierkant::upload_cubemap(m_device, env_assets.conv_ggx, m_queue_image_loading);

                if(m_settings.cache_mesh_bundles)
                {
                    background_queue().post([this, env_assets = std::move(env_assets), cache_path] {
                        save_environment_bundle(env_assets, cache_path);
                    });
                }
            }
        }
        else
        {
            spdlog::warn("could not load environment: {}", key);
        }

        main_queue().post([this, key, skybox, conv_lambert, conv_ggx, start_time]() {
            m_scene->set_environment(skybox);

            m_pbr_renderer->set_environment(conv_lambert, conv_ggx);

            if(m_path_tracer) { m_path_tracer->reset_accumulator(); }

            m_scene_data.environment_path = key;
            auto dur = double_second(std::chrono::steady_clock::now() - start_time);
            spdlog::debug("loaded '{}' -- ({:03.2f})", key, dur.count());
            --m_num_loading;
        });
    };
    background_queue().post(load_task);
}

void VierkantEd::save_settings(VierkantEd::settings_t settings, const std::filesystem::path &path) const
{
    // window settings
    vierkant::Window::create_info_t window_info = {};
    window_info.size = m_window->size();
    window_info.position = m_window->position();
    window_info.fullscreen = m_window->fullscreen();
    window_info.sample_count = m_window->swapchain().sample_count();
    window_info.title = m_window->title();
    window_info.vsync = m_window->swapchain().v_sync();
    window_info.color_mode = m_window->swapchain().color_mode();
    settings.window_info = window_info;
    settings.display_settings = m_window->display_settings();

    // logger settings
    settings.log_level = spdlog::get_level();

    // target-fps
    settings.target_fps = static_cast<float>(target_loop_frequency);

    // camera-control settings
    settings.camera_control =
            m_camera_control.current == m_camera_control.fly ? CameraControlMode::Fly : CameraControlMode::Orbit;
    settings.orbit_camera = m_camera_control.orbit;
    settings.fly_camera = m_camera_control.fly;

    const auto *cam_cmp = m_editor_camera->get_component_ptr<vierkant::camera_component_t>();
    settings.ortho_camera = cam_cmp && cam_cmp->projection == vierkant::camera_component_t::ORTHO;

    // renderer settings
    settings.pbr_settings = m_pbr_renderer->settings;
    if(m_path_tracer) { settings.path_tracer_settings = m_path_tracer->settings; }
    settings.path_tracing = m_scene_renderer == m_path_tracer;

    std::ofstream ofs(path.string());
    try
    {
        vierkant_ed::save_settings(ofs, settings);
    } catch(std::exception &e) { spdlog::error(e.what()); }

    spdlog::debug("save settings: {}", path.string());
}

// https://gcc.gnu.org/bugzilla/show_bug.cgi?id=109561 -> hitting a GCC 12 bug
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
std::optional<VierkantEd::settings_t> VierkantEd::load_settings(const std::filesystem::path &path)
{
    // create and open a character archive for input
    std::ifstream file_stream(path.string());

    if(file_stream.is_open())
    {
        spdlog::debug("loading settings: {}", path.string());
        return vierkant_ed::load_settings(file_stream);
    }
    return {};
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

void VierkantEd::load_file(const std::string &path, bool clear)
{
    switch(crocore::filesystem::get_file_type(path))
    {
        case crocore::filesystem::FileType::IMAGE:
            add_to_recent_files(path);

            if(crocore::filesystem::get_extension(path) == ".hdr") { load_environment(path); }
            else
            {
                load_texture(path);
            }
            break;

        case crocore::filesystem::FileType::MODEL:
        {
            add_to_recent_files(path);
            load_model_params_t load_params = {project_key(path)};
            load_params.clear_scene = clear;
            load_model(load_params);
            break;
        }

        case crocore::filesystem::FileType::OTHER:
            if(std::filesystem::path(path).extension() == ".json")
            {
                if(auto loaded_scene = load_scene_data(path))
                {
                    if(clear)
                    {
                        m_render_camera = m_editor_camera;
                        m_scene->clear();
                    }
                    add_to_recent_files(path);
                    vierkant::SceneId scene_id;
                    m_scene_paths[scene_id] = project_key(path);
                    build_scene(loaded_scene, clear, scene_id);
                }
            }
            break;
        default: break;
    }
}

void VierkantEd::save_scene(std::filesystem::path path)
{
    // handle empty path: fall back to the current scene-key, resolved to an openable path.
    if(path.empty())
    {
        if(auto it = m_scene_paths.find(m_scene_id); it != m_scene_paths.end()) { path = resolve(it->second.string()); }
        else
        {
            spdlog::warn("{}: unable to figure out save-path", __func__);
            return;
        }
    }
    spdlog::debug("save scene: {}", path.string());
    m_scene_paths[m_scene_id] = project_key(path);

    // scene traversal
    auto data = vierkant::create_scene_data(*m_scene->root(), m_render_camera.get());
    data.environment_path = m_scene_data.environment_path;
    data.environment_factor = m_scene->environment_factor;

    // derived (texture-)bundle savepath under the project-root cache. no longer stored in the
    // scene-JSON (recomputed on load from the scene-filename) -> removes a persisted path (W4).
    auto material_path = material_bundle_path(path.string());

    // lightsource-assets
    data.lights = m_scene->asset_provider()->lights();

    // material- and sampler-assets stored in scene-JSON (like lights).
    data.materials = m_scene->asset_provider()->materials();
    data.texture_samplers = m_material_data.texture_samplers;

    // imported images, referenced by their source-path (their pixels live in the texture-cache)
    for(const auto &[tex_id, key]: m_texture_paths) { data.texture_paths[tex_id] = key.generic_string(); }

    // paths of the sub-scenes and models the nodes reference
    for(const auto &node: data.nodes)
    {
        if(node.scene_id)
        {
            if(auto it = m_scene_paths.find(*node.scene_id); it != m_scene_paths.end())
            {
                data.scene_paths[*node.scene_id] = it->second.generic_string();
            }
        }
        if(node.mesh_state)
        {
            if(auto it = m_model_paths.find(node.mesh_state->mesh_id); it != m_model_paths.end())
            {
                data.model_paths[node.mesh_state->mesh_id] = it->second.generic_string();
            }
        }
    }

    std::ofstream ofs(path.string());
    try
    {
        vierkant::save_scene_data(ofs, data);
    } catch(std::exception &e) { spdlog::error(e.what()); }

    // path-backed images are reloadable from their source via the texture-cache, so the scene-bundle
    // keeps only textures that have no source-file (e.g. procedural ones).
    vierkant::material_data_t texture_bundle;
    for(const auto &[tex_id, texture]: m_material_data.textures)
    {
        if(!m_texture_paths.contains(tex_id)) { texture_bundle.textures[tex_id] = texture; }
    }
    save_material_bundle(texture_bundle, material_path);
}

void VierkantEd::build_scene(const std::optional<vierkant::scene_data_t> &scene_data_in, bool clear_scene,
                             vierkant::SceneId scene_id)
{
    auto start_time = std::chrono::high_resolution_clock::now();

    auto load_task = [this, scene_data_in, scene_id, clear_scene, start_time]() {
        // load background (resolve the stored env-key to an openable path)
        if(scene_data_in && clear_scene && !scene_data_in->environment_path.empty())
        {
            load_file(resolve(scene_data_in->environment_path).string(), false);
        }

        struct scene_data_assets_t
        {
            vierkant::scene_data_t scene_data;
            vierkant::SceneId scene_id;
            //! root-relative key of this scene's file; seeds the derived texture-bundle path.
            std::string scene_key;
            vierkant::material_data_t material_data;
            std::unordered_map<vierkant::texture_key_t, vierkant::ImagePtr> gpu_textures;
            std::map<vierkant::TextureId, std::filesystem::path> texture_paths;
            std::unordered_map<vierkant::MeshId, vierkant::MeshPtr> meshes;
        };
        std::vector<scene_data_assets_t> scene_assets(1);

        if(scene_data_in)
        {
            scene_assets[0].scene_data = *scene_data_in;
            scene_assets[0].scene_id = scene_id;
            if(auto it = m_scene_paths.find(scene_id); it != m_scene_paths.end())
            {
                scene_assets[0].scene_key = it->second.generic_string();
            }

            // sub-scenes. a path is kept even if its file fails to load, so a save keeps the reference.
            auto sub_scenes = vierkant::load_sub_scenes(scene_assets[0].scene_data,
                                                        [this](vierkant::SceneId id, const std::string &p) {
                                                            m_scene_paths[id] = p;
                                                            return load_scene_data(resolve(p));
                                                        });
            for(auto &sub_scene: sub_scenes)
            {
                auto &new_scene_asset = scene_assets.emplace_back();
                new_scene_asset.scene_data = std::move(sub_scene.scene_data);
                new_scene_asset.scene_id = sub_scene.scene_id;
                new_scene_asset.scene_key = std::move(sub_scene.path);
            }
            std::unordered_map<std::string, std::future<vierkant::model::load_mesh_result_t>> mesh_future_cache;

            // schedule background creation of meshes
            for(auto &asset: scene_assets)
            {
                for(const auto &path: asset.scene_data.model_paths | std::views::values)
                {
                    if(auto cache_it = mesh_future_cache.find(path); cache_it != mesh_future_cache.end()) {}
                    else
                    {
                        mesh_future_cache[path] = background_queue().post([this, path] { return load_mesh(path); });
                    }
                }

                // load the derived texture-bundle for scene and sub-scenes. its path is no longer
                // stored in the scene-JSON (W4) -> recompute from the scene-key. fall back to any
                // legacy stored path for pre-P1 scenes.
                auto bundle_key = !asset.scene_key.empty() ? material_bundle_path(asset.scene_key).string()
                                                           : asset.scene_data.material_bundle_path;
                if(auto material_data = load_material_bundle(bundle_key))
                {
                    assert(asset.material_data.materials.empty());
                    asset.material_data = std::move(*material_data);

                    for(const auto &[tex_id, tex_variant]: asset.material_data.textures)
                    {
                        vierkant::Image::Format fmt;
                        fmt.sampler_state.max_anisotropy = m_device->properties().core.limits.maxSamplerAnisotropy;

                        std::visit(
                                [this, &asset, tex_id, fmt](auto &&img) {
                                    using T = std::decay_t<decltype(img)>;

                                    const vierkant::texture_key_t tex_key = {tex_id, vierkant::SamplerId::nil()};

                                    if constexpr(std::is_same_v<T, crocore::ImagePtr>)
                                    {
                                        asset.gpu_textures[tex_key] = vierkant::model::create_texture(
                                                m_device, img, fmt, m_queue_image_loading);
                                    }

                                    if constexpr(std::is_same_v<T, vierkant::bcn::compress_result_t>)
                                    {
                                        asset.gpu_textures[tex_key] = vierkant::model::create_compressed_texture(
                                                m_device, img, fmt, m_queue_image_loading);
                                    }
                                },
                                tex_variant);
                    }
                }

                // imported images: re-created from their source-file via the texture-cache. the
                // stored id is the identity this scene's materials reference, so key on it.
                for(const auto &[tex_id, key]: asset.scene_data.texture_paths)
                {
                    // like the model-loader: BC5 if any material uses the image as normal-map
                    bool is_normal_map = std::ranges::any_of(std::views::values(asset.scene_data.materials),
                                                             [&tex_id](const auto &m) {
                                                                 return vierkant::binds_normal_map(m, tex_id);
                                                             });
                    auto result = load_texture_asset(key, is_normal_map ? vierkant::bcn::BC5 : vierkant::bcn::BC7);

                    if(!result.gpu_texture)
                    {
                        spdlog::warn("skipping missing image: {}", key);
                        continue;
                    }
                    asset.gpu_textures[{tex_id, vierkant::SamplerId::nil()}] = result.gpu_texture;
                    asset.texture_paths[tex_id] = key;
                }
            }

            std::unordered_map<std::string, vierkant::model::load_mesh_result_t> mesh_cache;
            for(auto &[path, mesh_future]: mesh_future_cache) { mesh_cache[path] = mesh_future.get(); }

            // load meshes for scene and sub-scenes
            for(auto &asset: scene_assets)
            {
                for(const auto &[mesh_id, path]: asset.scene_data.model_paths)
                {
                    // sync and check
                    const auto &load_mesh_result = mesh_cache[path];

                    // model-file missing or unreadable -> skip. nodes referencing this mesh-id will
                    // find no entry in 'asset.meshes' and become plain (empty) objects instead.
                    if(!load_mesh_result.mesh)
                    {
                        spdlog::warn("skipping missing model: {}", path);
                        continue;
                    }
                    const auto &materials = asset.material_data.materials;

                    // optional material override(s)
                    for(const auto &mat_id: load_mesh_result.mesh->material_ids)
                    {
                        if(auto it = materials.find(mat_id); it != materials.end())
                        {
                            // TODO: test if this makes sense
                            spdlog::trace("material found in cache: {}", it->second.name);
                            m_scene->asset_provider()->add_material(it->second);
                        }
                    }
                    asset.meshes[mesh_id] = load_mesh_result.mesh;

                    asset.material_data.materials.insert(std::make_move_iterator(load_mesh_result.materials.begin()),
                                                         std::make_move_iterator(load_mesh_result.materials.end()));

                    asset.gpu_textures.insert(std::make_move_iterator(load_mesh_result.textures.begin()),
                                              std::make_move_iterator(load_mesh_result.textures.end()));
                }
            }
        }
        else
        {
            auto cube_result = load_mesh("cube");
            scene_assets[0].meshes[cube_result.mesh->id] = cube_result.mesh;
            scene_assets[0].material_data.materials[m_primitive_material.id] = m_primitive_material;
            vierkant::scene_node_t node = {};
            node.name = "cube";
            node.mesh_state = {vierkant::MeshId::from_name(node.name)};
            scene_assets[0].scene_data.nodes = {node};
            scene_assets[0].scene_data.scene_roots = {0};
            scene_assets[0].scene_id = scene_id;
            m_scene_paths[scene_id] = s_default_scene_path;
        }

        auto done_cb = [this, scene_assets = std::move(scene_assets), clear_scene, start_time]() mutable {
            // objects for all (sub-)scenes, with sub-scene instances attached
            std::vector<vierkant::scene_source_t> sources;
            for(const auto &asset: scene_assets)
            {
                sources.push_back({asset.scene_id, &asset.scene_data, &asset.meshes});
            }
            auto scene_objects = vierkant::create_scene_objects(*m_scene, sources);
            const auto &top_scene = scene_objects[0];

            if(top_scene.root)
            {
                if(clear_scene)
                {
                    m_render_camera = m_editor_camera;
                    m_scene->clear();
                    for(const auto children = top_scene.root->children; const auto &child: children)
                    {
                        m_scene->add_object(child);
                    }
                    // restore the camera the scene was saved with. m_render_camera already points at
                    // the editor-camera, which is what an absent or unresolvable index means.
                    if(const auto &active_camera = scene_assets[0].scene_data.active_camera)
                    {
                        const auto &objects = top_scene.objects;
                        vierkant::Object3DPtr cam;
                        if(*active_camera < objects.size()) { cam = objects[*active_camera]; }

                        if(cam && cam->has_component<vierkant::camera_component_t>()) { m_render_camera = cam; }
                        else
                        {
                            spdlog::warn("scene-data: active_camera ({}) does not resolve to a camera", *active_camera);
                        }
                    }

                    m_scene_id = scene_assets[0].scene_id;
                    m_scene->root()->name = top_scene.root->name.empty() ? "scene" : top_scene.root->name;
                    m_scene->environment_factor = scene_assets[0].scene_data.environment_factor;

                    // reset host-side store; the GPU store is pruned below once the new scene is assembled
                    m_material_data = {};
                    m_texture_paths.clear();
                }
                else
                {
                    m_scene->add_object(top_scene.root);
                }

                const auto &provider = m_scene->asset_provider();

                // material-library roots: everything loaded from the scene's material-bundle(s), so
                // deliberately-authored materials survive the prune even when no mesh references them
                std::unordered_set<vierkant::MaterialId> library_materials;

                // same for lightsource-assets from the scene-file(s)
                std::unordered_set<vierkant::LightId> library_lights;

                // ...and for imported images, which no material has to reference to stay in the project
                std::unordered_set<vierkant::texture_key_t> library_textures;

                for(const auto &scene_asset: scene_assets)
                {
                    // host-side texture/sampler store (kept for serialization)
                    m_material_data.textures.insert(scene_asset.material_data.textures.begin(),
                                                    scene_asset.material_data.textures.end());
                    m_material_data.texture_samplers.insert(scene_asset.material_data.texture_samplers.begin(),
                                                            scene_asset.material_data.texture_samplers.end());
                    // ...and inline authored samplers from the scene-JSON
                    m_material_data.texture_samplers.insert(scene_asset.scene_data.texture_samplers.begin(),
                                                            scene_asset.scene_data.texture_samplers.end());

                    // GPU runtime store (the AssetProvider owns the materials)
                    for(const auto &mat: scene_asset.material_data.materials | std::views::values)
                    {
                        provider->add_material(mat);
                        library_materials.insert(mat.id);
                    }
                    // inline authored materials from scene-JSON.
                    // bundle-materials loop above is a no-op for freshly-saved scenes
                    for(const auto &mat: scene_asset.scene_data.materials | std::views::values)
                    {
                        provider->add_material(mat);
                        library_materials.insert(mat.id);
                    }
                    for(const auto &[key, tex]: scene_asset.gpu_textures) { provider->add_texture(key, tex); }

                    for(const auto &[tex_id, path]: scene_asset.texture_paths)
                    {
                        m_texture_paths[tex_id] = path;
                        library_textures.insert({tex_id, vierkant::SamplerId::nil()});
                    }

                    for(const auto &l: scene_asset.scene_data.lights | std::views::values)
                    {
                        provider->add_light(l);
                        library_lights.insert(l.id);
                    }
                }

                if(clear_scene)
                {
                    // drop assets from the previous scene (keeping the material-library roots), then
                    // re-assert the always-present primitives
                    m_scene->prune_assets(library_materials, library_lights, library_textures);
                    provider->add_material(m_primitive_material);
                    provider->add_texture({m_primitive_texture_id, vierkant::SamplerId::nil()}, m_primitive_texture);
                    provider->add_texture({m_noise_texture_id, vierkant::SamplerId::nil()}, m_noise_texture);
                }
            }
            if(m_path_tracer) { m_path_tracer->reset_accumulator(); }

            // log timing
            auto build_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::high_resolution_clock::now() - start_time)
                                    .count() /
                            1000.f;
            spdlog::debug("done building scene ({:.2f} s): {}", build_ms, m_scene_paths[m_scene_id].string());
        };
        main_queue().post(done_cb);
    };
    background_queue().post(load_task);
}

vierkant::model::load_mesh_result_t VierkantEd::load_mesh(const std::filesystem::path &path)
{
    ++m_num_loading;
    vierkant::model::load_mesh_result_t result;

    bool is_primitive = false;
    for(const auto &[prim_type, prim_name]: vierkant::AssetProvider::primitive_names())
    {
        if(path == prim_name)
        {
            is_primitive = true;
            result.mesh = m_scene->asset_provider()->primitive_mesh(prim_type);
            result.materials = {{m_primitive_material.id, m_primitive_material}};
            break;
        }
    }


    if(!is_primitive && !path.empty())
    {
        // 'path' is a project-key (root-relative, portable). identity is seeded from that key,
        // while all file-I/O happens against the key resolved to an absolute path.
        const std::string key = path.generic_string();
        const std::filesystem::path abs = resolve(key);
        spdlog::debug("loading model '{}'", abs.string());

        // opt-in to CPU opacity-micromap baking (alpha-masked geometry only)
        std::optional<vierkant::model::omm_gen_params_t> omm_params;
        if(m_settings.opacity_micromaps) { omm_params = vierkant::model::omm_gen_params_t{}; }

        // canonical cache-path for filename+params (hash uses filename() only), search existing bundle
        std::filesystem::path bundle_path = m_project_root / g_cache_path / g_model_store_path /
                                            vierkant::model_bundle_filename(abs, m_settings.mesh_buffer_params,
                                                                            m_settings.texture_compression, omm_params);

        auto mesh_id = vierkant::MeshId::from_name(key);
        bool bundle_created = false;
        auto model_assets = load_asset_bundle(bundle_path);

        if(!model_assets)
        {
            // load model-file and bake a self-contained asset-bundle (lods/meshlets/texture-compression)
            // seed asset-ids from the stable project-key (not the machine-local absolute path), so
            // baked texture/material/sampler-ids survive project relocation
            vierkant::bundle_params_t bundle_params = {.mesh_buffer_params = m_settings.mesh_buffer_params,
                                                       .compress_textures = m_settings.texture_compression,
                                                       .omm_params = omm_params,
                                                       .id_seed = key,
                                                       .pool = &background_queue()};
            model_assets = vierkant::create_model_bundle(abs, bundle_params);

            if(!model_assets)
            {
                --m_num_loading;
                return {};
            }
            bundle_created = true;
        }

        vierkant::model::load_mesh_params_t load_params = {};
        load_params.device = m_device;
        load_params.load_queue = m_queue_model_loading;
        load_params.mesh_buffers_params = m_settings.mesh_buffer_params;
        load_params.buffer_flags = m_mesh_buffer_flags;

        // forward OMM params; load_mesh adopts pre-baked bundle data if present, else live-bakes
        load_params.omm_params = omm_params;

        result = vierkant::model::load_mesh(load_params, *model_assets);
        result.mesh->id = mesh_id;

        // load_mesh keyed the OMM-cache on the mesh-id it assigned internally; re-stamp with the
        // final scene mesh-id so RayBuilder lookups (which use the scene mesh) hit, then accumulate
        for(auto &[omm_key, omm_entry]: result.omm_cache)
        {
            m_scene_omm_cache[{mesh_id, omm_key.entry_index, omm_key.color_texture_id}] = std::move(omm_entry);
        }

        // merge loaded materials/textures/samplers into the GPU runtime store
        m_scene->asset_provider()->populate(result);

        --m_num_loading;

        // populate stores the gpu-mesh only; attach the persist-able bundle for physics
        m_scene->asset_provider()->add_mesh(
                mesh_id,
                {.mesh = result.mesh, .bundle = std::get<vierkant::mesh_buffer_bundle_t>(model_assets->geometry_data)});

        if(bundle_created && m_settings.cache_mesh_bundles)
        {
            background_queue().post([this, mesh_assets = std::move(model_assets), bundle_path]() {
                save_asset_bundle(*mesh_assets, bundle_path);
            });
        }
    }

    // store mesh/path
    m_model_paths[result.mesh->id] = path;
    return result;
}

std::optional<vierkant::scene_data_t> VierkantEd::load_scene_data(const std::filesystem::path &path)
{
    // create and open a character archive for input
    std::ifstream file_stream(path.string());

    if(file_stream.is_open())
    {
        spdlog::debug("loading scene: {}", path.string());
        return vierkant::load_scene_data(file_stream);
    }
    return {};
}

std::optional<std::filesystem::path> VierkantEd::zip_archive_path() const
{
    if(m_settings.cache_zip_archive) { return m_project_root / g_zip_path; }
    return {};
}

void VierkantEd::save_asset_bundle(const vierkant::model::model_assets_t &mesh_assets,
                                   const std::filesystem::path &path) const
{ vierkant::save_bundle_file(mesh_assets, path, zip_archive_path()); }

std::optional<vierkant::model::model_assets_t> VierkantEd::load_asset_bundle(const std::filesystem::path &path) const
{ return vierkant::load_model_bundle_file(path, m_project_root / g_zip_path); }

void VierkantEd::save_material_bundle(const vierkant::material_data_t &material_data,
                                      const std::filesystem::path &path) const
{ vierkant::save_bundle_file(material_data, path, zip_archive_path()); }

std::optional<vierkant::material_data_t> VierkantEd::load_material_bundle(const std::filesystem::path &path) const
{ return vierkant::load_material_bundle_file(path, m_project_root / g_zip_path); }

void VierkantEd::save_texture_bundle(const vierkant::texture_variant_t &texture,
                                     const std::filesystem::path &path) const
{ vierkant::save_bundle_file(texture, path, zip_archive_path()); }

std::optional<vierkant::texture_variant_t> VierkantEd::load_texture_bundle(const std::filesystem::path &path) const
{ return vierkant::load_texture_bundle_file(path, m_project_root / g_zip_path); }

void VierkantEd::save_environment_bundle(const vierkant::environment_assets_t &assets,
                                         const std::filesystem::path &path) const
{ vierkant::save_bundle_file(assets, path, zip_archive_path()); }

std::optional<vierkant::environment_assets_t>
VierkantEd::load_environment_bundle(const std::filesystem::path &path) const
{ return vierkant::load_environment_bundle_file(path, m_project_root / g_zip_path); }

bool VierkantEd::parse_override_settings(int argc, char *argv[])
{
    // available options
    cxxopts::Options options(argv[0], "3d-model viewer with rasterization and path-tracer backends\n");
    options.positional_help("[<model-file>] [<hdr-image>]");
    options.add_options()("help", "print this help message");
    options.add_options()("w,width", "window width in px", cxxopts::value<uint32_t>());
    options.add_options()("h,height", "window height in px", cxxopts::value<uint32_t>());
    options.add_options()("v,verbose", "verbose printing (-v: debug, -vv: trace)");
    options.add_options()("q,quiet", "minimal printing");
    options.add_options()("log-file", "enable logging to a file", cxxopts::value<std::string>());
    options.add_options()("f,fullscreen", "enable fullscreen");
    options.add_options()("no-fullscreen", "disable fullscreen");
    options.add_options()("vsync", "enable vsync");
    options.add_options()("no-vsync", "disable vsync");
    options.add_options()("color-mode", "swapchain color-mode (sdr | sdr10 | hdr10)", cxxopts::value<std::string>());
    options.add_options()("font", "provide a font-file (.ttf | .otf)", cxxopts::value<std::string>());
    options.add_options()("font-size", "provide a font-size", cxxopts::value<float>());
    options.add_options()("validation", "enable vulkan validation");
    options.add_options()("no-validation", "disable vulkan validation");
    options.add_options()("l,labels", "enable vulkan debug-labels");
    options.add_options()("no-labels", "disable vulkan debug-labels");
    options.add_options()("raytracing", "enable vulkan raytracing extensions");
    options.add_options()("no-raytracing", "disable vulkan raytracing extensions");
    options.add_options()("mesh-shader", "enable vulkan mesh-shader extensions");
    options.add_options()("no-mesh-shader", "disable vulkan mesh-shader extensions");
    options.add_options()("descriptor-heap", "enable vulkan descriptor-heap extension");
    options.add_options()("no-descriptor-heap", "disable vulkan descriptor-heap extension");
    options.add_options()("project-root", "asset/project root all scene-paths resolve against",
                          cxxopts::value<std::string>());
    options.add_options()("files", "provided input files", cxxopts::value<std::vector<std::string>>());
    options.parse_positional("files");

    cxxopts::ParseResult result;

    try
    {
        result = options.parse(argc, argv);
    } catch(std::exception &e)
    {
        spdlog::error(e.what());
        return false;
    }

    // establish the project-root: an explicit --project-root wins; otherwise the first opened
    // scene-file's parent dir becomes the root; else it stays CWD (default). set once per session.
    if(result.count("project-root"))
    {
        m_project_root =
                std::filesystem::weakly_canonical(std::filesystem::absolute(result["project-root"].as<std::string>()));
        m_project_root_explicit = true;
        spdlog::debug("project root (explicit): {}", m_project_root.string());
    }

    if(result.count("files"))
    {
        const auto &files = result["files"].as<std::vector<std::string>>();

        // root = parent-dir of the first opened scene-file (unless --project-root was given)
        if(!m_project_root_explicit)
        {
            for(const auto &f: files)
            {
                if(std::filesystem::path(f).extension() == ".json")
                {
                    establish_project_root(f);
                    break;
                }
            }
        }

        for(const auto &f: files)
        {
            switch(crocore::filesystem::get_file_type(f))
            {
                case crocore::filesystem::FileType::IMAGE: m_scene_data.environment_path = project_key(f); break;

                case crocore::filesystem::FileType::MODEL:
                {
                    vierkant::MeshId mesh_id;
                    m_scene_data.model_paths = {{mesh_id, project_key(f)}};
                    vierkant::scene_node_t node = {};
                    node.name = std::filesystem::path(f).filename().string();
                    node.mesh_state = {mesh_id};
                    m_scene_data.nodes = {node};
                    m_scene_data.scene_roots = {0};
                    break;
                }

                default:
                {
                    if(auto scene_data = load_scene_data(f))
                    {
                        m_scene_data = *scene_data;
                        // remember the real top-scene key so the derived bundle-path resolves (setup()
                        // otherwise defaults this to s_default_scene_path).
                        m_scene_paths[m_scene_id] = project_key(f);
                    }
                }
                break;
            }
        }
    }

    // print usage
    if(result.count("help"))
    {
        spdlog::set_pattern("%v");
        spdlog::info("\n{}", options.help());
        return false;
    }
    if(result.count("width")) { m_settings.window_info.size.x = (int) result["width"].as<uint32_t>(); }
    if(result.count("height")) { m_settings.window_info.size.y = (int) result["height"].as<uint32_t>(); }
    if(result.count("log-file")) { m_settings.log_file = result["log-file"].as<std::string>(); }
    if(result.count("fullscreen")) { m_settings.window_info.fullscreen = true; }
    if(result.count("no-fullscreen")) { m_settings.window_info.fullscreen = false; }
    if(result.count("vsync")) { m_settings.window_info.vsync = true; }
    if(result.count("no-vsync")) { m_settings.window_info.vsync = false; }
    if(result.count("color-mode"))
    {
        using ColorMode = vierkant::SwapChain::ColorMode;
        const std::map<std::string, ColorMode> color_modes = {{"sdr", ColorMode::SDR},
                                                              {"sdr10", ColorMode::SDR10},
                                                              {"hdr10", ColorMode::HDR10}};
        auto it = color_modes.find(result["color-mode"].as<std::string>());
        if(it != color_modes.end()) { m_settings.window_info.color_mode = it->second; }
        else
        {
            spdlog::warn("unknown color-mode: {}", result["color-mode"].as<std::string>());
        }
    }
    if(result.count("font")) { m_settings.font_url = result["font"].as<std::string>(); }
    if(result.count("font-size")) { m_settings.ui_font_scale = result["font-size"].as<float>(); }
    if(result.count("validation")) { m_settings.use_validation = true; }
    if(result.count("no-validation")) { m_settings.use_validation = false; }
    if(result.count("labels")) { m_settings.use_debug_labels = true; }
    if(result.count("no-labels")) { m_settings.use_debug_labels = false; }
    // -v: debug, -vv: trace. cxxopts counts repeated short flags, so no value-type is needed - and
    // giving this flag one is what breaks the grouping
    if(auto verbosity = result.count("verbose"))
    {
        m_settings.log_level = verbosity > 1 ? spdlog::level::trace : spdlog::level::debug;
    }
    if(result.count("quiet")) { m_settings.log_level = spdlog::level::info; }
    if(result.count("raytracing"))
    {
        m_settings.enable_ray_query_features = true;
        m_settings.enable_raytracing_pipeline_features = true;
        m_settings.path_tracing = true;
    }
    if(result.count("no-raytracing"))
    {
        m_settings.enable_ray_query_features = false;
        m_settings.enable_raytracing_pipeline_features = false;
        m_settings.path_tracing = false;
    }
    if(result.count("mesh-shader")) { m_settings.enable_mesh_shader_device_features = true; }
    if(result.count("no-mesh-shader")) { m_settings.enable_mesh_shader_device_features = false; }
    if(result.count("descriptor-heap")) { m_settings.enable_descriptor_heap = true; }
    if(result.count("no-descriptor-heap")) { m_settings.enable_descriptor_heap = false; }
    spdlog::set_level(m_settings.log_level);
    return true;
}