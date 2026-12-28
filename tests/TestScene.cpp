#include <gtest/gtest.h>
#include <vierkant/Scene.hpp>

#include <cereal/archives/json.hpp>
#include <serialization/component_list_json.hpp>
#include <serialization/components.hpp>
#include <serialization/optional_nvp_json.hpp>
#include <vierkant/imgui/imgui_util.h>
#include <vierkant/physics_context.hpp>

using namespace vierkant;
//____________________________________________________________________________//

TEST(Scene, lifetime_removes_object)
{
    auto scene = vierkant::Scene::create();
    auto obj = scene->create_object();
    obj->add_component<lifetime_component_t>({.remaining = 1.0});
    scene->add_object(obj);

    scene->update(0.5);
    EXPECT_EQ(obj->parent(), scene->root().get());
    EXPECT_DOUBLE_EQ(obj->get_component<lifetime_component_t>().remaining, 0.5);

    scene->update(0.5);
    EXPECT_EQ(obj->parent(), nullptr);
    EXPECT_TRUE(scene->root()->children.empty());
}

TEST(Scene, lifetime_scaled_by_animation_speed)
{
    auto scene = vierkant::Scene::create();
    auto obj = scene->create_object();
    obj->add_component<lifetime_component_t>({.remaining = 1.0});
    scene->add_object(obj);

    // paused
    scene->animation_speed = 0.0;
    scene->update(10.0);
    EXPECT_EQ(obj->parent(), scene->root().get());

    scene->animation_speed = 2.0;
    scene->update(0.5);
    EXPECT_EQ(obj->parent(), nullptr);
}

TEST(Scene, lifetime_paused_while_disabled)
{
    auto scene = vierkant::Scene::create();

    // a disabled object, and an enabled child below a disabled parent
    auto disabled = scene->create_object();
    disabled->enabled = false;
    disabled->add_component<lifetime_component_t>({.remaining = 1.0});

    auto parent = scene->create_object();
    parent->enabled = false;
    auto child = scene->create_object();
    child->add_component<lifetime_component_t>({.remaining = 1.0});
    parent->add_child(child);

    scene->add_object(disabled);
    scene->add_object(parent);

    scene->update(10.0);
    EXPECT_EQ(disabled->parent(), scene->root().get());
    EXPECT_EQ(child->parent(), parent.get());
    EXPECT_DOUBLE_EQ(disabled->get_component<lifetime_component_t>().remaining, 1.0);
    EXPECT_DOUBLE_EQ(child->get_component<lifetime_component_t>().remaining, 1.0);

    disabled->enabled = true;
    parent->enabled = true;
    scene->update(1.0);
    EXPECT_EQ(disabled->parent(), nullptr);
    EXPECT_EQ(child->parent(), nullptr);
    EXPECT_EQ(parent->parent(), scene->root().get());
}

TEST(Scene, lifetime_removes_subtree)
{
    auto scene = vierkant::Scene::create();

    // parent and child expire in the same frame, the subtree leaves as one
    auto parent = scene->create_object();
    parent->add_component<lifetime_component_t>({.remaining = 1.0});
    auto child = scene->create_object();
    child->add_component<lifetime_component_t>({.remaining = 1.0});
    parent->add_child(child);
    scene->add_object(parent);

    scene->update(1.0);
    EXPECT_EQ(parent->parent(), nullptr);
    EXPECT_EQ(child->parent(), parent.get());
    EXPECT_TRUE(scene->root()->children.empty());
}

namespace
{

//! an emitter with one disabled template-child, added to the scene
Object3DPtr create_emitter(const vierkant::ScenePtr &scene, const emitter_component_t &params)
{
    auto emitter = scene->create_object();
    emitter->name = "emitter";
    emitter->set_transform({.translation = {0.f, 10.f, 0.f}});
    emitter->add_component(params);

    auto tmpl = scene->create_object();
    tmpl->name = "template";
    tmpl->enabled = false;
    tmpl->set_transform({.translation = {1.f, 0.f, 0.f}});
    emitter->add_child(tmpl);

    scene->add_object(emitter);
    return emitter;
}

//! objects next to the emitter, i.e. spawned clones
std::vector<Object3DPtr> spawned(const vierkant::ScenePtr &scene, const Object3DPtr &emitter)
{
    std::vector<Object3DPtr> ret;
    for(const auto &obj: scene->root()->children)
    {
        if(obj != emitter) { ret.push_back(obj); }
    }
    return ret;
}

}// namespace

TEST(Scene, emitter_burst)
{
    auto scene = vierkant::Scene::create();
    auto emitter = create_emitter(scene, {.burst = 5, .extents = glm::vec3(.5f)});

    // nothing without a trigger
    scene->update(1.0);
    EXPECT_TRUE(spawned(scene, emitter).empty());

    emitter->get_component<emitter_component_t>().emit();
    scene->update(0.0);
    auto clones = spawned(scene, emitter);
    ASSERT_EQ(clones.size(), 5);

    // template stays, clones are enabled regular objects around the template's position
    ASSERT_EQ(emitter->children.size(), 1);
    EXPECT_FALSE(emitter->children.front()->enabled);
    for(const auto &clone: clones)
    {
        EXPECT_TRUE(clone->enabled);
        EXPECT_EQ(clone->name, "template");
        const auto pos = clone->global_transform().translation;
        EXPECT_LE(glm::abs(pos.x - 1.f), .5f);
        EXPECT_LE(glm::abs(pos.y - 10.f), .5f);
        EXPECT_LE(glm::abs(pos.z), .5f);
    }

    // one burst per trigger
    scene->update(1.0);
    EXPECT_EQ(spawned(scene, emitter).size(), 5);
}

TEST(Scene, emitter_rate)
{
    auto scene = vierkant::Scene::create();
    auto emitter = create_emitter(scene, {.rate = 10.0});

    // 2.5 spawns per update, fractions carry over
    const uint32_t expected[] = {2, 5, 7, 10};
    for(uint32_t num: expected)
    {
        scene->update(0.25);
        EXPECT_EQ(spawned(scene, emitter).size(), num);
    }

    // paused
    scene->animation_speed = 0.0;
    scene->update(1.0);
    EXPECT_EQ(spawned(scene, emitter).size(), 10);

    // disabled
    scene->animation_speed = 1.0;
    emitter->enabled = false;
    scene->update(1.0);
    EXPECT_EQ(spawned(scene, emitter).size(), 10);
}

TEST(Scene, emitter_seed)
{
    auto spawn_positions = [](uint32_t seed) {
        auto scene = vierkant::Scene::create();
        auto emitter = create_emitter(scene, {.burst = 8, .extents = glm::vec3(1.f), .seed = seed});
        emitter->get_component<emitter_component_t>().emit();
        scene->update(0.0);

        std::vector<glm::vec3> ret;
        for(const auto &clone: spawned(scene, emitter)) { ret.push_back(clone->global_transform().translation); }
        return ret;
    };
    EXPECT_EQ(spawn_positions(1), spawn_positions(1));
    EXPECT_NE(spawn_positions(1), spawn_positions(2));
}

TEST(Scene, emitter_lifetime)
{
    auto scene = vierkant::Scene::create();
    auto emitter = create_emitter(scene, {.burst = 3, .lifetime = glm::vec2(1.f)});
    emitter->get_component<emitter_component_t>().emit();

    scene->update(0.0);
    auto clones = spawned(scene, emitter);
    ASSERT_EQ(clones.size(), 3);
    for(const auto &clone: clones) { EXPECT_DOUBLE_EQ(clone->get_component<lifetime_component_t>().remaining, 1.0); }

    // template does not carry it
    EXPECT_FALSE(emitter->children.front()->has_component<lifetime_component_t>());

    scene->update(1.0);
    EXPECT_TRUE(spawned(scene, emitter).empty());
}

TEST(Scene, emitter_lifetime_range)
{
    auto scene = vierkant::Scene::create();
    auto emitter = create_emitter(scene, {.burst = 20, .lifetime = glm::vec2(1.f, 3.f)});
    emitter->get_component<emitter_component_t>().emit();

    scene->update(0.0);
    auto clones = spawned(scene, emitter);
    ASSERT_EQ(clones.size(), 20);

    std::set<double> lifetimes;
    for(const auto &clone: clones)
    {
        double remaining = clone->get_component<lifetime_component_t>().remaining;
        EXPECT_GE(remaining, 1.0);
        EXPECT_LE(remaining, 3.0);
        lifetimes.insert(remaining);
    }
    // drawn per clone, not one value for all
    EXPECT_GT(lifetimes.size(), 1);
}

TEST(Scene, emitter_multiple_templates)
{
    auto scene = vierkant::Scene::create();
    auto emitter = create_emitter(scene, {.burst = 64});

    auto other = scene->create_object();
    other->name = "other";
    other->enabled = false;
    emitter->add_child(other);

    // an enabled child is not a template
    auto enabled_child = scene->create_object();
    enabled_child->name = "enabled";
    emitter->add_child(enabled_child);

    emitter->get_component<emitter_component_t>().emit();
    scene->update(0.0);

    std::map<std::string, uint32_t> counts;
    for(const auto &clone: spawned(scene, emitter)) { counts[clone->name]++; }
    EXPECT_GT(counts["template"], 0);
    EXPECT_GT(counts["other"], 0);
    EXPECT_EQ(counts["template"] + counts["other"], 64);
}

namespace
{

//! JSON round-trip for a component
template<typename T>
T json_roundtrip(const T &in)
{
    std::stringstream ss;
    {
        cereal::JSONOutputArchive archive(ss);
        archive(cereal::make_nvp("cmp", in));
    }
    T out = {};
    {
        cereal::JSONInputArchive archive(ss);
        archive(cereal::make_nvp("cmp", out));
    }
    return out;
}

}// namespace

TEST(Scene, emitter_lifetime_serialization)
{
    // a lifetime resumes where it left off
    auto scene = vierkant::Scene::create();
    auto obj = scene->create_object();
    obj->add_component<lifetime_component_t>({.remaining = 1.0});
    scene->add_object(obj);
    scene->update(0.75);
    EXPECT_DOUBLE_EQ(json_roundtrip(obj->get_component<lifetime_component_t>()).remaining, 0.25);

    // parameters persist, runtime-state does not
    emitter_component_t emitter = {.rate = 2.5,
                                   .burst = 25,
                                   .extents = {1.f, 2.f, 3.f},
                                   .seed = 42,
                                   .lifetime = glm::vec2(4.f),
                                   .speed = glm::vec2(1.f, 2.f),
                                   .direction = {1.f, 0.f, 0.f},
                                   .cone_angle = .5f,
                                   .angular_speed = glm::vec2(3.f, 4.f)};
    emitter.emit();
    emitter.accumulator = .5;
    emitter.rng = std::mt19937(1);

    auto loaded = json_roundtrip(emitter);
    EXPECT_EQ(loaded.rate, emitter.rate);
    EXPECT_EQ(loaded.burst, emitter.burst);
    EXPECT_EQ(loaded.extents, emitter.extents);
    EXPECT_EQ(loaded.seed, emitter.seed);
    EXPECT_EQ(loaded.lifetime, emitter.lifetime);
    EXPECT_EQ(loaded.speed, emitter.speed);
    EXPECT_EQ(loaded.direction, emitter.direction);
    EXPECT_EQ(loaded.cone_angle, emitter.cone_angle);
    EXPECT_EQ(loaded.angular_speed, emitter.angular_speed);
    EXPECT_EQ(loaded.pending, 0);
    EXPECT_EQ(loaded.accumulator, 0.0);
    EXPECT_FALSE(loaded.rng);

    // lifetime is optional
    emitter.lifetime = {};
    EXPECT_FALSE(json_roundtrip(emitter).lifetime);

    // a file written before the velocity-fields loads with their defaults
    std::stringstream ss;
    {
        cereal::JSONOutputArchive archive(ss);
        archive(cereal::make_nvp("cmp", emitter));
    }
    CEREAL_RAPIDJSON_NAMESPACE::Document doc;
    doc.Parse(ss.str().c_str());
    for(const char *key: {"speed", "direction", "cone_angle", "angular_speed"})
    {
        ASSERT_TRUE(doc["cmp"].RemoveMember(key)) << key;
    }
    CEREAL_RAPIDJSON_NAMESPACE::StringBuffer buffer;
    CEREAL_RAPIDJSON_NAMESPACE::Writer<CEREAL_RAPIDJSON_NAMESPACE::StringBuffer> writer(buffer);
    doc.Accept(writer);

    std::stringstream old_file(buffer.GetString());
    emitter_component_t old_loaded = {};
    old_loaded.direction = {};
    {
        cereal::JSONInputArchive archive(old_file);
        archive(cereal::make_nvp("cmp", old_loaded));
    }
    EXPECT_EQ(old_loaded.rate, emitter.rate);
    EXPECT_FALSE(old_loaded.speed);
    EXPECT_EQ(old_loaded.direction, glm::vec3(0.f, 1.f, 0.f));
    EXPECT_EQ(old_loaded.cone_angle, 0.f);
    EXPECT_FALSE(old_loaded.angular_speed);
}

TEST(Scene, component_list_serialization)
{
    auto write = [](const component_list_t &in) {
        std::stringstream ss;
        {
            cereal::JSONOutputArchive archive(ss);
            archive(cereal::make_nvp("cmp", in));
        }
        return ss.str();
    };
    auto read = [](const std::string &json) {
        std::stringstream ss(json);
        component_list_t out;
        cereal::JSONInputArchive archive(ss);
        archive(cereal::make_nvp("cmp", out));
        return out;
    };

    const auto light_id = LightId::random();
    const auto material_id = MaterialId::random();
    const auto object_id = ObjectId::random();
    component_list_t list;
    list.entries = {animation_component_t{.index = 2},
                    physics_component_t{.mass = 3.f},
                    constraint_component_t{.body_constraints = {{}}},
                    camera_component_t{.projection = camera_component_t::ORTHO},
                    lightsource_component_t{.light_id = light_id},
                    decal_component_t{.material = material_id,
                                      .channels = static_cast<uint32_t>(TextureType::Color),
                                      .lower_fade = .5f,
                                      .sort_order = -2},
                    emitter_component_t{.rate = 4.0},
                    lifetime_component_t{.remaining = 2.5},
                    id_component_t{.id = object_id},
                    look_at_component_t{.target = object_id, .point = {1.f, 2.f, 3.f}, .auto_focus = true},
                    path_component_t{.curve = {.points = {{.position = {1.f, 0.f, 0.f}},
                                                          {.position = {2.f, 0.f, 0.f},
                                                           .in_handle = {0.f, 1.f, 0.f},
                                                           .auto_handles = false}},
                                               .closed = true}},
                    follow_path_component_t{.path = object_id, .duration = 3.f, .ease_in = .5f, .loop = true}};

    // one object, keyed by component-id
    const std::string json = write(list);
    CEREAL_RAPIDJSON_NAMESPACE::Document doc;
    doc.Parse(json.c_str());
    ASSERT_TRUE(doc["cmp"].IsObject());
    std::vector<std::string> keys;
    for(const auto &m: doc["cmp"].GetObject()) { keys.emplace_back(m.name.GetString()); }
    EXPECT_EQ(keys, (std::vector<std::string>{"animation", "physics", "constraint", "camera", "lightsource", "decal",
                                              "emitter", "lifetime", "id", "look_at", "path", "follow_path"}));

    // the id is written as a plain string
    ASSERT_TRUE(doc["cmp"]["id"].IsString());
    EXPECT_EQ(doc["cmp"]["id"].GetString(), object_id.str());

    auto expect_loaded = [&](const component_list_t &loaded) {
        ASSERT_EQ(loaded.entries.size(), list.entries.size());
        for(size_t i = 0; i < list.entries.size(); ++i)
        {
            EXPECT_EQ(loaded.entries[i].index(), list.entries[i].index());
        }
        EXPECT_EQ(std::get<animation_component_t>(loaded.entries[0]).index, 2);
        EXPECT_EQ(std::get<physics_component_t>(loaded.entries[1]).mass, 3.f);
        EXPECT_EQ(std::get<constraint_component_t>(loaded.entries[2]).body_constraints.size(), 1);
        EXPECT_EQ(std::get<camera_component_t>(loaded.entries[3]).projection, camera_component_t::ORTHO);
        EXPECT_EQ(std::get<lightsource_component_t>(loaded.entries[4]).light_id, light_id);
        const auto &decal_cmp = std::get<decal_component_t>(loaded.entries[5]);
        EXPECT_EQ(decal_cmp.material, material_id);
        EXPECT_EQ(decal_cmp.channels, static_cast<uint32_t>(TextureType::Color));
        EXPECT_EQ(decal_cmp.albedo_mix, 1.f);
        EXPECT_EQ(decal_cmp.upper_fade, .3f);
        EXPECT_EQ(decal_cmp.lower_fade, .5f);
        EXPECT_EQ(decal_cmp.sort_order, -2);
        EXPECT_EQ(std::get<emitter_component_t>(loaded.entries[6]).rate, 4.0);
        EXPECT_EQ(std::get<lifetime_component_t>(loaded.entries[7]).remaining, 2.5);
        EXPECT_EQ(std::get<id_component_t>(loaded.entries[8]).id, object_id);
        const auto &look_at_cmp = std::get<look_at_component_t>(loaded.entries[9]);
        EXPECT_EQ(look_at_cmp.target, object_id);
        EXPECT_EQ(look_at_cmp.point, glm::vec3(1.f, 2.f, 3.f));
        EXPECT_EQ(look_at_cmp.up, glm::vec3(0.f, 1.f, 0.f));
        EXPECT_TRUE(look_at_cmp.auto_focus);
        EXPECT_EQ(std::get<path_component_t>(loaded.entries[10]).curve,
                  std::get<path_component_t>(list.entries[10]).curve);
        const auto &follow_cmp = std::get<follow_path_component_t>(loaded.entries[11]);
        EXPECT_EQ(follow_cmp.path, object_id);
        EXPECT_EQ(follow_cmp.duration, 3.f);
        EXPECT_EQ(follow_cmp.ease_in, .5f);
        EXPECT_EQ(follow_cmp.ease_out, 0.f);
        EXPECT_TRUE(follow_cmp.playing);
        EXPECT_TRUE(follow_cmp.loop);
        EXPECT_FALSE(follow_cmp.orient);
        EXPECT_EQ(write(loaded), json);
    };
    expect_loaded(read(json));

    // unknown ids are skipped, the entries after them still load
    auto &alloc = doc.GetAllocator();
    CEREAL_RAPIDJSON_NAMESPACE::Value with_unknown(CEREAL_RAPIDJSON_NAMESPACE::kObjectType);
    for(auto &m: doc["cmp"].GetObject())
    {
        with_unknown.AddMember(CEREAL_RAPIDJSON_NAMESPACE::Value(m.name, alloc),
                               CEREAL_RAPIDJSON_NAMESPACE::Value(m.value, alloc), alloc);
        // each followed by a known entry, so a wrong skip loses a component
        if(m.name == "animation")
        {
            CEREAL_RAPIDJSON_NAMESPACE::Value obj(CEREAL_RAPIDJSON_NAMESPACE::kObjectType);
            obj.AddMember("x", 1, alloc);
            with_unknown.AddMember("app_object", obj, alloc);
        }
        else if(m.name == "camera")
        {
            CEREAL_RAPIDJSON_NAMESPACE::Value arr(CEREAL_RAPIDJSON_NAMESPACE::kArrayType);
            arr.PushBack(1, alloc).PushBack(2, alloc);
            with_unknown.AddMember("app_array", arr, alloc);
        }
    }
    doc["cmp"] = with_unknown;
    CEREAL_RAPIDJSON_NAMESPACE::StringBuffer buffer;
    CEREAL_RAPIDJSON_NAMESPACE::Writer<CEREAL_RAPIDJSON_NAMESPACE::StringBuffer> writer(buffer);
    doc.Accept(writer);
    ASSERT_NE(std::string(buffer.GetString()).find("app_array"), std::string::npos);
    expect_loaded(read(buffer.GetString()));
}

TEST(Scene, object_by_persistent_id)
{
    auto scene = vierkant::Scene::create();
    auto a = scene->create_object(), b = scene->create_object();
    const auto id_b = b->add_component<id_component_t>().id;
    scene->add_object(a);
    a->add_child(b);

    EXPECT_FALSE(id_b.is_nil());
    EXPECT_EQ(scene->object_by_id(id_b), b.get());
    EXPECT_EQ(scene->object_by_id(ObjectId::random()), nullptr);

    // gone with its object
    b->remove_component<id_component_t>();
    EXPECT_EQ(scene->object_by_id(id_b), nullptr);
}

namespace
{
//! world-space direction of -z
glm::vec3 forward(const Object3D &obj) { return obj.global_transform().rotation * glm::vec3(0.f, 0.f, -1.f); }

void expect_near(const glm::vec3 &lhs, const glm::vec3 &rhs, float tolerance = 1.e-5f)
{ EXPECT_LT(glm::length(lhs - rhs), tolerance); }
}// namespace

TEST(Scene, look_at_target)
{
    auto scene = vierkant::Scene::create();
    auto target = scene->create_object();
    target->set_transform({.translation = {0.f, 0.f, -5.f}});
    const auto target_id = target->add_component<id_component_t>().id;

    auto camera = scene->create_camera();
    camera->set_transform({.translation = {0.f, 0.f, 0.f}});
    camera->add_component<look_at_component_t>({.target = target_id, .auto_focus = true});
    scene->add_object(target);
    scene->add_object(camera);

    // the target moves, the camera follows in the same update
    target->set_transform({.translation = {3.f, 0.f, 4.f}});
    scene->update(0.0);
    expect_near(forward(*camera), glm::vec3(.6f, 0.f, .8f));
    EXPECT_NEAR(camera->get_component<camera_component_t>().physical.focal_distance, 5.f, 1.e-5f);

    // 'point' is in the target's space
    target->set_transform({.translation = {0.f, 0.f, -2.f},
                           .rotation = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.f, 1.f, 0.f)),
                           .scale = glm::vec3(2.f)});
    camera->get_component<look_at_component_t>().point = {0.f, 0.f, -1.f};
    scene->update(0.0);
    expect_near(forward(*camera), glm::normalize(glm::vec3(-2.f, 0.f, -2.f)));
    EXPECT_NEAR(camera->get_component<camera_component_t>().physical.focal_distance, std::sqrt(8.f), 1.e-5f);

    // auto-focus off: the focal distance stays
    camera->get_component<look_at_component_t>().auto_focus = false;
    target->set_transform({.translation = {0.f, 0.f, -10.f}});
    camera->get_component<look_at_component_t>().point = {};
    scene->update(0.0);
    expect_near(forward(*camera), glm::vec3(0.f, 0.f, -1.f));
    EXPECT_NEAR(camera->get_component<camera_component_t>().physical.focal_distance, std::sqrt(8.f), 1.e-5f);
}

TEST(Scene, look_at_parent_space)
{
    auto scene = vierkant::Scene::create();
    auto parent = scene->create_object();
    parent->set_transform({.translation = {1.f, 0.f, 0.f},
                           .rotation = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.f, 1.f, 0.f)),
                           .scale = glm::vec3(2.f)});
    auto obj = scene->create_object();
    obj->set_transform({.translation = {0.f, 1.f, 0.f}});
    obj->add_component<look_at_component_t>({.point = {5.f, 2.f, 0.f}});
    parent->add_child(obj);
    scene->add_object(parent);

    // relative rotation, the parent's is compensated. translation is untouched
    scene->update(0.0);
    expect_near(forward(*obj), glm::vec3(1.f, 0.f, 0.f));
    expect_near(obj->transform()->translation, glm::vec3(0.f, 1.f, 0.f));

    // world-space rotation
    obj->set_transform_space(transform_component_t::ABSOLUTE_ROTATION);
    obj->get_component<look_at_component_t>().point = {1.f, 2.f, -4.f};
    scene->update(0.0);
    expect_near(forward(*obj), glm::vec3(0.f, 0.f, -1.f));
}

TEST(Scene, look_at_keeps_rotation)
{
    auto scene = vierkant::Scene::create();
    auto target = scene->create_object();
    const auto target_id = target->add_component<id_component_t>().id;
    auto obj = scene->create_object();
    const auto rotation = glm::angleAxis(1.f, glm::vec3(0.f, 1.f, 0.f));
    obj->set_transform({.rotation = rotation});
    obj->add_component<look_at_component_t>({.target = target_id});
    scene->add_object(obj);
    scene->add_object(target);

    auto expect_kept = [&] {
        scene->update(0.0);
        EXPECT_EQ(obj->transform()->rotation, rotation);
    };

    // straight above, parallel to 'up'
    target->set_transform({.translation = {0.f, 3.f, 0.f}});
    expect_kept();

    // same position
    target->set_transform({});
    expect_kept();

    // the target is gone, from a spot that would turn the object
    target->set_transform({.translation = {2.f, 0.f, 0.f}});
    scene->remove_object(target);
    target.reset();
    expect_kept();

    // an id that was never assigned
    obj->get_component<look_at_component_t>().target = ObjectId::random();
    expect_kept();
}

namespace
{
//! a straight path of length 10 along +x, in its object's space
Object3DPtr create_path(const ScenePtr &scene, const transform_t &transform = {})
{
    auto path = scene->create_object();
    path->set_transform(transform);
    path->add_component<path_component_t>(
            {.curve = {.points = {{.position = {0.f, 0.f, 0.f}}, {.position = {10.f, 0.f, 0.f}}}}});
    path->add_component<id_component_t>();
    scene->add_object(path);
    return path;
}

Object3DPtr create_follower(const ScenePtr &scene, const Object3DPtr &path, follow_path_component_t cmp = {})
{
    auto obj = scene->create_object();
    obj->set_transform({});
    cmp.path = path->get_component<id_component_t>().id;
    obj->add_component(cmp);
    scene->add_object(obj);
    return obj;
}
}// namespace

TEST(Scene, follow_path_moves)
{
    auto scene = vierkant::Scene::create();
    auto path = create_path(scene, {.translation = {0.f, 5.f, 0.f}});
    auto follower = create_follower(scene, path);

    // a child of a moved, turned and scaled parent ends up at the same place
    auto parent = scene->create_object();
    parent->set_transform({.translation = {1.f, 2.f, 3.f},
                           .rotation = glm::angleAxis(1.f, glm::vec3(0.f, 1.f, 0.f)),
                           .scale = glm::vec3(2.f)});
    auto child = create_follower(scene, path);
    scene->remove_object(child);
    parent->add_child(child);
    scene->add_object(parent);

    scene->update(1.0);
    expect_near(follower->global_transform().translation, {1.f, 5.f, 0.f});
    expect_near(child->global_transform().translation, {1.f, 5.f, 0.f});

    scene->update(4.0);
    expect_near(follower->global_transform().translation, {5.f, 5.f, 0.f});

    // paused by the scene, or by the component
    scene->animation_speed = 0.0;
    scene->update(1.0);
    expect_near(follower->global_transform().translation, {5.f, 5.f, 0.f});
    scene->animation_speed = 1.0;
    follower->get_component<follow_path_component_t>().playing = false;
    scene->update(1.0);
    expect_near(follower->global_transform().translation, {5.f, 5.f, 0.f});

    // stops at the end
    follower->get_component<follow_path_component_t>().playing = true;
    scene->update(10.0);
    expect_near(follower->global_transform().translation, {10.f, 5.f, 0.f});
    EXPECT_FALSE(follower->get_component<follow_path_component_t>().playing);
    EXPECT_EQ(follower->get_component<follow_path_component_t>().current_time, 10.f);
}

TEST(Scene, follow_path_loop)
{
    auto scene = vierkant::Scene::create();
    auto path = create_path(scene);
    auto follower = create_follower(scene, path, {.loop = true});

    scene->update(12.0);
    expect_near(follower->global_transform().translation, {2.f, 0.f, 0.f});
    EXPECT_TRUE(follower->get_component<follow_path_component_t>().playing);

    // backwards, across the start
    scene->animation_speed = -1.0;
    scene->update(3.0);
    expect_near(follower->global_transform().translation, {9.f, 0.f, 0.f}, 1.e-4f);

    // backwards without loop: stops at the start
    follower->get_component<follow_path_component_t>().loop = false;
    scene->update(10.0);
    expect_near(follower->global_transform().translation, {0.f, 0.f, 0.f});
    EXPECT_FALSE(follower->get_component<follow_path_component_t>().playing);
}

TEST(Scene, follow_path_ease)
{
    // peak speed is 1 / (10 - 2) of the path per second
    follow_path_component_t cmp = {.duration = 10.f, .ease_in = 2.f, .ease_out = 2.f};
    auto progress = [&cmp](float t) {
        cmp.current_time = t;
        return follow_path_progress(cmp);
    };
    EXPECT_FLOAT_EQ(progress(0.f), 0.f);
    EXPECT_FLOAT_EQ(progress(1.f), .03125f);
    EXPECT_FLOAT_EQ(progress(2.f), .125f);
    EXPECT_FLOAT_EQ(progress(5.f), .5f);
    EXPECT_FLOAT_EQ(progress(9.f), 1.f - .03125f);
    EXPECT_FLOAT_EQ(progress(10.f), 1.f);

    // eases longer than the duration share it. monotonic, and the speed is continuous
    cmp = {.duration = 10.f, .ease_in = 10.f, .ease_out = 30.f};
    constexpr float dt = .01f;
    float last = 0.f, last_step = 0.f;
    for(float t = dt; t <= 10.f; t += dt)
    {
        const float p = progress(t), step = p - last;
        EXPECT_GE(step, 0.f);
        EXPECT_LT(std::abs(step - last_step), 1.e-4f);
        last = p;
        last_step = step;
    }
    EXPECT_NEAR(last, 1.f, 1.e-4f);

    // no duration: at the end
    cmp = {.duration = 0.f};
    EXPECT_EQ(progress(0.f), 1.f);
}

TEST(Scene, follow_path_orient_and_look_at)
{
    // turned, so the path runs along +z. without 'orient', -z would point forward
    auto scene = vierkant::Scene::create();
    auto path = create_path(scene, {.rotation = glm::angleAxis(-glm::half_pi<float>(), glm::vec3(0.f, 1.f, 0.f))});
    auto follower = create_follower(scene, path, {.orient = true});

    scene->update(5.0);
    expect_near(follower->global_transform().translation, {0.f, 0.f, 5.f});
    expect_near(forward(*follower), {0.f, 0.f, 1.f});

    // look-at runs after the move, in the same update
    follower->add_component<look_at_component_t>({.point = {3.f, 0.f, 8.f}});
    scene->update(1.0);
    expect_near(follower->global_transform().translation, {0.f, 0.f, 6.f});
    expect_near(forward(*follower), glm::normalize(glm::vec3(3.f, 0.f, 2.f)));
}

TEST(Scene, follow_path_edit_and_missing_path)
{
    auto scene = vierkant::Scene::create();
    auto path = create_path(scene);
    auto follower = create_follower(scene, path);

    scene->update(5.0);
    expect_near(follower->global_transform().translation, {5.f, 0.f, 0.f});

    // a changed curve is baked again
    path->get_component<path_component_t>().curve.points[1].position = {20.f, 0.f, 0.f};
    scene->update(0.0);
    expect_near(follower->global_transform().translation, {10.f, 0.f, 0.f});

    // the path is gone: the follower stays where it is
    scene->remove_object(path);
    path.reset();
    scene->update(1.0);
    expect_near(follower->global_transform().translation, {10.f, 0.f, 0.f});
}

TEST(Scene, component_hooks)
{
    auto scene = vierkant::Scene::create();
    auto obj = scene->create_object();

    // default: has_component / add_component
    EXPECT_FALSE(component_exists<lifetime_component_t>(*obj));
    component_add<lifetime_component_t>(*obj);
    EXPECT_TRUE(component_exists<lifetime_component_t>(*obj));

    // physics: added with mode UPDATE, a pending removal counts as gone
    EXPECT_FALSE(component_exists<physics_component_t>(*obj));
    component_add<physics_component_t>(*obj);
    EXPECT_EQ(obj->get_component<physics_component_t>().mode, physics_component_t::UPDATE);
    EXPECT_TRUE(component_exists<physics_component_t>(*obj));
    obj->get_component<physics_component_t>().mode = physics_component_t::REMOVE;
    EXPECT_TRUE(obj->has_component<physics_component_t>());
    EXPECT_FALSE(component_exists<physics_component_t>(*obj));

    // lightsource: marks the light dirty
    component_add<lightsource_component_t>(*obj);
    EXPECT_TRUE(obj->has_component<lightsource_component_t>());
    ASSERT_TRUE(obj->has_component<flag_component_t>());
    EXPECT_TRUE(obj->get_component<flag_component_t>().flags & flag_component_t::DIRTY_LIGHT);

    EXPECT_FALSE(component_addable<animation_component_t>);
    EXPECT_FALSE(component_addable<constraint_component_t>);
    EXPECT_FALSE(component_addable<camera_component_t>);
    EXPECT_TRUE(component_addable<physics_component_t>);
    EXPECT_TRUE(component_addable<lightsource_component_t>);
    EXPECT_TRUE(component_addable<emitter_component_t>);
    EXPECT_TRUE(component_addable<lifetime_component_t>);
}

namespace
{

//! emitter with one physics-template, its children[0]
Object3DPtr create_physics_emitter(const vierkant::ScenePtr &scene, const emitter_component_t &params)
{
    auto emitter = create_emitter(scene, params);
    emitter->children.front()->add_component<physics_component_t>({.mass = 1.f});
    emitter->get_component<emitter_component_t>().emit();
    return emitter;
}

//! angle between two non-zero vectors
float angle(const glm::vec3 &a, const glm::vec3 &b)
{ return std::acos(glm::clamp(glm::dot(glm::normalize(a), glm::normalize(b)), -1.f, 1.f)); }

}// namespace

TEST(Scene, emitter_velocity_cone)
{
    constexpr float cone_angle = .3f;
    auto scene = vierkant::Scene::create();
    auto emitter = create_physics_emitter(
            scene, {.burst = 50, .speed = glm::vec2(2.f, 4.f), .direction = {2.f, 0.f, 0.f}, .cone_angle = cone_angle});

    // the emitter's rotation aims the cone: local +x is world +y
    emitter->set_transform({.translation = {0.f, 10.f, 0.f},
                            .rotation = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.f, 0.f, 1.f))});

    // the template's own velocity is kept, a child-body gets the same velocity
    const glm::vec3 template_velocity = {0.f, 0.f, 5.f};
    auto tmpl = emitter->children.front();
    tmpl->get_component<physics_component_t>().linear_velocity = template_velocity;
    auto tmpl_child = scene->create_object();
    tmpl_child->add_component<physics_component_t>({.mass = 1.f, .linear_velocity = template_velocity});
    tmpl->add_child(tmpl_child);

    scene->update(0.0);
    auto clones = spawned(scene, emitter);
    ASSERT_EQ(clones.size(), 50);

    float max_angle = 0.f;
    for(const auto &clone: clones)
    {
        const auto &phys_cmp = clone->get_component<physics_component_t>();
        const glm::vec3 v = phys_cmp.linear_velocity - template_velocity;
        EXPECT_GE(glm::length(v), 2.f - 1.e-5f);
        EXPECT_LE(glm::length(v), 4.f + 1.e-5f);
        EXPECT_LE(angle(v, {0.f, 1.f, 0.f}), cone_angle + 1.e-4f);
        max_angle = std::max(max_angle, angle(v, {0.f, 1.f, 0.f}));
        EXPECT_EQ(phys_cmp.angular_velocity, glm::vec3(0.f));
        EXPECT_EQ(clone->children.front()->get_component<physics_component_t>().linear_velocity,
                  phys_cmp.linear_velocity);
    }
    // spread over the cone, not only the axis
    EXPECT_GT(max_angle, .5f * cone_angle);
    EXPECT_EQ(tmpl->get_component<physics_component_t>().linear_velocity, template_velocity);
}

TEST(Scene, emitter_velocity_cone_uniform)
{
    // uniform on the cap: for a hemisphere the mean cosine to the axis is 1/2. uniform angles give 2/pi
    auto scene = vierkant::Scene::create();
    auto emitter =
            create_physics_emitter(scene, {.burst = 500, .speed = glm::vec2(1.f), .cone_angle = glm::half_pi<float>()});
    scene->update(0.0);

    float sum_cos = 0.f;
    for(const auto &clone: spawned(scene, emitter))
    {
        sum_cos += glm::normalize(clone->get_component<physics_component_t>().linear_velocity).y;
    }
    EXPECT_NEAR(sum_cos / 500.f, .5f, .05f);
}

TEST(Scene, emitter_velocity_jet)
{
    auto scene = vierkant::Scene::create();
    auto emitter = create_physics_emitter(scene, {.burst = 5, .speed = glm::vec2(3.f), .direction = {0.f, 0.f, -1.f}});
    scene->update(0.0);

    for(const auto &clone: spawned(scene, emitter))
    {
        const glm::vec3 v = clone->get_component<physics_component_t>().linear_velocity;
        EXPECT_NEAR(glm::distance(v, glm::vec3(0.f, 0.f, -3.f)), 0.f, 1.e-5f);
    }
}

TEST(Scene, emitter_angular_speed)
{
    auto scene = vierkant::Scene::create();
    auto emitter = create_physics_emitter(scene, {.burst = 50, .angular_speed = glm::vec2(1.f, 2.f)});
    scene->update(0.0);

    auto clones = spawned(scene, emitter);
    ASSERT_EQ(clones.size(), 50);
    const glm::vec3 first_axis = clones.front()->get_component<physics_component_t>().angular_velocity;
    float max_angle = 0.f;
    for(const auto &clone: clones)
    {
        const auto &phys_cmp = clone->get_component<physics_component_t>();
        EXPECT_GE(glm::length(phys_cmp.angular_velocity), 1.f - 1.e-5f);
        EXPECT_LE(glm::length(phys_cmp.angular_velocity), 2.f + 1.e-5f);
        EXPECT_EQ(phys_cmp.linear_velocity, glm::vec3(0.f));
        max_angle = std::max(max_angle, angle(phys_cmp.angular_velocity, first_axis));
    }
    // random axes, not one for all
    EXPECT_GT(max_angle, glm::half_pi<float>());
}

TEST(Scene, object_ref_candidates)
{
    auto scene = vierkant::Scene::create();
    auto plain = scene->create_object(), editor = scene->create_object(), editor_child = scene->create_object();
    auto instance = scene->create_object(), inner = scene->create_object(), inner_with_id = scene->create_object();
    auto bone = scene->create_object(), below_bone = scene->create_object();

    editor->layers = LAYER_EDITOR;
    instance->add_component<subscene_component_t>().scene_id = SceneId::random();
    inner_with_id->add_component<id_component_t>();
    bone->add_component<bone_component_t>();

    for(const auto &obj: {plain, editor, instance, bone}) { scene->add_object(obj); }
    editor->add_child(editor_child);
    instance->add_child(inner);
    instance->add_child(inner_with_id);
    bone->add_child(below_bone);

    // not saved without an id: the instance and its content, the bone. editor-layer: never.
    const std::vector<Object3D *> expected = {plain.get(), inner_with_id.get(), below_bone.get()};
    EXPECT_EQ(gui::object_ref_candidates(*scene->root()), expected);

    // filter
    const auto filtered =
            gui::object_ref_candidates(*scene->root(), [&](const Object3D &obj) { return &obj != plain.get(); });
    EXPECT_EQ(filtered, std::vector<Object3D *>({inner_with_id.get(), below_bone.get()}));
}

TEST(Camera, perspective_matches_lens)
{
    auto scene = vierkant::Scene::create();
    auto camera = scene->create_object();
    auto &params = camera->add_component<camera_component_t>().physical;

    for(const float aspect: {16.f / 9.f, 1.f, .5f})
    {
        params.focal_length = .018f;
        params.aspect = aspect;

        // half-extents at unit distance, defined by the sensor
        const float x = .5f * params.sensor_width / params.focal_length, y = x / aspect;
        const auto projection = camera::projection_matrix(camera.get());
        EXPECT_NEAR(1.f / projection[0][0], x, 1.e-4f);
        EXPECT_NEAR(-1.f / projection[1][1], y, 1.e-4f);

        // the frustum for culling has the same borders
        const auto frustum = camera::frustum(camera.get());
        auto inside = [&frustum](float px, float py) {
            return std::all_of(std::begin(frustum.planes), std::end(frustum.planes),
                               [&](const auto &plane) { return plane.distance(10.f * glm::vec3(px, py, -1.f)) > 0.f; });
        };
        for(const float side: {-1.f, 1.f})
        {
            EXPECT_TRUE(inside(side * .99f * x, 0.f));
            EXPECT_FALSE(inside(side * 1.01f * x, 0.f));
            EXPECT_TRUE(inside(0.f, side * .99f * y));
            EXPECT_FALSE(inside(0.f, side * 1.01f * y));
        }
    }
}

TEST(EditorUI, project_to_screen)
{
    constexpr glm::vec2 screen = {800.f, 600.f};
    auto scene = vierkant::Scene::create();
    auto camera = scene->create_object();
    camera->set_transform({});
    auto &cam_cmp = camera->add_component<camera_component_t>();

    // straight ahead: the center
    auto center = gui::project_to_screen({0.f, 0.f, -5.f}, *camera, screen);
    ASSERT_TRUE(center);
    EXPECT_NEAR(center->x, 400.f, 1.e-3f);
    EXPECT_NEAR(center->y, 300.f, 1.e-3f);

    // on the upper edge of the view, screen-y points down
    const float top = 5.f * std::tan(.5f * cam_cmp.physical.fovy());
    auto upper_edge = gui::project_to_screen({0.f, top, -5.f}, *camera, screen);
    ASSERT_TRUE(upper_edge);
    EXPECT_NEAR(upper_edge->x, 400.f, 1.e-3f);
    EXPECT_NEAR(upper_edge->y, 0.f, 1.e-2f);

    // on the right edge, with the aspect of the screen
    auto right_edge = gui::project_to_screen({top * screen.x / screen.y, 0.f, -5.f}, *camera, screen);
    ASSERT_TRUE(right_edge);
    EXPECT_NEAR(right_edge->x, 800.f, 1.e-2f);

    // the camera moves and turns: a point straight ahead stays in the center
    camera->set_transform({.translation = {1.f, 2.f, 3.f}, .rotation = glm::quat(glm::vec3(0.f, 1.f, 0.f))});
    const glm::vec3 ahead = camera->global_transform() * glm::vec3(0.f, 0.f, -5.f);
    center = gui::project_to_screen(ahead, *camera, screen);
    ASSERT_TRUE(center);
    EXPECT_NEAR(center->x, 400.f, 1.e-2f);
    EXPECT_NEAR(center->y, 300.f, 1.e-2f);

    // behind the camera
    EXPECT_FALSE(gui::project_to_screen(camera->global_transform() * glm::vec3(0.f, 0.f, 5.f), *camera, screen));

    // ortho: the edges of the box
    cam_cmp.projection = camera_component_t::ORTHO;
    cam_cmp.ortho = {.left = -4.f, .right = 4.f, .bottom = -3.f, .top = 3.f, .near_ = 0.f, .far_ = 100.f};
    auto corner = gui::project_to_screen(camera->global_transform() * glm::vec3(4.f, 3.f, -5.f), *camera, screen);
    ASSERT_TRUE(corner);
    EXPECT_NEAR(corner->x, 800.f, 1.e-2f);
    EXPECT_NEAR(corner->y, 0.f, 1.e-2f);
}

TEST(EditorUI, curve_part_position)
{
    // the path-object: moved, turned and scaled
    const transform_t transform = {.translation = {1.f, 2.f, 3.f},
                                   .rotation = glm::quat(glm::vec3(0.f, .7f, 0.f)),
                                   .scale = glm::vec3(2.f)};
    curve_t curve = {.points = {{.position = {0.f, 0.f, 0.f}}, {.position = {1.f, 0.f, -2.f}},
                                {.position = {3.f, 0.f, -2.f}}}};

    // a point moves to the world-space position
    const glm::vec3 target = {-4.f, 1.f, 7.f};
    gui::set_curve_part_position(curve, transform, 0, gui::CurvePart::Point, target);
    expect_near(gui::curve_part_position(curve, transform, 0, gui::CurvePart::Point), target, 1.e-4f);
    EXPECT_TRUE(curve.points[0].auto_handles);

    // a handle: the point becomes free, the other handle turns and keeps its length
    const float in_length = glm::length(curve_handles(curve)[1].first);
    const glm::vec3 position = curve.points[1].position;
    const glm::vec3 handle_target = transform * (position + glm::vec3(0.f, 1.f, 0.f));
    gui::set_curve_part_position(curve, transform, 1, gui::CurvePart::OutHandle, handle_target);

    EXPECT_FALSE(curve.points[1].auto_handles);
    expect_near(curve.points[1].position, position);
    expect_near(gui::curve_part_position(curve, transform, 1, gui::CurvePart::OutHandle), handle_target, 1.e-4f);
    expect_near(curve.points[1].in_handle, glm::vec3(0.f, -in_length, 0.f), 1.e-4f);

    // a handle of length zero leaves the other one alone
    const glm::vec3 in_handle = curve.points[1].in_handle;
    gui::set_curve_part_position(curve, transform, 1, gui::CurvePart::OutHandle, transform * position);
    expect_near(curve.points[1].out_handle, glm::vec3(0.f), 1.e-4f);
    expect_near(curve.points[1].in_handle, in_handle);
}

TEST(EditorUI, curve_markers)
{
    constexpr glm::vec2 screen = {800.f, 600.f};
    auto scene = vierkant::Scene::create();
    auto camera = scene->create_object();
    camera->set_transform({});
    camera->add_component<camera_component_t>();

    curve_t curve = {.points = {{.position = {-1.f, 0.f, -5.f}}, {.position = {0.f, .5f, -5.f}},
                                {.position = {1.f, 0.f, -5.f}}}};

    // open: no in-handle at the start, no out-handle at the end
    using enum gui::CurvePart;
    auto markers = gui::curve_markers(curve, {}, *camera, screen);
    std::vector<std::pair<size_t, gui::CurvePart>> parts;
    for(const auto &m: markers) { parts.emplace_back(m.index, m.part); }
    const std::vector<std::pair<size_t, gui::CurvePart>> expected = {
            {0, Point}, {0, OutHandle}, {1, Point}, {1, InHandle}, {1, OutHandle}, {2, Point}, {2, InHandle}};
    EXPECT_EQ(parts, expected);
    EXPECT_EQ(markers[2].position, *gui::project_to_screen({0.f, .5f, -5.f}, *camera, screen));

    // closed: all handles
    curve.closed = true;
    EXPECT_EQ(gui::curve_markers(curve, {}, *camera, screen).size(), 9);

    // a point behind the camera hides its handles too, also one in front of the camera
    curve.points[0] = {.position = {0.f, 0.f, 5.f}, .out_handle = {0.f, 0.f, -20.f}, .auto_handles = false};
    ASSERT_TRUE(gui::project_to_screen(curve.points[0].position + curve.points[0].out_handle, *camera, screen));
    for(const auto &m: gui::curve_markers(curve, {}, *camera, screen)) { EXPECT_NE(m.index, 0); }

    // picking: the closest marker within the radius
    const std::vector<gui::curve_marker_t> some = {{0, Point, {100.f, 100.f}}, {1, InHandle, {110.f, 100.f}}};
    EXPECT_EQ(gui::pick_curve_marker(some, {107.f, 100.f}, 8.f)->index, 1);
    EXPECT_EQ(gui::pick_curve_marker(some, {102.f, 100.f}, 8.f)->index, 0);
    EXPECT_FALSE(gui::pick_curve_marker(some, {100.f, 120.f}, 8.f));
}
