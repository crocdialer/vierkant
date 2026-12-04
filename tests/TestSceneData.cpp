#include <gtest/gtest.h>
#include <sstream>

#include <vierkant/scene_data.hpp>

using namespace vierkant;

namespace
{

//! a two-bone chain, enough for a bone-mirror
vierkant::MeshPtr create_skinned_mesh()
{
    auto mesh = vierkant::Mesh::create();

    auto root_bone = std::make_shared<nodes::node_t>();
    root_bone->name = "root_bone";
    root_bone->id = nodes::NodeId::from_name(root_bone->name);
    root_bone->index = 0;

    auto child_bone = std::make_shared<nodes::node_t>();
    child_bone->name = "child_bone";
    child_bone->id = nodes::NodeId::from_name(child_bone->name);
    child_bone->index = 1;
    child_bone->parent = root_bone;
    root_bone->children = {child_bone};

    mesh->root_bone = root_bone;
    return mesh;
}

std::string to_json(const scene_data_t &data)
{
    std::stringstream ss;
    save_scene_data(ss, data);
    return ss.str();
}

std::optional<scene_data_t> from_json(const std::string &str)
{
    std::stringstream ss(str);
    return load_scene_data(ss);
}

}// namespace

TEST(SceneData, round_trip)
{
    auto scene = Scene::create();
    scene->root()->name = "test_scene";
    auto mesh = create_skinned_mesh();

    auto parent = scene->create_object();
    parent->name = "parent";
    parent->set_transform({.translation = {1.f, 2.f, 3.f}});
    parent->add_component<physics_component_t>({.mass = 2.f});
    parent->add_component<lifetime_component_t>({.remaining = 5.0});
    const auto parent_id = parent->add_component<id_component_t>().id;

    auto child = scene->create_object();
    child->name = "child";
    child->enabled = false;
    child->set_transform_space(transform_component_t::ABSOLUTE_ROTATION);
    parent->add_child(child);

    auto camera = scene->create_camera();
    camera->name = "camera";

    // editor-layer objects are not written, with their subtree
    auto gizmo = scene->create_object();
    gizmo->name = "gizmo";
    gizmo->layers = LAYER_EDITOR;
    gizmo->add_child(scene->create_object());

    // an object on a bone
    auto mesh_object = scene->create_mesh_object({mesh});
    mesh_object->name = "skinned";
    scene->ensure_bone_mirror(*mesh_object);
    auto *bone = bone_object_by_id(*mesh_object, nodes::NodeId::from_name("child_bone"));
    ASSERT_TRUE(bone);
    auto hat = scene->create_object();
    hat->name = "hat";
    bone->add_child(hat);

    for(const auto &obj: {parent, camera, gizmo, mesh_object}) { scene->add_object(obj); }

    auto data = create_scene_data(*scene->root(), camera.get());
    EXPECT_EQ(data.name, "test_scene");
    ASSERT_EQ(data.nodes.size(), 5);
    EXPECT_EQ(data.scene_roots.size(), 3);
    ASSERT_TRUE(data.active_camera);
    EXPECT_EQ(data.nodes[*data.active_camera].name, "camera");
    for(const auto &node: data.nodes) { EXPECT_NE(node.name, "gizmo"); }

    auto json = to_json(data);
    auto loaded = from_json(json);
    ASSERT_TRUE(loaded);
    EXPECT_EQ(to_json(*loaded), json);

    // build into a second scene
    auto scene2 = Scene::create();
    const std::unordered_map<MeshId, MeshPtr> meshes = {{mesh->id, mesh}};
    auto built = create_scene_objects(*scene2, {{SceneId::random(), &*loaded, &meshes}});
    ASSERT_EQ(built.size(), 1);
    ASSERT_EQ(built[0].objects.size(), loaded->nodes.size());
    const auto &root = built[0].root;
    EXPECT_EQ(root->name, "test_scene");
    ASSERT_EQ(root->children.size(), 3);

    const auto *parent2 = root->children[0].get();
    EXPECT_EQ(parent2->name, "parent");
    ASSERT_TRUE(parent2->transform());
    EXPECT_EQ(parent2->transform()->translation, glm::vec3(1.f, 2.f, 3.f));
    EXPECT_EQ(parent2->get_component<physics_component_t>().mass, 2.f);
    EXPECT_EQ(parent2->get_component<lifetime_component_t>().remaining, 5.0);
    EXPECT_EQ(parent2->get_component<id_component_t>().id, parent_id);
    EXPECT_EQ(scene2->object_by_id(parent_id), parent2);
    ASSERT_EQ(parent2->children.size(), 1);
    EXPECT_FALSE(parent2->children[0]->enabled);
    EXPECT_EQ(parent2->children[0]->transform_space(), transform_component_t::ABSOLUTE_ROTATION);

    EXPECT_TRUE(built[0].objects[*loaded->active_camera]->has_component<camera_component_t>());

    // the hat is back on its bone
    const auto *hat2 = scene2->any_object_by_name("hat");
    ASSERT_TRUE(hat2 && hat2->parent() && hat2->parent()->has_component<bone_component_t>());
    EXPECT_EQ(hat2->parent()->get_component<bone_component_t>().node_id, nodes::NodeId::from_name("child_bone"));

    // objects -> nodes again gives the same file
    auto active_camera2 = built[0].objects[*loaded->active_camera].get();
    EXPECT_EQ(to_json(create_scene_data(*root, active_camera2)), json);
}

TEST(SceneData, load_sub_scenes)
{
    // top -> a -> b, top -> missing
    const auto id_a = SceneId::random(), id_b = SceneId::random(), id_missing = SceneId::random();
    scene_data_t top, a, b;
    top.scene_paths = {{id_a, "a.json"}, {id_missing, "missing.json"}};
    a.name = "a";
    a.scene_paths = {{id_b, "b.json"}};
    b.name = "b";
    const std::unordered_map<std::string, scene_data_t> files = {{"a.json", a}, {"b.json", b}};

    std::vector<std::pair<SceneId, std::string>> calls;
    auto sub_scenes = load_sub_scenes(top, [&](SceneId id, const std::string &path) -> std::optional<scene_data_t> {
        calls.emplace_back(id, path);
        if(auto it = files.find(path); it != files.end()) { return it->second; }
        return {};
    });

    // every path is asked for, also the missing one
    EXPECT_EQ(calls.size(), 3);
    ASSERT_EQ(sub_scenes.size(), 2);
    EXPECT_EQ(sub_scenes[0].scene_id, id_a);
    EXPECT_EQ(sub_scenes[0].path, "a.json");
    EXPECT_EQ(sub_scenes[0].scene_data.name, "a");
    EXPECT_EQ(sub_scenes[1].scene_id, id_b);
    EXPECT_EQ(sub_scenes[1].scene_data.name, "b");
}

TEST(SceneData, sub_scene_instances)
{
    // sub-scene: one physics body
    const auto sub_id = SceneId::random();
    const auto body_id = BodyId::random();
    const auto object_id = ObjectId::random();
    scene_data_t sub;
    auto &body_node = sub.nodes.emplace_back();
    body_node.name = "body";
    body_node.components.entries.emplace_back(physics_component_t{.body_id = body_id, .mass = 1.f});
    body_node.components.entries.emplace_back(id_component_t{.id = object_id});
    sub.scene_roots = {0};

    // top scene: a plain node, then two instances of the sub-scene
    scene_data_t top;
    top.scene_paths = {{sub_id, "sub.json"}};
    top.nodes.resize(3);
    top.nodes[0].name = "plain";
    top.nodes[1].name = "slot_a";
    top.nodes[1].scene_id = sub_id;
    top.nodes[2].name = "slot_b";
    top.nodes[2].scene_id = sub_id;
    top.scene_roots = {0, 1, 2};

    const std::unordered_map<MeshId, MeshPtr> no_meshes;
    // the scene owns the objects' store, so it must outlive them
    auto build = [&](const Scene &scene) {
        return create_scene_objects(scene, {{SceneId::random(), &top, &no_meshes}, {sub_id, &sub, &no_meshes}});
    };
    auto body_of = [](const Object3DPtr &slot) {
        EXPECT_EQ(slot->children.size(), 1);
        return slot->children.front()->get_component<physics_component_t>().body_id;
    };

    auto scene = Scene::create(), scene2 = Scene::create();
    auto built = build(*scene);
    ASSERT_EQ(built.size(), 2);
    EXPECT_EQ(built[1].root->get_component<subscene_component_t>().scene_id, sub_id);

    const auto &slot_a = built[0].objects[1], &slot_b = built[0].objects[2];
    EXPECT_EQ(slot_a->get_component<subscene_component_t>().scene_id, sub_id);
    EXPECT_TRUE(built[0].objects[0]->children.empty());

    // body-ids come from the seed "root/<node index>", see clone_objects
    EXPECT_EQ(body_of(slot_a), BodyId::from_name("root/1" + body_id.str()));
    EXPECT_EQ(body_of(slot_b), BodyId::from_name("root/2" + body_id.str()));

    // object-ids use the same seed
    auto id_of = [](const Object3DPtr &slot) {
        EXPECT_EQ(slot->children.size(), 1);
        return slot->children.front()->get_component<id_component_t>().id;
    };
    EXPECT_EQ(id_of(slot_a), ObjectId::from_name("root/1" + object_id.str()));
    EXPECT_EQ(id_of(slot_b), ObjectId::from_name("root/2" + object_id.str()));

    // stable across builds
    auto built2 = build(*scene2);
    EXPECT_EQ(body_of(built2[0].objects[1]), body_of(slot_a));
    EXPECT_EQ(id_of(built2[0].objects[1]), id_of(slot_a));

    // a sub-scene instance is written as its scene_id only
    auto data = create_scene_data(*built[0].root);
    ASSERT_EQ(data.nodes.size(), 3);
    EXPECT_EQ(data.nodes[1].scene_id, sub_id);
    EXPECT_TRUE(data.nodes[1].children.empty());
    EXPECT_TRUE(data.nodes[1].components.entries.empty());
}
