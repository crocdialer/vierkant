#include "vierkant_ed.hpp"
#include <crocore/filesystem.hpp>
#include <cxxopts.hpp>
#include <fstream>
#include <vierkant/Visitor.hpp>
#include <vierkant/cubemap_utils.hpp>

#include "vierkant_ed_serialization.hpp"
#include <vierkant/bundle.hpp>

#include <ranges>

using double_second = std::chrono::duration<double>;

void VierkantEd::establish_project_root(const std::filesystem::path &top_scene_path)
{
    // an explicit --project-root always wins and is never overridden by a scene-open.
    if(m_project_root_explicit) { return; }

    if(!top_scene_path.empty())
    {
        auto abs = std::filesystem::weakly_canonical(std::filesystem::absolute(top_scene_path));
        m_project.root = abs.parent_path();
    }
    else
    {
        m_project.root = std::filesystem::current_path();
    }
    spdlog::debug("project root: {}", m_project.root.string());
}

void VierkantEd::load_project_settings()
{
    if(auto bake = vierkant::load_bake_settings(m_project.bake_settings())) { m_settings.bake = *bake; }
}

vierkant::SceneLoader &VierkantEd::scene_loader()
{
    m_scene_loader->settings = {.bake = m_settings.bake,
                                .write_cache = m_settings.cache_mesh_bundles,
                                .zip_cache = m_settings.cache_zip_archive};
    return *m_scene_loader;
}

void VierkantEd::poll_pending_loads()
{
    // a finished load may start others
    auto pending_loads = std::move(m_pending_loads);
    m_pending_loads.clear();
    std::erase_if(pending_loads, [](auto &poll_fn) { return poll_fn(); });
    std::ranges::move(pending_loads, std::back_inserter(m_pending_loads));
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
    auto done_cb = [this, params, start_time = std::chrono::steady_clock::now()](
                           std::optional<vierkant::loaded_model_t> loaded_model) {
        if(!loaded_model) { return; }
        const auto load_mesh_result = m_scene_loader->commit(*m_scene, std::move(*loaded_model));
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
                    filter_key_t key = {mesh_entry.material_index, mesh_entry.vertex_offset, mesh_entry.num_vertices,
                                        mesh_entry.lods.front().base_index, mesh_entry.lods.front().num_indices};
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
    };
    on_loaded(scene_loader().load_model(params.path.generic_string()), std::move(done_cb));
}

void VierkantEd::load_texture(const std::string &path)
{
    auto done_cb = [this, start_time = std::chrono::steady_clock::now()](
                           std::optional<vierkant::loaded_texture_t> loaded_texture) {
        if(!loaded_texture) { return; }
        const auto key = loaded_texture->key;
        const auto texture_id = m_scene_loader->commit(*m_scene, std::move(*loaded_texture));

        auto dur = double_second(std::chrono::steady_clock::now() - start_time);
        spdlog::debug("loaded image '{}' ({}) -- ({:03.2f})", key, texture_id.str(), dur.count());
    };

    // no material binds a fresh import yet. scene-load picks BC5 once one uses it as normal-map
    on_loaded(scene_loader().load_texture(m_project.key(path), vierkant::bcn::BC7), std::move(done_cb));
}

void VierkantEd::load_environment(const std::string &path)
{
    auto key = m_project.key(path);

    auto load_task = [this, key]() {
        auto start_time = std::chrono::steady_clock::now();

        vierkant::ImagePtr skybox, conv_lambert, conv_ggx;
        const auto cache_path = m_project.environment_bundle(key);

        // the ggx roughness-cascade takes 1024 importance-samples per texel, so a cache-hit here
        // skips by far the most expensive part of opening a scene.
        if(auto env_assets = load_environment_bundle(cache_path))
        {
            auto lock = std::lock_guard(*m_device->queue_asset(m_queue_image_loading)->mutex);
            skybox = vierkant::upload_cubemap(m_device, env_assets->skybox, m_queue_image_loading);
            conv_lambert = vierkant::upload_cubemap(m_device, env_assets->conv_lambert, m_queue_image_loading);
            conv_ggx = vierkant::upload_cubemap(m_device, env_assets->conv_ggx, m_queue_image_loading);
        }
        else if(auto img = crocore::create_image_from_file(m_project.resolve(key).string(), 4))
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
                conv_lambert =
                        vierkant::create_convolution_lambert(m_device, skybox, vierkant::environment_lambert_size,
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
            load_model_params_t load_params = {m_project.key(path)};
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
                    build_scene(loaded_scene, clear, m_project.key(path));
                }
            }
            break;
        default: break;
    }
}

void VierkantEd::save_scene(std::filesystem::path path)
{
    // empty path: save the current scene
    if(path.empty()) { path = m_project.resolve(m_scene_key); }
    spdlog::debug("save scene: {}", path.string());
    m_scene_key = m_project.key(path);

    // scene traversal
    auto data = vierkant::create_scene_data(*m_scene->root(), m_render_camera.get());
    data.environment_path = m_scene_data.environment_path;
    data.environment_factor = m_scene->environment_factor;

    // derived (texture-)bundle savepath under the project-root cache. no longer stored in the
    // scene-JSON (recomputed on load from the scene-filename) -> removes a persisted path (W4).
    auto material_path = m_project.material_bundle(path.string());

    // lightsource-assets
    data.lights = m_scene->asset_provider()->lights();

    // material- and sampler-assets stored in scene-JSON (like lights).
    data.materials = m_scene->asset_provider()->materials();
    data.texture_samplers = m_scene_loader->material_data().texture_samplers;

    // imported images, referenced by their source-path (their pixels live in the texture-cache)
    const auto &texture_paths = m_scene_loader->texture_paths();
    data.texture_paths = {texture_paths.begin(), texture_paths.end()};

    // paths of the sub-scenes and models the nodes reference
    const auto &scene_paths = m_scene_loader->scene_paths();
    const auto &model_paths = m_scene_loader->model_paths();
    for(const auto &node: data.nodes)
    {
        if(node.scene_id)
        {
            if(auto it = scene_paths.find(*node.scene_id); it != scene_paths.end())
            {
                data.scene_paths[*node.scene_id] = it->second;
            }
        }
        if(node.mesh_state)
        {
            if(auto it = model_paths.find(node.mesh_state->mesh_id); it != model_paths.end())
            {
                data.model_paths[node.mesh_state->mesh_id] = it->second;
            }
        }
    }

    std::ofstream ofs(path.string());
    try
    {
        vierkant::save_scene_data(ofs, data);
    } catch(std::exception &e) { spdlog::error(e.what()); }

    // applications sharing this project need the same settings to find its cached assets
    vierkant::save_bake_settings(m_settings.bake, m_project.bake_settings());

    // path-backed images are reloadable from their source via the texture-cache, so the scene-bundle
    // keeps only textures that have no source-file (e.g. procedural ones).
    vierkant::material_data_t texture_bundle;
    for(const auto &[tex_id, texture]: m_scene_loader->material_data().textures)
    {
        if(!texture_paths.contains(tex_id)) { texture_bundle.textures[tex_id] = texture; }
    }
    save_material_bundle(texture_bundle, material_path);
}

void VierkantEd::build_scene(const std::optional<vierkant::scene_data_t> &scene_data_in, bool clear_scene,
                             const std::string &scene_key)
{
    auto done_cb = [this, clear_scene, scene_key, start_time = std::chrono::steady_clock::now()](
                           std::optional<vierkant::loaded_scene_t> loaded_scene) {
        if(!loaded_scene) { return; }

        using CommitMode = vierkant::SceneLoader::CommitMode;
        const auto instance = m_scene_loader->commit(*m_scene, std::move(*loaded_scene),
                                                     clear_scene ? CommitMode::Replace : CommitMode::Add);
        if(clear_scene)
        {
            // without a stored camera, view the scene through the editor-camera
            m_render_camera = instance.active_camera ? instance.active_camera : m_editor_camera;
            m_scene_key = scene_key;
            m_scene->asset_provider()->add_texture({m_noise_texture_id, vierkant::SamplerId::nil()}, m_noise_texture);
        }
        if(m_path_tracer) { m_path_tracer->reset_accumulator(); }

        auto dur = double_second(std::chrono::steady_clock::now() - start_time);
        spdlog::debug("done building scene ({:.2f} s): {}", dur.count(), scene_key);
    };

    if(scene_data_in)
    {
        // load background (resolve the stored env-key to an openable path)
        if(clear_scene && !scene_data_in->environment_path.empty())
        {
            load_file(m_project.resolve(scene_data_in->environment_path).string(), false);
        }
        on_loaded(scene_loader().load_scene(*scene_data_in, scene_key), std::move(done_cb));
    }
    else
    {
        // default-scene: a single cube
        const auto mesh_id = vierkant::MeshId::from_name("cube");
        vierkant::scene_node_t node = {};
        node.name = "cube";
        node.mesh_state = {mesh_id};
        vierkant::scene_data_t scene_data = {};
        scene_data.model_paths = {{mesh_id, "cube"}};
        scene_data.nodes = {node};
        scene_data.scene_roots = {0};
        on_loaded(scene_loader().load_scene(std::move(scene_data), {}), std::move(done_cb));
    }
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
    if(m_settings.cache_zip_archive) { return m_project.zip_archive(); }
    return {};
}

void VierkantEd::save_material_bundle(const vierkant::material_data_t &material_data,
                                      const std::filesystem::path &path) const
{ vierkant::save_bundle_file(material_data, path, zip_archive_path()); }

void VierkantEd::save_environment_bundle(const vierkant::environment_assets_t &assets,
                                         const std::filesystem::path &path) const
{ vierkant::save_bundle_file(assets, path, zip_archive_path()); }

std::optional<vierkant::environment_assets_t>
VierkantEd::load_environment_bundle(const std::filesystem::path &path) const
{ return vierkant::load_environment_bundle_file(path, m_project.zip_archive()); }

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
        m_project.root =
                std::filesystem::weakly_canonical(std::filesystem::absolute(result["project-root"].as<std::string>()));
        m_project_root_explicit = true;
        spdlog::debug("project root (explicit): {}", m_project.root.string());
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
                case crocore::filesystem::FileType::IMAGE: m_scene_data.environment_path = m_project.key(f); break;

                case crocore::filesystem::FileType::MODEL:
                {
                    vierkant::MeshId mesh_id;
                    m_scene_data.model_paths = {{mesh_id, m_project.key(f)}};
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
                        m_scene_key = m_project.key(f);
                    }
                }
                break;
            }
        }
    }

    // the project-root is final from here on
    load_project_settings();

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