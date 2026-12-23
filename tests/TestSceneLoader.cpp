#include <fstream>
#include <random>

#include <crocore/Image.hpp>
#include <vierkant/SceneLoader.hpp>

#include "test_context.hpp"

namespace
{

//! a project-directory with textured models and scene-files, removed on destruction.
struct test_project_t
{
    vierkant::project_paths_t paths = {
            .root = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path()) /
                    ("vierkant_loader_test_" + std::to_string(std::random_device()()))};

    test_project_t() { std::filesystem::create_directories(paths.root); }
    ~test_project_t() { std::filesystem::remove_all(paths.root); }

    void add_image(const std::string &key) const
    {
        std::vector<uint8_t> pixels(64 * 64 * 4, 128);
        crocore::save_image_to_file(crocore::Image_<uint8_t>::create(pixels.data(), 64, 64, 4),
                                    paths.resolve(key).string());
    }

    //! a triangle using its own image
    void add_model(const std::string &name) const
    {
        add_image(name + ".png");
        constexpr float positions[] = {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
        std::ofstream(paths.root / (name + ".bin"), std::ios::binary)
                .write(reinterpret_cast<const char *>(positions), sizeof(positions));
        std::ofstream(paths.root / (name + ".gltf")) << R"({"asset": {"version": "2.0"}, "scene": 0,
            "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0, "name": "node"}],
            "meshes": [{"primitives": [{"attributes": {"POSITION": 0}, "material": 0}]}],
            "materials": [{"name": "mat", "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}}}],
            "textures": [{"source": 0}], "images": [{"uri": ")"
                                                     << name << R"(.png"}],
            "accessors": [{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3",
                           "min": [0, 0, 0], "max": [1, 1, 0]}],
            "bufferViews": [{"buffer": 0, "byteLength": 36}],
            "buffers": [{"uri": ")" << name << R"(.bin", "byteLength": 36}]})";
    }

    void add_scene(const std::string &key, const vierkant::scene_data_t &data) const
    {
        std::ofstream ofs(paths.resolve(key));
        vierkant::save_scene_data(ofs, data);
    }

    [[nodiscard]] size_t num_cached(const std::string &sub_dir) const
    {
        const auto dir = paths.root / "cache" / sub_dir;
        if(!std::filesystem::exists(dir)) { return 0; }
        return std::distance(std::filesystem::directory_iterator(dir), std::filesystem::directory_iterator());
    }
};

//! append a node using a model
void add_node(vierkant::scene_data_t &data, const std::string &model_key)
{
    const auto mesh_id = vierkant::MeshId::from_name(model_key);
    data.model_paths[mesh_id] = model_key;
    data.scene_roots.push_back(data.nodes.size());
    auto &node = data.nodes.emplace_back();
    node.name = model_key;
    node.mesh_state = {mesh_id};
}

//! a deadlock has to fail the test instead of blocking it. the loader would block on destruction, so give up.
template<typename T>
T get_or_abort(std::future<T> &future)
{
    if(future.wait_for(std::chrono::seconds(60)) != std::future_status::ready)
    {
        std::cerr << "load did not finish" << std::endl;
        std::abort();
    }
    return future.get();
}

const vierkant::Mesh *mesh_of(const vierkant::Object3DPtr &object)
{
    const auto *cmp = object->get_component_ptr<vierkant::mesh_component_t>();
    return cmp ? cmp->mesh.get() : nullptr;
}

}// namespace

using CommitMode = vierkant::SceneLoader::CommitMode;

// more models than threads, none of them cached, and two scenes at once
TEST(SceneLoader, uncached_models_few_threads)
{
    vulkan_test_context_t context;
    test_project_t project;
    constexpr uint32_t num_models = 4;

    vierkant::scene_data_t scene_data[2];
    for(uint32_t i = 0; i < 2 * num_models; ++i)
    {
        const auto name = "model_" + std::to_string(i);
        project.add_model(name);
        add_node(scene_data[i % 2], name + ".gltf");
    }

    for(const uint32_t num_threads: {1, 4})
    {
        std::filesystem::remove_all(project.paths.root / "cache");
        crocore::ThreadPoolClassic pool(num_threads);
        auto loader =
                vierkant::SceneLoader::create({.device = context.device,
                                               .project = project.paths,
                                               .settings = {.bake = {.compress_textures = true}, .write_cache = true},
                                               .pool = &pool});
        auto future_a = loader->load_scene(scene_data[0], {});
        auto future_b = loader->load_scene(scene_data[1], {});
        auto loaded_a = get_or_abort(future_a);
        auto loaded_b = get_or_abort(future_b);
        ASSERT_TRUE(loaded_a && loaded_b);
        EXPECT_EQ(loaded_a->models.size(), num_models);
        EXPECT_EQ(loaded_b->models.size(), num_models);

        // same again, from cache
        while(project.num_cached("models") < 2 * num_models) { std::this_thread::yield(); }
        auto future_cached = loader->load_scene(scene_data[0], {});
        auto loaded_cached = get_or_abort(future_cached);
        ASSERT_TRUE(loaded_cached);
        EXPECT_EQ(loaded_cached->models.size(), num_models);
    }
}

TEST(SceneLoader, commit_scene)
{
    vulkan_test_context_t context;
    test_project_t project;
    project.add_model("bot");
    project.add_model("tree");
    project.add_image("decal.png");

    // sub-scene with a model
    vierkant::scene_data_t sub_data;
    add_node(sub_data, "tree.gltf");
    project.add_scene("sub.json", sub_data);

    // a model, a primitive, a missing model, a camera, the sub-scene and a missing one
    vierkant::scene_data_t data;
    data.name = "level";
    data.environment_factor = 0.5f;
    add_node(data, "bot.gltf");
    add_node(data, "cube");
    add_node(data, "missing.gltf");
    data.nodes.push_back({.name = "camera"});
    data.nodes.back().components.entries.emplace_back(vierkant::camera_component_t());
    data.active_camera = 3;
    for(const std::string key: {"sub.json", "missing.json"})
    {
        const vierkant::SceneId scene_id;
        data.scene_paths[scene_id] = key;
        data.nodes.push_back({.name = key, .scene_id = scene_id});
    }
    data.scene_roots = {0, 1, 2, 3, 4, 5};
    const auto decal_id = vierkant::TextureId::from_name("decal.png");
    data.texture_paths[decal_id] = "decal.png";

    // a material without any user
    vierkant::material_t material;
    material.name = "library";
    data.materials[material.id] = material;
    project.add_scene("level.json", data);

    auto scene = vierkant::Scene::create();
    auto &provider = *scene->asset_provider();
    auto loader = vierkant::SceneLoader::create({.device = context.device, .project = project.paths});
    loader->register_primitives(provider);
    const auto num_textures = provider.textures().size(), num_materials = provider.materials().size();

    auto future = loader->load_scene("level.json");
    auto loaded = get_or_abort(future);
    ASSERT_TRUE(loaded);

    // loading alone changes nothing
    const auto bot_id = vierkant::MeshId::from_name("bot.gltf");
    EXPECT_TRUE(scene->root()->children.empty());
    EXPECT_EQ(provider.textures().size(), num_textures);
    EXPECT_EQ(provider.materials().size(), num_materials);
    EXPECT_FALSE(provider.mesh_asset(bot_id));
    EXPECT_FALSE(loader->model_paths().contains(bot_id));

    auto old_object = scene->create_object();
    scene->add_object(old_object);
    auto instance = loader->commit(*scene, std::move(*loaded), CommitMode::Replace);

    EXPECT_EQ(instance.root, scene->root());
    EXPECT_EQ(scene->root()->name, "level");
    EXPECT_EQ(scene->environment_factor, 0.5f);
    const std::vector<vierkant::Object3DPtr> objects(scene->root()->children.begin(), scene->root()->children.end());
    ASSERT_EQ(objects.size(), 6);
    ASSERT_TRUE(mesh_of(objects[0]));
    EXPECT_EQ(mesh_of(objects[0])->id, bot_id);
    EXPECT_TRUE(mesh_of(objects[1]));
    EXPECT_FALSE(mesh_of(objects[2]));
    EXPECT_EQ(instance.active_camera, objects[3]);
    ASSERT_EQ(objects[4]->children.size(), 1);
    EXPECT_TRUE(mesh_of(objects[4]->children.front()));
    EXPECT_TRUE(objects[5]->children.empty());

    // the mesh along with its host-side geometry, for physics
    ASSERT_TRUE(provider.mesh_asset(bot_id));
    EXPECT_TRUE(provider.mesh_asset(bot_id)->bundle);

    // unused library-assets survive
    EXPECT_TRUE(provider.material(material.id));
    EXPECT_TRUE(provider.texture({decal_id, vierkant::SamplerId::nil()}));

    // paths required for saving, including the missing sub-scene
    EXPECT_EQ(loader->model_paths().at(bot_id), "bot.gltf");
    EXPECT_EQ(loader->texture_paths().at(decal_id), "decal.png");
    for(const auto &[id, key]: data.scene_paths) { EXPECT_EQ(loader->scene_paths().at(id), key); }

    // adding keeps what is there. nothing is cached, so this bakes again
    future = loader->load_scene("sub.json");
    loaded = get_or_abort(future);
    ASSERT_TRUE(loaded);
    instance = loader->commit(*scene, std::move(*loaded), CommitMode::Add);
    EXPECT_EQ(scene->root()->children.size(), 7);
    EXPECT_EQ(instance.root->children.size(), 1);
    EXPECT_FALSE(instance.active_camera);
    EXPECT_EQ(project.num_cached("models"), 0);

    // replacing drops unused models
    vierkant::scene_data_t cube_data;
    add_node(cube_data, "cube");
    future = loader->load_scene(cube_data, {});
    loader->commit(*scene, *get_or_abort(future), CommitMode::Replace);
    EXPECT_EQ(scene->root()->children.size(), 1);
    EXPECT_FALSE(provider.mesh_asset(bot_id));
}

TEST(SceneLoader, commit_model_texture)
{
    vulkan_test_context_t context;
    test_project_t project;
    project.add_model("bot");

    auto scene = vierkant::Scene::create();
    crocore::ThreadPoolClassic pool(1);
    auto loader = vierkant::SceneLoader::create({.device = context.device, .project = project.paths, .pool = &pool});

    auto model_future = loader->load_model("bot.gltf");
    auto model = get_or_abort(model_future);
    ASSERT_TRUE(model);
    const auto assets = loader->commit(*scene, std::move(*model));
    ASSERT_TRUE(assets.mesh);
    EXPECT_TRUE(scene->asset_provider()->mesh_asset(assets.mesh->id));

    auto texture_future = loader->load_texture("bot.png", vierkant::bcn::BC7);
    auto texture = get_or_abort(texture_future);
    ASSERT_TRUE(texture);
    const auto texture_id = loader->commit(*scene, std::move(*texture));
    EXPECT_TRUE(scene->asset_provider()->texture({texture_id, vierkant::SamplerId::nil()}));

    // failures are reported
    auto missing_scene = loader->load_scene("missing.json");
    auto missing_model = loader->load_model("missing.gltf");
    auto missing_texture = loader->load_texture("missing.png", vierkant::bcn::BC7);
    EXPECT_FALSE(get_or_abort(missing_scene));
    EXPECT_FALSE(get_or_abort(missing_model));
    EXPECT_FALSE(get_or_abort(missing_texture));
}

TEST(SceneLoader, destroy_while_loading)
{
    vulkan_test_context_t context;
    test_project_t project;
    vierkant::scene_data_t data;
    for(uint32_t i = 0; i < 4; ++i)
    {
        project.add_model("model_" + std::to_string(i));
        add_node(data, "model_" + std::to_string(i) + ".gltf");
    }
    crocore::ThreadPoolClassic pool(2);
    for(uint32_t i = 0; i < 10; ++i)
    {
        auto loader =
                vierkant::SceneLoader::create({.device = context.device, .project = project.paths, .pool = &pool});
        auto running = loader->load_scene(data, {}), queued = loader->load_scene(data, {});
        std::this_thread::sleep_for(std::chrono::milliseconds(2 * i));
        loader.reset();

        // both futures are done, one way or another
        for(auto *future: {&running, &queued})
        {
            EXPECT_EQ(future->wait_for(std::chrono::seconds(0)), std::future_status::ready);
        }
    }
}
