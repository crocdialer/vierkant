#include <gtest/gtest.h>
#include <vierkant/Object3D.hpp>
#include <vierkant/Scene.hpp>
#include <vierkant/physics_context.hpp>

#include <curve_path.hpp>

#include <cereal/archives/json.hpp>
#include <cereal/types/unordered_set.hpp>
#include <serialization/collision_cereal.hpp>
#include <serialization/components.hpp>
#include <serialization/optional_nvp_json.hpp>

using namespace vierkant;
//____________________________________________________________________________//

CollisionShapeId create_collision_shape(PhysicsContext &context, const vierkant::GeometryPtr &geom, bool convex = true)
{
    Mesh::entry_create_info_t entry_create_info = {};
    entry_create_info.geometry = geom;
    vierkant::mesh_buffer_params_t buffer_params = {};
    // buffer_params.pack_vertices = true;

    CollisionShapeId shape_id = CollisionShapeId::nil();
    collision::mesh_t mesh_cpm = {};
    mesh_cpm.mesh_id = {};
    vierkant::mesh_asset_t mesh_asset = {};
    mesh_asset.bundle = vierkant::create_mesh_buffers({entry_create_info}, buffer_params);
    context.mesh_provider = [&mesh_asset](const vierkant::MeshId &mesh_id) { return &mesh_asset; };
    shape_id = convex ? context.create_convex_collision_shape(mesh_cpm) : context.create_collision_shape(mesh_cpm);
    EXPECT_TRUE(shape_id);
    return shape_id;
}

//! static box, its top-surface at y == 0
void create_ground(const std::shared_ptr<vierkant::ObjectStore> &object_store,
                   const std::shared_ptr<vierkant::PhysicsScene> &scene, const glm::vec3 &half_extents)
{
    auto ground = object_store->create_object();
    ground->set_transform({.translation = {0.f, -half_extents.y, 0.f}});
    vierkant::physics_component_t cmp = {};
    cmp.shape = collision::box_t{.half_extents = half_extents};
    cmp.mass = 0.f;
    ground->add_component(cmp);
    scene->add_object(ground);
}

//! static ramp, tilted around x so that -z is uphill. its top-surface passes through the origin
void create_ramp(const std::shared_ptr<vierkant::ObjectStore> &object_store,
                 const std::shared_ptr<vierkant::PhysicsScene> &scene, float angle_deg)
{
    auto ramp = object_store->create_object();
    glm::quat rotation = glm::angleAxis(glm::radians(angle_deg), glm::vec3(1.f, 0.f, 0.f));
    ramp->set_transform({.translation = rotation * glm::vec3(0.f, -.5f, 0.f), .rotation = rotation});
    vierkant::physics_component_t cmp = {};
    cmp.shape = collision::box_t{.half_extents = {50.f, .5f, 50.f}};
    cmp.mass = 0.f;
    ramp->add_component(cmp);
    scene->add_object(ramp);
}

//! 1.8m character: 0.3 radius + 1.2 cylinder, shape_transform puts the origin at the feet
vierkant::Object3DPtr create_character(const std::shared_ptr<vierkant::ObjectStore> &object_store,
                                       const std::shared_ptr<vierkant::PhysicsScene> &scene,
                                       const glm::vec3 &position)
{
    constexpr float radius = .3f, cylinder_height = 1.2f;
    auto player = object_store->create_object();
    player->set_transform({.translation = position});
    vierkant::physics_component_t cmp = {};
    cmp.shape = collision::capsule_t{.radius = radius, .height = cylinder_height};
    cmp.shape_transform = transform_t{.translation = {0.f, .5f * cylinder_height + radius, 0.f}};
    cmp.mass = 80.f;
    cmp.character = vierkant::character_t{};
    player->add_component(cmp);
    scene->add_object(player);
    return player;
}

TEST(PhysicsContext, collision_shapes)
{
    PhysicsContext context;
    auto box = Geometry::Box();
    EXPECT_TRUE(create_collision_shape(context, box, true));
    EXPECT_TRUE(create_collision_shape(context, box, false));
    EXPECT_TRUE(context.create_collision_shape(collision::plane_t()));
    EXPECT_TRUE(context.create_collision_shape(collision::box_t()));
    EXPECT_TRUE(context.create_collision_shape(collision::sphere_t()));
    EXPECT_TRUE(context.create_collision_shape(collision::cylinder_t()));
    EXPECT_TRUE(context.create_collision_shape(collision::capsule_t()));
}

TEST(PhysicsContext, add_remove_object)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);
    auto &context = scene->physics_context();

    glm::vec3 gravity = {0.f, -9.81f, 0.f};
    context.set_gravity(gravity);
    EXPECT_EQ(context.gravity(), gravity);

    // create object / init transform
    auto a = object_store->create_object();
    a->set_transform({});

    // a does not (yet) have a vierkant::physics_component, so adding has no effect
    scene->add_object(a);
    EXPECT_FALSE(context.contains(a->id()));
    scene->remove_object(a);

    // now add required component
    vierkant::object_component auto &cmp = a->add_component<vierkant::physics_component_t>();
    cmp.shape = collision::box_t{glm::vec3(0.5f)};
    scene->physics_context().add_object(a->id(), *a->transform(), cmp);

    EXPECT_TRUE(context.contains(a->id()));
    EXPECT_EQ(context.body_interface().velocity(a->id()), glm::vec3(0));
    auto test_velocity = glm::vec3(0, 1.f, 0.f);
    context.body_interface().set_velocity(a->id(), test_velocity);

    context.step_simulation(1.f / 60.f, 2);

    // TODO: fails, why?
    //    EXPECT_EQ(context.body_interface().velocity(a->id()), test_velocity);

    context.remove_object(a->id(), cmp);
    EXPECT_FALSE(context.contains(a->id()));
}

TEST(PhysicsContext, character)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);
    auto &context = scene->physics_context();
    context.set_gravity({0.f, -9.81f, 0.f});

    // static, concave triangle-mesh as ground, top-surface at y == 0.5
    constexpr float ground_height = .5f;
    auto ground = object_store->create_object();
    ground->set_transform({});
    vierkant::physics_component_t ground_cmp = {};
    ground_cmp.shape = create_collision_shape(context, Geometry::Box(), false);
    ground_cmp.mass = 0.f;
    ground->add_component(ground_cmp);
    scene->add_object(ground);

    // 1.8m character: 0.3 radius + 1.2 cylinder, shape_transform puts the origin at the feet
    constexpr float radius = .3f, cylinder_height = 1.2f, start_height = 3.f;
    auto player = object_store->create_object();
    player->set_transform({.translation = {0.f, start_height, 0.f}});
    vierkant::physics_component_t player_cmp = {};
    player_cmp.shape = collision::capsule_t{.radius = radius, .height = cylinder_height};
    player_cmp.shape_transform = transform_t{.translation = {0.f, .5f * cylinder_height + radius, 0.f}};
    player_cmp.mass = 80.f;
    player_cmp.character = vierkant::character_t{};
    player->add_component(player_cmp);
    scene->add_object(player);

    // the character-state is part of the physics-component, refreshed after each step
    const auto &character = *player->get_component<vierkant::physics_component_t>().character;

    // next update will pick up newly added objects
    scene->update(0.f);
    EXPECT_TRUE(context.contains(player->id()));
    EXPECT_EQ(character.ground_state, vierkant::GroundState::InAir);

    // reading the state of a non-character is a no-op, it does not clobber the passed-in state
    vierkant::character_t not_a_character = {.ground_state = vierkant::GroundState::OnGround};
    context.read_character_state(ground->id(), not_a_character);
    EXPECT_EQ(not_a_character.ground_state, vierkant::GroundState::OnGround);

    for(uint32_t i = 0; i < 200; ++i) { scene->update(1.f / 60.f); }

    // the character fell, its object-transform tracked the body via the existing readback
    EXPECT_LT(player->transform()->translation.y, start_height);

    // ... and came to rest with its feet on the ground
    EXPECT_NEAR(player->transform()->translation.y, ground_height, .05f);
    EXPECT_EQ(character.ground_state, vierkant::GroundState::OnGround);

    // rotation is locked -> the capsule stayed upright
    EXPECT_NEAR(std::abs(player->transform()->rotation.w), 1.f, 1.e-5f);

    context.remove_object(player->id(), player_cmp);
    EXPECT_FALSE(context.contains(player->id()));
}

TEST(PhysicsContext, character_slope)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);
    auto &context = scene->physics_context();
    context.set_gravity({0.f, -9.81f, 0.f});

    constexpr float ramp_angle = 40.f;
    create_ramp(object_store, scene, ramp_angle);

    // 1.8m character standing on the ramp, slope-limit below the ramp's angle
    constexpr float radius = .3f, cylinder_height = 1.2f;
    auto player = object_store->create_object();
    player->set_transform({.translation = {0.f, .1f, 0.f}});
    vierkant::physics_component_t player_cmp = {};
    player_cmp.shape = collision::capsule_t{.radius = radius, .height = cylinder_height};
    player_cmp.shape_transform = transform_t{.translation = {0.f, .5f * cylinder_height + radius, 0.f}};
    player_cmp.mass = 80.f;
    player_cmp.character = vierkant::character_t{.max_slope_angle = glm::radians(ramp_angle - 10.f)};
    player->add_component(player_cmp);
    scene->add_object(player);

    constexpr float dt = 1.f / 60.f;
    auto &phys_cmp = player->get_component<vierkant::physics_component_t>();

    // max_slope_angle reaches the body: the ramp is too steep to stand on
    for(uint32_t i = 0; i < 60; ++i) { scene->update(dt); }
    EXPECT_EQ(phys_cmp.character->ground_state, vierkant::GroundState::OnSteepGround);

    // raising the limit above the ramp's angle is a creation-time change -> rebuild the body
    phys_cmp.character->max_slope_angle = glm::radians(ramp_angle + 10.f);
    phys_cmp.mode = vierkant::physics_component_t::UPDATE;

    for(uint32_t i = 0; i < 60; ++i) { scene->update(dt); }
    EXPECT_EQ(phys_cmp.character->ground_state, vierkant::GroundState::OnGround);
}

TEST(PhysicsContext, player_move)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);
    auto &context = scene->physics_context();
    context.set_gravity({0.f, -9.81f, 0.f});

    // static box as ground, top-surface at y == 0
    auto ground = object_store->create_object();
    ground->set_transform({.translation = {0.f, -.5f, 0.f}});
    vierkant::physics_component_t ground_cmp = {};
    ground_cmp.shape = collision::box_t{.half_extents = {50.f, .5f, 50.f}};
    ground_cmp.mass = 0.f;
    ground->add_component(ground_cmp);
    scene->add_object(ground);

    // 1.8m character: 0.3 radius + 1.2 cylinder, shape_transform puts the origin at the feet
    constexpr float radius = .3f, cylinder_height = 1.2f;
    auto player = object_store->create_object();
    player->set_transform({.translation = {0.f, .1f, 0.f}});
    vierkant::physics_component_t player_cmp = {};
    player_cmp.shape = collision::capsule_t{.radius = radius, .height = cylinder_height};
    player_cmp.shape_transform = transform_t{.translation = {0.f, .5f * cylinder_height + radius, 0.f}};
    player_cmp.mass = 80.f;
    player_cmp.character = vierkant::character_t{};
    player->add_component(player_cmp);
    scene->add_object(player);

    constexpr float dt = 1.f / 60.f;
    auto &input = *player->get_component<vierkant::physics_component_t>().character;

    // let the capsule settle on the ground
    for(uint32_t i = 0; i < 60; ++i) { scene->update(dt); }
    ASSERT_EQ(input.ground_state, vierkant::GroundState::OnGround);
    const glm::vec3 rest_position = player->transform()->translation;

    // no input -> the tracker holds the position
    for(uint32_t i = 0; i < 60; ++i) { scene->update(dt); }
    EXPECT_NEAR(glm::length(player->transform()->translation - rest_position), 0.f, .01f);

    // the character-body has no contact-friction, so the tracker settles right at max_speed
    constexpr float speed_eps = .02f;

    // full forward-input, yaw == 0 -> movement along -z at max_speed
    input.move = {0.f, 1.f};
    for(uint32_t i = 0; i < 120; ++i) { scene->update(dt); }
    glm::vec3 velocity = context.body_interface().velocity(player->id());
    EXPECT_NEAR(velocity.z, -input.max_speed, speed_eps);
    EXPECT_NEAR(velocity.x, 0.f, .01f);
    EXPECT_LT(player->transform()->translation.z, rest_position.z - 1.f);

    // ... yaw rotates the movement-basis, 90 degrees puts 'forward' onto -x
    input.yaw = glm::half_pi<float>();
    for(uint32_t i = 0; i < 120; ++i) { scene->update(dt); }
    velocity = context.body_interface().velocity(player->id());
    EXPECT_NEAR(velocity.x, -input.max_speed, speed_eps);

    // input beyond the unit-disc is clamped, not scaled up
    input.move = {0.f, 10.f};
    for(uint32_t i = 0; i < 120; ++i) { scene->update(dt); }
    EXPECT_NEAR(context.body_interface().velocity(player->id()).x, -input.max_speed, speed_eps);

    // releasing the input brakes to a standstill
    input.move = {};
    for(uint32_t i = 0; i < 60; ++i) { scene->update(dt); }
    EXPECT_NEAR(glm::length(context.body_interface().velocity(player->id())), 0.f, .05f);

    // deliberately no remove_object here: the scene is destroyed with a live character
}

TEST(PhysicsContext, character_jump)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);
    auto &context = scene->physics_context();
    context.set_gravity({0.f, -9.81f, 0.f});
    create_ground(object_store, scene, {50.f, .5f, 50.f});
    auto player = create_character(object_store, scene, {0.f, .1f, 0.f});
    auto &input = *player->get_component<vierkant::physics_component_t>().character;

    constexpr float dt = 1.f / 60.f;
    for(uint32_t i = 0; i < 60; ++i) { scene->update(dt); }
    ASSERT_EQ(input.ground_state, vierkant::GroundState::OnGround);
    const float rest_height = player->transform()->translation.y;

    // a jump from standing reaches jump_height and lands again
    input.jump = true;
    float apex = rest_height;
    for(uint32_t i = 0; i < 120; ++i)
    {
        scene->update(dt);
        apex = std::max(apex, player->transform()->translation.y);
    }
    EXPECT_NEAR(apex - rest_height, input.jump_height, .1f);
    EXPECT_NEAR(player->transform()->translation.y, rest_height, .05f);
    EXPECT_EQ(input.ground_state, vierkant::GroundState::OnGround);

    // jump again, then press mid-air, well past the coyote-window
    input.jump = true;
    for(uint32_t i = 0; i < 20; ++i) { scene->update(dt); }
    ASSERT_NE(input.ground_state, vierkant::GroundState::OnGround);
    float velocity_y = context.body_interface().velocity(player->id()).y;

    // ... which is ignored: gravity keeps pulling, there is no second impulse
    input.jump = true;
    scene->update(dt);
    EXPECT_LT(context.body_interface().velocity(player->id()).y, velocity_y);
}

TEST(PhysicsContext, character_coyote_time)
{
    constexpr float dt = 1.f / 60.f;

    // walk off a narrow platform, wait, then jump. returns the vertical velocity right afterwards
    auto jump_after_leaving_ground = [](float wait) {
        std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
        auto scene = vierkant::PhysicsScene::create(object_store);
        scene->physics_context().set_gravity({0.f, -9.81f, 0.f});
        create_ground(object_store, scene, {2.f, .5f, 2.f});
        auto player = create_character(object_store, scene, {0.f, .1f, 0.f});
        auto &input = *player->get_component<vierkant::physics_component_t>().character;

        for(uint32_t i = 0; i < 60; ++i) { scene->update(dt); }
        EXPECT_EQ(input.ground_state, vierkant::GroundState::OnGround);

        // forward until the platform-edge is passed
        input.move = {0.f, 1.f};
        uint32_t steps = 0;
        while(input.ground_state == vierkant::GroundState::OnGround && steps++ < 600) { scene->update(dt); }
        EXPECT_LT(steps, 600);

        for(float t = 0.f; t < wait; t += dt) { scene->update(dt); }
        input.jump = true;
        scene->update(dt);
        return scene->physics_context().body_interface().velocity(player->id()).y;
    };

    // just after leaving the ground the jump is still accepted: sqrt(2 * g * jump_height), minus one step of gravity
    EXPECT_NEAR(jump_after_leaving_ground(0.f), std::sqrt(2.f * 9.81f * 1.1f) - 9.81f * dt, .1f);

    // ... and is gone once the window has passed
    EXPECT_LT(jump_after_leaving_ground(.2f), 0.f);
}

TEST(PhysicsContext, character_stands_on_slope)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);
    scene->physics_context().set_gravity({0.f, -9.81f, 0.f});

    // 30 degrees, well inside the default 50 degree slope-limit
    create_ramp(object_store, scene, 30.f);
    auto player = create_character(object_store, scene, {0.f, .1f, 0.f});
    auto &input = *player->get_component<vierkant::physics_component_t>().character;

    constexpr float dt = 1.f / 60.f;
    for(uint32_t i = 0; i < 120; ++i) { scene->update(dt); }
    ASSERT_EQ(input.ground_state, vierkant::GroundState::OnGround);

    // the ground-normal is read back and matches the ramp
    EXPECT_NEAR(glm::degrees(std::acos(glm::dot(input.ground_normal, glm::vec3(0.f, 1.f, 0.f)))), 30.f, 1.f);

    // the body has no friction, so only the gravity-compensation keeps it from sliding off
    const glm::vec3 rest_position = player->transform()->translation;
    for(uint32_t i = 0; i < 120; ++i) { scene->update(dt); }
    EXPECT_NEAR(glm::length(player->transform()->translation - rest_position), 0.f, .02f);
}

TEST(PhysicsContext, character_cannot_climb_steep_slope)
{
    constexpr float dt = 1.f / 60.f;

    // slide down a ramp the character declares unwalkable, with or without uphill input.
    // the ramp is deliberately shallow - the tracker is strong enough to fight a 30 degree slope,
    // so this exercises the slope-check rather than gravity. returns the distance slid.
    auto slide = [](bool uphill_input) {
        std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
        auto scene = vierkant::PhysicsScene::create(object_store);
        scene->physics_context().set_gravity({0.f, -9.81f, 0.f});

        create_ramp(object_store, scene, 30.f);
        auto player = create_character(object_store, scene, {0.f, .1f, 0.f});
        auto &phys_cmp = player->get_component<vierkant::physics_component_t>();
        phys_cmp.character->max_slope_angle = glm::radians(20.f);
        phys_cmp.mode = vierkant::physics_component_t::UPDATE;
        auto &input = *phys_cmp.character;

        for(uint32_t i = 0; i < 30; ++i) { scene->update(dt); }
        EXPECT_EQ(input.ground_state, vierkant::GroundState::OnSteepGround);
        const glm::vec3 start_position = player->transform()->translation;

        // -z is uphill
        if(uphill_input) { input.move = {0.f, 1.f}; }
        for(uint32_t i = 0; i < 120; ++i) { scene->update(dt); }

        // gravity is in charge: the character keeps sliding downhill
        EXPECT_LT(player->transform()->translation.y, start_position.y);
        EXPECT_GT(player->transform()->translation.z, start_position.z);
        return glm::length(player->transform()->translation - start_position);
    };

    // ... and the tracker stays silent, so the input makes no difference at all
    EXPECT_NEAR(slide(true), slide(false), .05f);
}

TEST(PhysicsContext, character_does_not_stick_to_walls)
{
    constexpr float dt = 1.f / 60.f;

    // fall for a second, optionally right next to a wall the input pushes into.
    // returns the distance fallen
    auto fall = [](bool with_wall) {
        std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
        auto scene = vierkant::PhysicsScene::create(object_store);
        scene->physics_context().set_gravity({0.f, -9.81f, 0.f});

        if(with_wall)
        {
            auto wall = object_store->create_object();
            wall->set_transform({.translation = {.8f, 0.f, 0.f}});
            vierkant::physics_component_t cmp = {};
            cmp.shape = collision::box_t{.half_extents = {.5f, 10.f, 10.f}};
            cmp.mass = 0.f;
            wall->add_component(cmp);
            scene->add_object(wall);
        }
        auto player = create_character(object_store, scene, {0.f, 0.f, 0.f});
        auto &input = *player->get_component<vierkant::physics_component_t>().character;

        // full input towards +x, i.e. into the wall
        input.move = {1.f, 0.f};
        scene->update(dt);
        const float start_height = player->transform()->translation.y;
        for(uint32_t i = 0; i < 60; ++i) { scene->update(dt); }
        return start_height - player->transform()->translation.y;
    };

    // pressed against a wall the character still falls freely - no friction to hang on
    EXPECT_NEAR(fall(true), fall(false), .01f);
}

TEST(PhysicsContext, simulation)
{
    //    spdlog::set_level(spdlog::level::debug);

    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);
    auto box = Geometry::Box();
    auto collision_shape = create_collision_shape(scene->physics_context(), box, true);

    Object3DPtr a(object_store->create_object()), b(object_store->create_object()), c(object_store->create_object()),
            ground(object_store->create_object());

    auto &body_interface = scene->physics_context().body_interface();

    std::map<uint32_t, uint32_t> contact_map, sensor_map;

    std::mutex mutex;

    vierkant::physics_component_t phys_cmp = {};
    phys_cmp.mass = 1.f;
    phys_cmp.shape = collision_shape;

    vierkant::PhysicsContext::callbacks_t callbacks;
    callbacks.contact_begin = [&contact_map, &mutex](uint32_t obj1, uint32_t obj2) {
        std::unique_lock lock(mutex);
        spdlog::debug("contact_begin: {}", obj1);
        contact_map[obj1]++;
    };
    callbacks.contact_end = [&contact_map, &mutex](uint32_t obj1, uint32_t obj2) {
        std::unique_lock lock(mutex);
        spdlog::debug("contact_end: {}", obj1);
        contact_map[obj1]--;
    };
    a->add_component(phys_cmp);
    b->add_component(phys_cmp);

    // add c as static body with zero mass
    phys_cmp.mass = 0.f;
    c->add_component(phys_cmp);

    phys_cmp.shape = vierkant::collision::box_t{.half_extents = {2.f, .2f, 2.f}};
    ground->add_component(phys_cmp);

    Object3DPtr objects[] = {ground, a, b, c};
    float i = 0;
    for(const auto &obj: objects)
    {
        obj->set_transform({.translation = {0.f, i++ * 5.f, 0.f}});
        scene->add_object(obj);
        scene->physics_context().set_callbacks(obj->id(), callbacks);

        // will be added after an update
        EXPECT_FALSE(scene->physics_context().contains(obj->id()));
    }

    // next update will pick up newly added objects
    scene->update(0.f);

    for(const auto &obj: objects)
    {
        // will be added after an update
        EXPECT_TRUE(scene->physics_context().contains(obj->id()));
    }

    auto sensor = object_store->create_object();
    sensor->name = "sensor";
    sensor->set_transform({.translation = {0.f, 3.f, 0.f}});
    phys_cmp.sensor = true;
    phys_cmp.kinematic = true;
    phys_cmp.shape = collision::box_t{glm::vec3(4.f, 0.5f, 4.f)};
    sensor->add_component(phys_cmp);
    scene->add_object(sensor);
    scene->physics_context().set_callbacks(sensor->id(), callbacks);

    auto tground = ground->transform() ? *ground->transform() : vierkant::transform_t{};
    auto ta = a->transform() ? *a->transform() : vierkant::transform_t{};
    auto tb = b->transform() ? *b->transform() : vierkant::transform_t{};
    auto tc = c->transform() ? *c->transform() : vierkant::transform_t{};

    // run simulation a bit
    for(uint32_t l = 0; l < 50; ++l) { scene->update(1.f / 60.f); }

    EXPECT_NE(body_interface.velocity(a->id()), glm::vec3(0));

    // bodies should be pulled down some way
    EXPECT_NE(ta, *a->transform());
    EXPECT_NE(tb, *b->transform());

    // ground and c were static and did not move
    EXPECT_EQ(tc, *c->transform());
    EXPECT_EQ(tground, *ground->transform());

    // remove object, again keep track of transforms
    scene->remove_object(b);
    ta = a->transform() ? *a->transform() : vierkant::transform_t{};
    tb = b->transform() ? *b->transform() : vierkant::transform_t{};

    // again, run simulation a bit
    for(uint32_t l = 0; l < 50; ++l)
    {
        scene->update(1.f / 60.f);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    // b was removed, transform should still be the same
    EXPECT_NE(ta, *a->transform());
    EXPECT_EQ(tb, *b->transform());

    // check if a and ground have contacts
    EXPECT_TRUE(contact_map[a->id()]);
    EXPECT_TRUE(contact_map[ground->id()]);

    // c was floating, -> no contacts ever
    EXPECT_FALSE(contact_map.contains(c->id()));

    // b got removed
    //    EXPECT_TRUE(contact_map.contains(b->id()));
    //    EXPECT_TRUE(!contact_map[b->id()]);

    // sensor was passed -> no contacts now, but there were some
    EXPECT_TRUE(contact_map.contains(sensor->id()));
    EXPECT_TRUE(!contact_map[sensor->id()]);

    //    auto debug_lines = context.debug_render();
    //    EXPECT_FALSE(debug_lines->positions.empty());
    //    EXPECT_EQ(debug_lines->positions.size(), debug_lines->colors.size());
}

TEST(PhysicsContext, fixed_timestep_survives_large_delta)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);
    scene->physics_context().set_gravity({0.f, -9.81f, 0.f});
    create_ground(object_store, scene, {5.f, .5f, 5.f});

    // a stack of boxes, each resting on the one below
    constexpr float half_extent = .5f;
    constexpr uint32_t num_boxes = 8;
    std::vector<vierkant::Object3DPtr> boxes;

    for(uint32_t i = 0; i < num_boxes; ++i)
    {
        auto box = object_store->create_object();
        // small lateral offsets: a perfectly aligned stack survives a large step, a real-world one does not
        const float x = .05f * static_cast<float>(i % 2), z = -.05f * static_cast<float>(i % 3);
        box->set_transform({.translation = {x, half_extent + static_cast<float>(i) * 2.f * half_extent, z}});
        vierkant::physics_component_t cmp = {};
        cmp.shape = collision::box_t{.half_extents = glm::vec3(half_extent)};
        cmp.mass = 1.f;
        box->add_component(cmp);
        scene->add_object(box);
        boxes.push_back(box);
    }

    // short settle. the bodies must still be awake when the stall hits, a sleeping stack is not simulated at all
    constexpr float dt = 1.f / 60.f;
    for(uint32_t i = 0; i < 20; ++i) { scene->update(dt); }

    std::vector<glm::vec3> settled;
    for(const auto &box: boxes) { settled.push_back(box->transform()->translation); }

    // a stall (scene-load, shader-compilation) shows up as one huge frame-delta.
    // it must be dropped, not handed to the solver as a single step, which collapses the stack
    scene->update(3.0);

    for(uint32_t i = 0; i < num_boxes; ++i)
    {
        const auto &translation = boxes[i]->transform()->translation;
        EXPECT_NEAR(translation.x, settled[i].x, .05f);
        EXPECT_NEAR(translation.y, settled[i].y, .05f);
        EXPECT_NEAR(translation.z, settled[i].z, .05f);
    }
}

TEST(PhysicsContext, fixed_timestep_is_framerate_independent)
{
    // binary-exact, so both runs consume the accumulator without drift
    constexpr double fixed_timestep = 1.0 / 64.0;

    // free-falling box, no ground. returns its height after num_frames * frame_delta seconds
    auto drop_box = [](double frame_delta, uint32_t num_frames) -> float {
        std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
        auto scene = vierkant::PhysicsScene::create(object_store);
        scene->physics_context().set_gravity({0.f, -9.81f, 0.f});
        scene->fixed_timestep = fixed_timestep;

        auto box = object_store->create_object();
        box->set_transform({.translation = {0.f, 10.f, 0.f}});
        vierkant::physics_component_t cmp = {};
        cmp.shape = collision::box_t{.half_extents = glm::vec3(.5f)};
        cmp.mass = 1.f;
        box->add_component(cmp);
        scene->add_object(box);

        for(uint32_t i = 0; i < num_frames; ++i) { scene->update(frame_delta); }
        return box->transform()->translation.y;
    };

    // same second of simulated time, delivered at 64hz and at 16hz
    EXPECT_NEAR(drop_box(fixed_timestep, 64), drop_box(4.0 * fixed_timestep, 16), 1.e-4f);
}

TEST(PhysicsContext, fixed_update_is_framerate_independent)
{
    // velocity after one second of constant force
    auto simulate = [](uint32_t fps, bool apply_force) -> float {
        std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
        auto scene = vierkant::PhysicsScene::create(object_store);
        scene->physics_context().set_gravity({});

        auto obj = object_store->create_object();
        vierkant::physics_component_t cmp = {};
        cmp.shape = collision::sphere_t{.radius = .5f};
        cmp.mass = 1.f;
        cmp.linear_damping = 0.f;
        obj->add_component(cmp);
        scene->add_object(obj);
        scene->update(0.0);

        double time = 0.0;
        scene->fixed_update_fn = [&](double step) {
            time += step;
            if(apply_force) { scene->physics_context().body_interface().add_force(obj->id(), {20.f, 0.f, 0.f}); }
        };
        // half a frame extra, keeps the number of steps clear of rounding
        scene->update(.5 / 240.0);
        for(uint32_t i = 0; i < fps; ++i) { scene->update(1.0 / fps); }
        EXPECT_NEAR(time, 1.0, 1.e-6);
        return scene->physics_context().body_interface().velocity(obj->id()).x;
    };
    EXPECT_EQ(simulate(60, false), 0.f);
    for(uint32_t fps: {30, 60, 120, 240}) { EXPECT_NEAR(simulate(fps, true), 20.f, 1.e-3f); }
}

TEST(PhysicsContext, fixed_update_adds_and_removes_objects)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);
    create_ground(object_store, scene, {5.f, .5f, 5.f});
    auto character = create_character(object_store, scene, {0.f, 1.f, 0.f});
    scene->update(1.0 / 60.0);
    const uint32_t character_id = character->id();

    // nothing else keeps the character alive
    std::weak_ptr<vierkant::Object3D> weak_character = character;
    character.reset();

    vierkant::Object3DPtr spawned;
    uint32_t num_calls = 0;
    scene->fixed_update_fn = [&](double) {
        if(!num_calls++)
        {
            scene->remove_object(weak_character.lock());
            return;
        }
        if(spawned) { return; }
        spawned = object_store->create_object();
        vierkant::physics_component_t cmp = {};
        cmp.shape = collision::sphere_t{.radius = .5f};
        cmp.mass = 1.f;
        spawned->add_component(cmp);
        scene->add_object(spawned);
    };
    // two steps in one update
    scene->update(2.0 / 60.0 + 1.e-4);
    EXPECT_EQ(num_calls, 2);
    EXPECT_TRUE(weak_character.expired());
    EXPECT_FALSE(scene->physics_context().contains(character_id));

    scene->update(1.0 / 60.0);
    EXPECT_TRUE(scene->physics_context().contains(spawned->id()));

    // no steps while paused
    num_calls = 0;
    scene->simulation_playback = false;
    scene->update(1.0);
    EXPECT_EQ(num_calls, 0);
}

TEST(PhysicsContext, contacts_on_calling_thread)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);
    create_ground(object_store, scene, {50.f, .5f, 50.f});

    std::map<uint32_t, int> num_begin;
    vierkant::PhysicsContext::callbacks_t callbacks;
    const auto main_thread = std::this_thread::get_id();
    callbacks.contact_begin = [&](uint32_t object_id, uint32_t) {
        EXPECT_EQ(std::this_thread::get_id(), main_thread);
        num_begin[object_id]++;

        // changes the physics-state, from within a callback
        scene->physics_context().set_callbacks(object_id, {});
        scene->remove_object(scene->object_by_id(object_id)->shared_from_this());
    };

    constexpr uint32_t num_objects = 100;
    for(uint32_t i = 0; i < num_objects; ++i)
    {
        auto obj = object_store->create_object();
        obj->set_transform({.translation = {2.f * (i % 10) - 10.f, 1.f, 2.f * (i / 10) - 10.f}});
        vierkant::physics_component_t cmp = {};
        cmp.shape = collision::sphere_t{.radius = .5f};
        cmp.mass = 1.f;
        obj->add_component(cmp);
        scene->add_object(obj);
        scene->physics_context().set_callbacks(obj->id(), callbacks);
    }
    for(uint32_t i = 0; i < 60; ++i) { scene->update(1.0 / 60.0); }

    EXPECT_EQ(num_begin.size(), num_objects);
    for(const auto &[object_id, count]: num_begin)
    {
        EXPECT_EQ(count, 1);
        EXPECT_FALSE(scene->physics_context().contains(object_id));
    }
}

TEST(PhysicsContext, contact_end_of_removed_object)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);

    // two boxes in one body, below and next to a sphere
    auto trigger = object_store->create_object();
    vierkant::physics_component_t cmp = {};
    cmp.sensor = true;
    auto geometry = Geometry::Box();
    vierkant::mesh_asset_t mesh_asset = {};
    std::vector<Mesh::entry_create_info_t> entries(2);
    for(auto &entry: entries) { entry.geometry = geometry; }
    entries[0].transform.translation = {0.f, -.95f, 0.f};
    entries[1].transform.translation = {-.95f, 0.f, 0.f};
    mesh_asset.bundle = vierkant::create_mesh_buffers(entries, {});
    scene->physics_context().mesh_provider = [&mesh_asset](const vierkant::MeshId &) { return &mesh_asset; };
    cmp.shape = scene->physics_context().create_convex_collision_shape({.mesh_id = {}});
    trigger->add_component(cmp);
    scene->add_object(trigger);

    auto obj = object_store->create_object();
    cmp = {};
    cmp.shape = collision::sphere_t{.radius = .5f};
    cmp.mass = 1.f;
    obj->add_component(cmp);
    scene->add_object(obj);
    const uint32_t object_id = obj->id();

    std::vector<uint32_t> begin, end;
    vierkant::PhysicsContext::callbacks_t callbacks;
    callbacks.contact_begin = [&](uint32_t, uint32_t other) { begin.push_back(other); };
    callbacks.contact_end = [&](uint32_t, uint32_t other) { end.push_back(other); };
    scene->physics_context().set_callbacks(trigger->id(), callbacks);

    // one event per pair of bodies, not per sub-shape
    scene->update(1.0 / 60.0);
    EXPECT_EQ(begin, std::vector<uint32_t>{object_id});
    EXPECT_TRUE(end.empty());

    scene->remove_object(obj);
    for(uint32_t i = 0; i < 2; ++i) { scene->update(1.0 / 60.0); }
    EXPECT_EQ(begin.size(), 1);
    EXPECT_EQ(end, std::vector<uint32_t>{object_id});
}

//! a sphere with callbacks above the ground, or inside a trigger that has callbacks too
struct contact_scene_t
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    std::shared_ptr<vierkant::PhysicsScene> scene = vierkant::PhysicsScene::create(object_store);
    vierkant::Object3DPtr trigger, sphere;

    //! contact-events per object, true for contact_begin
    std::map<uint32_t, std::vector<bool>> events;
    vierkant::PhysicsContext::callbacks_t callbacks;

    explicit contact_scene_t(bool use_trigger)
    {
        callbacks.contact_begin = [this](uint32_t object_id, uint32_t) { events[object_id].push_back(true); };
        callbacks.contact_end = [this](uint32_t object_id, uint32_t) { events[object_id].push_back(false); };

        if(use_trigger)
        {
            trigger = object_store->create_object();
            trigger->add_component<vierkant::physics_component_t>(
                    {.shape = collision::box_t{.half_extents = glm::vec3(5.f)}, .sensor = true});
            scene->add_object(trigger);
            scene->physics_context().set_callbacks(trigger->id(), callbacks);
        }
        else { create_ground(object_store, scene, {50.f, .5f, 50.f}); }

        sphere = object_store->create_object();
        sphere->set_transform({.translation = {0.f, 1.f, 0.f}});
        sphere->add_component<vierkant::physics_component_t>(
                {.shape = collision::sphere_t{.radius = .5f}, .mass = 1.f});
        scene->add_object(sphere);
        scene->physics_context().set_callbacks(sphere->id(), callbacks);
    }

    void update(uint32_t num_steps)
    {
        for(uint32_t i = 0; i < num_steps; ++i) { scene->update(1.0 / 60.0); }
    }
};

TEST(PhysicsContext, callbacks_survive_new_body)
{
    // the body is made again before the sphere reaches the ground
    for(bool disable: {false, true})
    {
        contact_scene_t s(false);
        s.update(1);
        EXPECT_TRUE(s.events.empty());

        if(disable)
        {
            s.sphere->enabled = false;
            s.update(1);
            EXPECT_FALSE(s.scene->physics_context().contains(s.sphere->id()));
            s.sphere->enabled = true;
        }
        else { s.sphere->get_component<physics_component_t>().mode = physics_component_t::UPDATE; }

        s.update(60);
        ASSERT_FALSE(s.events[s.sphere->id()].empty()) << "disable: " << disable;
        EXPECT_TRUE(s.events[s.sphere->id()].front());
    }
}

TEST(PhysicsContext, contact_end_of_disabled_object)
{
    contact_scene_t s(true);
    s.update(1);
    s.sphere->enabled = false;
    s.update(2);

    const std::vector<bool> expected = {true, false};
    EXPECT_EQ(s.events[s.sphere->id()], expected);
    EXPECT_EQ(s.events[s.trigger->id()], expected);
}

TEST(PhysicsContext, contact_stays_with_new_body)
{
    // either of the two touching objects gets a new body
    for(bool update_trigger: {false, true})
    {
        contact_scene_t s(true);
        s.update(1);
        auto &obj = update_trigger ? s.trigger : s.sphere;
        obj->get_component<physics_component_t>().mode = physics_component_t::UPDATE;
        s.update(3);

        const std::vector<bool> expected = {true};
        EXPECT_EQ(s.events[s.sphere->id()], expected) << "update_trigger: " << update_trigger;
        EXPECT_EQ(s.events[s.trigger->id()], expected) << "update_trigger: " << update_trigger;

        // the contact still ends
        s.scene->remove_object(s.sphere);
        s.update(1);
        EXPECT_EQ(s.events[s.trigger->id()], std::vector<bool>({true, false})) << "update_trigger: " << update_trigger;
    }
}

TEST(PhysicsContext, remove_object_drops_callbacks)
{
    // with and without a body
    for(bool has_body: {false, true})
    {
        contact_scene_t s(true);
        if(has_body) { s.update(1); }
        s.events.clear();

        // no callbacks after it was removed and added again, the trigger still has its own
        s.scene->remove_object(s.sphere);
        s.scene->add_object(s.sphere);
        s.update(1);
        EXPECT_TRUE(s.events[s.sphere->id()].empty()) << "has_body: " << has_body;

        // the old contact ends before the new one begins
        const std::vector<bool> expected = has_body ? std::vector<bool>{false, true} : std::vector<bool>{true};
        EXPECT_EQ(s.events[s.trigger->id()], expected) << "has_body: " << has_body;
    }

    // same for a removed physics-component
    contact_scene_t s(true);
    s.update(1);
    const auto cmp = s.sphere->get_component<physics_component_t>();
    s.sphere->get_component<physics_component_t>().mode = physics_component_t::REMOVE;
    s.update(1);
    EXPECT_FALSE(s.sphere->has_component<physics_component_t>());
    s.events.clear();
    s.sphere->add_component(cmp).mode = physics_component_t::UPDATE;
    s.update(1);
    EXPECT_TRUE(s.events[s.sphere->id()].empty());
    EXPECT_EQ(s.events[s.trigger->id()], std::vector<bool>{true});
}

TEST(PhysicsContext, clear_scene_from_contact)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);
    create_ground(object_store, scene, {50.f, .5f, 50.f});

    uint32_t num_calls = 0;
    vierkant::PhysicsContext::callbacks_t callbacks;
    callbacks.contact_begin = [&](uint32_t, uint32_t) {
        num_calls++;
        scene->clear();
    };
    for(uint32_t i = 0; i < 4; ++i)
    {
        auto obj = object_store->create_object();
        obj->set_transform({.translation = {2.f * i, .45f, 0.f}});
        vierkant::physics_component_t cmp = {};
        cmp.shape = collision::sphere_t{.radius = .5f};
        cmp.mass = 1.f;
        obj->add_component(cmp);
        scene->add_object(obj);
        scene->physics_context().set_callbacks(obj->id(), callbacks);
    }
    for(uint32_t i = 0; i < 3; ++i) { scene->update(1.0 / 60.0); }

    // all contacts begin in the same step, the first one drops the others
    EXPECT_EQ(num_calls, 1);
}

TEST(PhysicsContext, queries)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);
    const auto &context = scene->physics_context();

    auto add_box = [&](const glm::vec3 &position, bool sensor) {
        auto obj = object_store->create_object();
        obj->set_transform({.translation = position});
        vierkant::physics_component_t cmp = {};
        cmp.shape = collision::box_t{.half_extents = glm::vec3(.5f)};
        cmp.sensor = sensor;
        obj->add_component(cmp);
        scene->add_object(obj);
        return obj->id();
    };
    const uint32_t sensor_id = add_box({0.f, 0.f, -2.f}, true);
    const uint32_t near_id = add_box({0.f, 0.f, -5.f}, false);
    const uint32_t far_id = add_box({0.f, 0.f, -10.f}, false);
    scene->update(0.0);

    constexpr float eps = 1.e-3f;
    const vierkant::Ray ray({0.2f, 0.1f, 0.f}, {0.f, 0.f, -1.f});

    auto hit = context.cast_ray(ray, 100.f);
    ASSERT_TRUE(hit);
    EXPECT_EQ(hit->object_id, near_id);
    EXPECT_NEAR(hit->distance, 4.5f, eps);
    EXPECT_NEAR(glm::distance(hit->position, {0.2f, 0.1f, -4.5f}), 0.f, eps);
    EXPECT_NEAR(glm::distance(hit->normal, {0.f, 0.f, 1.f}), 0.f, eps);

    // out of reach, ignored objects, sensors
    EXPECT_FALSE(context.cast_ray(ray, 4.4f));
    EXPECT_EQ(context.cast_ray(ray, 100.f, {.ignore = {near_id}})->object_id, far_id);
    EXPECT_FALSE(context.cast_ray(ray, 100.f, {.ignore = {near_id, far_id}}));
    EXPECT_EQ(context.cast_ray(ray, 100.f, {.sensors = true})->object_id, sensor_id);

    // starts inside
    EXPECT_EQ(context.cast_ray({{0.f, 0.f, -5.f}, {0.f, 0.f, -1.f}}, 100.f)->distance, 0.f);

    // passes the boxes, but not with a radius
    const vierkant::Ray ray_above({0.f, .7f, 0.f}, {0.f, 0.f, -1.f});
    EXPECT_FALSE(context.cast_ray(ray_above, 100.f));
    EXPECT_FALSE(context.cast_sphere(ray_above, .15f, 100.f));
    hit = context.cast_sphere(ray_above, .25f, 100.f);
    ASSERT_TRUE(hit);
    EXPECT_EQ(hit->object_id, near_id);

    // face-on, the center stops one radius away from the surface
    hit = context.cast_sphere(ray, .25f, 100.f);
    ASSERT_TRUE(hit);
    EXPECT_EQ(hit->object_id, near_id);
    EXPECT_NEAR(hit->distance, 4.25f, eps);
    EXPECT_NEAR(glm::distance(hit->position, {0.2f, 0.1f, -4.5f}), 0.f, eps);
    EXPECT_NEAR(glm::distance(hit->normal, {0.f, 0.f, 1.f}), 0.f, eps);
    EXPECT_EQ(context.cast_sphere(ray, .25f, 100.f, {.ignore = {near_id}})->object_id, far_id);

    auto overlap = [&](const vierkant::Sphere &sphere, const vierkant::physics_query_t &query = {}) {
        auto ids = context.overlap_sphere(sphere, query);
        return std::set<uint32_t>(ids.begin(), ids.end());
    };
    EXPECT_TRUE(overlap({{0.f, 0.f, -7.5f}, 1.9f}).empty());
    EXPECT_EQ(overlap({{0.f, 0.f, -7.5f}, 2.1f}), (std::set{near_id, far_id}));
    EXPECT_EQ(overlap({{0.f, 0.f, -7.5f}, 2.1f}, {.ignore = {far_id}}), std::set{near_id});
    EXPECT_EQ(overlap({{0.f, 0.f, -5.f}, 3.f}, {.sensors = true}), (std::set{sensor_id, near_id}));
}

TEST(PhysicsContext, constraint_by_object_id)
{
    // a box hangs from a static anchor, linked by object-id. returns the box's height after one second
    auto drop = [](bool link) {
        std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
        auto scene = vierkant::PhysicsScene::create(object_store);
        const auto shape = collision::box_t{.half_extents = glm::vec3(.5f)};

        auto anchor = object_store->create_object();
        anchor->set_transform({.translation = {0.f, 5.f, 0.f}});
        anchor->add_component<vierkant::physics_component_t>({.shape = shape});
        const auto anchor_id = anchor->add_component<vierkant::id_component_t>().id;

        auto box = object_store->create_object();
        box->set_transform({.translation = {0.f, 3.f, 0.f}});
        box->add_component<vierkant::physics_component_t>({.shape = shape, .mass = 1.f});
        const auto box_id = box->add_component<vierkant::id_component_t>().id;

        if(link)
        {
            vierkant::constraint_component_t constraint_cmp = {};
            constraint_cmp.body_constraints = {
                    {constraint::point_t{.point1 = {0.f, 1.f, 0.f}, .point2 = {0.f, -1.f, 0.f}}, box_id, anchor_id}};
            box->add_component(constraint_cmp);
        }
        scene->add_object(anchor);
        scene->add_object(box);

        for(uint32_t i = 0; i < 60; ++i) { scene->update(1.0 / 60.0); }
        return box->global_transform().translation.y;
    };
    EXPECT_NEAR(drop(true), 3.f, .05f);

    // control: without the link it falls
    EXPECT_LT(drop(false), 0.f);
}

TEST(PhysicsContext, clone_objects)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();

    // two bodies, constrained to each other and to a body outside the cloned set
    const auto outside_id = vierkant::ObjectId::random();
    auto a = object_store->create_object();
    auto b = object_store->create_object();
    a->add_component<vierkant::physics_component_t>({.mode = physics_component_t::ACTIVE});
    b->add_component<vierkant::physics_component_t>();
    const auto id_a = a->add_component<vierkant::id_component_t>().id;
    const auto id_b = b->add_component<vierkant::id_component_t>().id;

    vierkant::constraint_component_t constraint_cmp = {};
    constraint_cmp.body_constraints = {{constraint::point_t{}, id_a, id_b},
                                       {constraint::point_t{}, id_a, outside_id},
                                       {constraint::path_t{.path = id_b}, id_a, {}}};
    a->add_component(constraint_cmp);

    // a body without an object-id
    auto c = object_store->create_object();
    c->add_component<vierkant::physics_component_t>();

    const std::set<vierkant::Object3DPtr> objects = {a, b, c};
    auto clones = vierkant::clone_objects(*object_store, objects);
    ASSERT_EQ(clones.size(), 3);

    // clones follow the set's order
    auto clone_of = [&](const vierkant::Object3DPtr &obj) {
        return clones[std::distance(objects.begin(), objects.find(obj))].get();
    };
    auto *clone_a = clone_of(a), *clone_b = clone_of(b), *clone_c = clone_of(c);
    const auto clone_id_a = clone_a->get_component<vierkant::id_component_t>().id;
    const auto clone_id_b = clone_b->get_component<vierkant::id_component_t>().id;

    // fresh object-ids, reset mode
    EXPECT_NE(clone_id_a, id_a);
    EXPECT_NE(clone_id_b, id_b);
    EXPECT_NE(clone_id_a, clone_id_b);
    EXPECT_EQ(clone_a->get_component<vierkant::physics_component_t>().mode, vierkant::physics_component_t::INACTIVE);

    // an object-id only where the original had one
    EXPECT_FALSE(clone_c->has_component<vierkant::id_component_t>());

    // constraints inside the set follow the clones, the outside reference is kept
    const auto &cloned_constraints = clone_a->get_component<vierkant::constraint_component_t>().body_constraints;
    ASSERT_EQ(cloned_constraints.size(), 3);
    EXPECT_EQ(cloned_constraints[0].body_id1, clone_id_a);
    EXPECT_EQ(cloned_constraints[0].body_id2, clone_id_b);
    EXPECT_EQ(cloned_constraints[1].body_id1, clone_id_a);
    EXPECT_EQ(cloned_constraints[1].body_id2, outside_id);
    EXPECT_EQ(std::get<constraint::path_t>(cloned_constraints[2].constraint).path, clone_id_b);

    // originals are untouched
    EXPECT_EQ(a->get_component<vierkant::id_component_t>().id, id_a);
    EXPECT_EQ(a->get_component<vierkant::constraint_component_t>().body_constraints[0].body_id2, id_b);

    // a look-at target inside the cloned set follows the clone, one outside is kept
    b->add_component<vierkant::look_at_component_t>({.target = id_a});
    b->add_component<vierkant::follow_path_component_t>({.path = id_a});
    const std::set<vierkant::Object3DPtr> ab = {a, b};
    auto clones_ab = vierkant::clone_objects(*object_store, ab);
    auto *clone_a2 = clones_ab[std::distance(ab.begin(), ab.find(a))].get();
    auto *clone_b2 = clones_ab[std::distance(ab.begin(), ab.find(b))].get();
    EXPECT_EQ(clone_b2->get_component<vierkant::look_at_component_t>().target,
              clone_a2->get_component<vierkant::id_component_t>().id);
    EXPECT_EQ(clone_b2->get_component<vierkant::follow_path_component_t>().path,
              clone_a2->get_component<vierkant::id_component_t>().id);
    auto clones_b = vierkant::clone_objects(*object_store, {b});
    EXPECT_EQ(clones_b[0]->get_component<vierkant::look_at_component_t>().target, id_a);
    EXPECT_EQ(clones_b[0]->get_component<vierkant::follow_path_component_t>().path, id_a);

    // a seed derives the same ids on every call
    auto seeded_1 = vierkant::clone_objects(*object_store, {a}, "seed");
    auto seeded_2 = vierkant::clone_objects(*object_store, {a}, "seed");
    EXPECT_EQ(seeded_1[0]->get_component<vierkant::id_component_t>().id,
              seeded_2[0]->get_component<vierkant::id_component_t>().id);
    EXPECT_NE(seeded_1[0]->get_component<vierkant::id_component_t>().id, id_a);
}

TEST(PhysicsContext, lifetime_releases_body)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);
    auto &context = scene->physics_context();

    auto box = object_store->create_object();
    box->set_transform({});
    box->add_component<vierkant::physics_component_t>(
            {.shape = collision::box_t{.half_extents = glm::vec3(.5f)}, .mass = 1.f});
    box->add_component<vierkant::lifetime_component_t>({.remaining = 0.5});
    scene->add_object(box);

    scene->update(0.25);
    EXPECT_TRUE(context.contains(box->id()));

    scene->update(0.25);
    EXPECT_EQ(box->parent(), nullptr);
    EXPECT_FALSE(context.contains(box->id()));
}

TEST(PhysicsContext, emitter_spawns_bodies)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);
    auto &context = scene->physics_context();

    auto emitter = object_store->create_object();
    emitter->add_component<vierkant::emitter_component_t>({.burst = 3, .extents = glm::vec3(2.f)});

    auto tmpl = object_store->create_object();
    tmpl->enabled = false;
    tmpl->add_component<vierkant::physics_component_t>(
            {.shape = collision::box_t{.half_extents = glm::vec3(.5f)}, .mass = 1.f});
    const auto tmpl_id = tmpl->add_component<vierkant::id_component_t>().id;
    emitter->add_child(tmpl);
    scene->add_object(emitter);

    emitter->get_component<vierkant::emitter_component_t>().emit();
    scene->update(1.0 / 60.0);

    // clones get bodies in the same frame, with distinct object-ids. the disabled template has none.
    std::set<vierkant::ObjectId> object_ids;
    for(const auto &obj: scene->root()->children)
    {
        if(obj == emitter) { continue; }
        EXPECT_TRUE(context.contains(obj->id()));
        object_ids.insert(obj->get_component<vierkant::id_component_t>().id);
    }
    EXPECT_EQ(object_ids.size(), 3);
    EXPECT_FALSE(object_ids.contains(tmpl_id));
    EXPECT_FALSE(context.contains(tmpl->id()));
}

TEST(PhysicsContext, velocity_on_creation)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);
    auto &context = scene->physics_context();
    context.set_gravity({});

    const glm::vec3 linear_velocity = {1.f, 2.f, 3.f}, angular_velocity = {0.f, 1.f, 0.f};
    auto create_box = [&](bool kinematic) {
        auto box = object_store->create_object();
        box->set_transform({});
        box->add_component<vierkant::physics_component_t>({.shape = collision::box_t{.half_extents = glm::vec3(.5f)},
                                                           .mass = 1.f,
                                                           .linear_velocity = linear_velocity,
                                                           .angular_velocity = angular_velocity,
                                                           .kinematic = kinematic});
        scene->add_object(box);
        return box;
    };
    auto dynamic_box = create_box(false);
    auto kinematic_box = create_box(true);
    scene->update(0.0);

    EXPECT_EQ(context.body_interface().velocity(dynamic_box->id()), linear_velocity);
    EXPECT_EQ(context.body_interface().angular_velocity(dynamic_box->id()), angular_velocity);

    // kinematic bodies are moved by their transform, not by a velocity
    EXPECT_EQ(context.body_interface().velocity(kinematic_box->id()), glm::vec3(0.f));
    EXPECT_EQ(context.body_interface().angular_velocity(kinematic_box->id()), glm::vec3(0.f));
}

TEST(PhysicsContext, velocity_survives_recreate)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);
    auto &context = scene->physics_context();
    context.set_gravity({0.f, -9.81f, 0.f});

    // gravity changes the linear velocity, damping the angular one: both differ from the start values
    auto box = object_store->create_object();
    box->set_transform({});
    box->add_component<vierkant::physics_component_t>({.shape = collision::box_t{.half_extents = glm::vec3(.5f)},
                                                       .mass = 1.f,
                                                       .angular_velocity = {0.f, 2.f, 0.f}});
    scene->add_object(box);
    for(uint32_t i = 0; i < 30; ++i) { scene->update(1.0 / 60.0); }

    const auto &cmp = box->get_component<vierkant::physics_component_t>();
    const glm::vec3 linear_velocity = context.body_interface().velocity(box->id());
    const glm::vec3 angular_velocity = context.body_interface().angular_velocity(box->id());
    ASSERT_LT(linear_velocity.y, -4.f);
    ASSERT_LT(angular_velocity.y, 2.f);
    EXPECT_EQ(cmp.linear_velocity, linear_velocity);
    EXPECT_EQ(cmp.angular_velocity, angular_velocity);

    auto expect_velocity = [&] {
        EXPECT_TRUE(context.contains(box->id()));
        EXPECT_EQ(context.body_interface().velocity(box->id()), linear_velocity);
        EXPECT_EQ(context.body_interface().angular_velocity(box->id()), angular_velocity);
    };

    // re-create, as after an inspector edit
    box->get_component<vierkant::physics_component_t>().mode = vierkant::physics_component_t::UPDATE;
    scene->update(0.0);
    expect_velocity();

    // disable and enable
    box->enabled = false;
    scene->update(0.0);
    EXPECT_FALSE(context.contains(box->id()));
    box->enabled = true;
    scene->update(0.0);
    expect_velocity();
}

TEST(PhysicsContext, velocity_serialization)
{
    vierkant::physics_component_t cmp = {.shape = collision::box_t{.half_extents = glm::vec3(.5f)},
                                         .mass = 1.f,
                                         .linear_velocity = {1.f, 2.f, 3.f},
                                         .angular_velocity = {4.f, 5.f, 6.f}};

    auto write = [](const vierkant::physics_component_t &in) {
        std::stringstream ss;
        {
            cereal::JSONOutputArchive archive(ss);
            archive(cereal::make_nvp("cmp", in));
        }
        return ss.str();
    };
    auto read = [](const std::string &json) {
        std::stringstream ss(json);
        vierkant::physics_component_t out = {};
        cereal::JSONInputArchive archive(ss);
        archive(cereal::make_nvp("cmp", out));
        return out;
    };

    const std::string json = write(cmp);
    auto loaded = read(json);
    EXPECT_EQ(loaded.linear_velocity, cmp.linear_velocity);
    EXPECT_EQ(loaded.angular_velocity, cmp.angular_velocity);

    // a file written before the velocity-fields loads with zero
    CEREAL_RAPIDJSON_NAMESPACE::Document doc;
    doc.Parse(json.c_str());
    ASSERT_TRUE(doc["cmp"].RemoveMember("linear_velocity"));
    ASSERT_TRUE(doc["cmp"].RemoveMember("angular_velocity"));
    CEREAL_RAPIDJSON_NAMESPACE::StringBuffer buffer;
    CEREAL_RAPIDJSON_NAMESPACE::Writer<CEREAL_RAPIDJSON_NAMESPACE::StringBuffer> writer(buffer);
    doc.Accept(writer);

    loaded = read(buffer.GetString());
    EXPECT_EQ(loaded.linear_velocity, glm::vec3(0.f));
    EXPECT_EQ(loaded.angular_velocity, glm::vec3(0.f));
    EXPECT_EQ(loaded.mass, cmp.mass);
}

TEST(PhysicsContext, optional_serialization)
{
    // empty optionals are absent, present ones are unwrapped
    auto write = [](const auto &in) {
        std::stringstream ss;
        {
            cereal::JSONOutputArchive archive(ss);
            archive(cereal::make_nvp("cmp", in));
        }
        return ss.str();
    };
    auto read = [](const std::string &json, auto &out) {
        std::stringstream ss(json);
        cereal::JSONInputArchive archive(ss);
        archive(cereal::make_nvp("cmp", out));
    };
    auto parse = [](const std::string &json) {
        auto doc = std::make_unique<CEREAL_RAPIDJSON_NAMESPACE::Document>();
        doc->Parse(json.c_str());
        return doc;
    };

    vierkant::physics_component_t phys = {.shape = collision::mesh_t{}, .mass = 1.f};
    std::string json = write(phys);
    EXPECT_EQ(json.find("nullopt"), std::string::npos) << json;
    EXPECT_FALSE((*parse(json))["cmp"].HasMember("shape_transform"));

    phys.shape = collision::mesh_t{.entry_indices = std::unordered_set<uint32_t>{1, 2}};
    phys.shape_transform = vierkant::transform_t{.translation = {1.f, 2.f, 3.f}};
    json = write(phys);
    EXPECT_EQ(json.find("nullopt"), std::string::npos) << json;
    EXPECT_TRUE((*parse(json))["cmp"]["shape_transform"].HasMember("translation"));
    vierkant::physics_component_t phys_loaded = {};
    read(json, phys_loaded);
    EXPECT_EQ(std::get<collision::mesh_t>(phys_loaded.shape), std::get<collision::mesh_t>(phys.shape));
    EXPECT_EQ(phys_loaded.shape_transform, phys.shape_transform);

    // a missing key loads as empty
    phys.shape_transform = {};
    read(write(phys), phys_loaded);
    EXPECT_FALSE(phys_loaded.shape_transform);

    vierkant::emitter_component_t emitter = {.speed = glm::vec2(1.f, 2.f)};
    json = write(emitter);
    EXPECT_EQ(json.find("nullopt"), std::string::npos) << json;
    EXPECT_FALSE((*parse(json))["cmp"].HasMember("lifetime"));
    EXPECT_TRUE((*parse(json))["cmp"]["speed"].HasMember("x"));

    vierkant::texture_data_t tex = {.texture_transform = glm::mat4(2.f)};
    json = write(tex);
    EXPECT_EQ(json.find("nullopt"), std::string::npos) << json;
    vierkant::texture_data_t tex_loaded = {};
    read(json, tex_loaded);
    EXPECT_EQ(tex_loaded.texture_transform, tex.texture_transform);
    tex.texture_transform = {};
    EXPECT_EQ(write(tex).find("nullopt"), std::string::npos);
}

TEST(PhysicsContext, mode_on_disabled_object)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);
    auto &context = scene->physics_context();

    auto create_box = [&] {
        auto box = object_store->create_object();
        box->set_transform({});
        box->enabled = false;
        box->add_component<vierkant::physics_component_t>(
                {.shape = collision::box_t{.half_extents = glm::vec3(.5f)}, .mass = 1.f});
        scene->add_object(box);
        scene->update(0.0);
        return box;
    };

    // REMOVE takes effect while disabled
    auto box = create_box();
    box->get_component<vierkant::physics_component_t>().mode = vierkant::physics_component_t::REMOVE;
    scene->update(0.0);
    EXPECT_FALSE(box->has_component<vierkant::physics_component_t>());

    // UPDATE while disabled creates no body, enabling does
    box = create_box();
    box->get_component<vierkant::physics_component_t>().mode = vierkant::physics_component_t::UPDATE;
    scene->update(0.0);
    EXPECT_FALSE(context.contains(box->id()));
    EXPECT_EQ(box->get_component<vierkant::physics_component_t>().mode, vierkant::physics_component_t::INACTIVE);
    box->enabled = true;
    scene->update(0.0);
    EXPECT_TRUE(context.contains(box->id()));
}

TEST(PhysicsContext, curve_path)
{
    auto glm_cast = [](const JPH::Vec3 &v) { return glm::vec3(v.GetX(), v.GetY(), v.GetZ()); };

    for(bool closed: {false, true})
    {
        vierkant::curve_t curve = {.closed = closed};
        for(const auto &p:
            {glm::vec3(0.f), glm::vec3(2.f, 0.f, 0.f), glm::vec3(3.f, 1.f, -2.f), glm::vec3(0.f, 3.f, -4.f)})
        {
            curve.points.push_back({.position = p});
        }
        const auto baked = vierkant::bake_curve(curve);
        const float length = vierkant::curve_length(baked);

        vierkant::CurvePath path(baked);
        EXPECT_EQ(path.IsLooping(), closed);
        EXPECT_EQ(path.GetPathMaxFraction(), length);

        constexpr uint32_t num_steps = 100;
        for(uint32_t i = 0; i <= num_steps; ++i)
        {
            // the fraction is the distance along the curve
            const float d = length * static_cast<float>(i) / num_steps;
            const auto s = vierkant::sample_curve(baked, d);
            JPH::Vec3 position, tangent, normal, binormal;
            path.GetPointOnPath(d, position, tangent, normal, binormal);
            EXPECT_EQ(glm_cast(position), s.position);
            EXPECT_EQ(glm_cast(tangent), s.tangent);
            EXPECT_EQ(glm_cast(normal), s.normal);

            // orthonormal, in Jolt's order: normal x tangent = binormal
            EXPECT_TRUE(tangent.IsNormalized(1.e-5f));
            EXPECT_TRUE(normal.IsNormalized(1.e-5f));
            EXPECT_TRUE(binormal.IsNormalized(1.e-5f));
            EXPECT_NEAR(tangent.Dot(normal), 0.f, 1.e-5f);
            EXPECT_TRUE(normal.Cross(tangent).IsClose(binormal, 1.e-10f));
            EXPECT_TRUE(tangent.Cross(binormal).IsClose(normal, 1.e-10f));

            EXPECT_EQ(path.GetClosestPoint(position, 0.f), vierkant::closest_distance(baked, s.position));
        }
    }
}

namespace
{

//! a curve in world-space: auto-handles resolved in local space, then the full transform
vierkant::baked_curve_t world_curve(vierkant::curve_t curve, const vierkant::transform_t &t)
{
    const auto handles = vierkant::curve_handles(curve);
    for(size_t i = 0; i < curve.points.size(); ++i)
    {
        auto &p = curve.points[i];
        p.position = t.translation + t.rotation * (t.scale * p.position);
        p.in_handle = t.rotation * (t.scale * handles[i].first);
        p.out_handle = t.rotation * (t.scale * handles[i].second);
        p.auto_handles = false;
    }
    return vierkant::bake_curve(curve);
}

//! marks a path-constraint that uses a path on the sliding sphere itself
const auto sphere_path_id = vierkant::ObjectId::from_name("sphere");

struct path_run_t
{
    //! distance of the body to the path
    float off_path = 0.f;

    //! distance along the path
    float along = 0.f;

    //! speed of the body, at each second
    std::vector<float> speeds;

    //! a constraint was made
    bool constrained = false;

    //! center of the sphere at the end
    glm::vec3 center = {};

    //! rotation of the body at the end, and the frame of the path there and at the start
    glm::quat rotation = {};
    glm::quat frame_end = {}, frame_start = {};
};

//! frame of a curve as jolt has it: columns tangent, binormal, normal
glm::quat curve_frame(const vierkant::baked_curve_t &baked, float distance)
{
    const auto s = vierkant::sample_curve(baked, distance);
    return glm::quat_cast(glm::mat3(s.tangent, glm::cross(s.normal, s.tangent), s.normal));
}

//! a sphere with a path-constraint starts at 'start' along the path, plus an offset.
//! the path-object is turned and scaled. off_path and along are measured at the point of the constraint
path_run_t run_on_path(const std::vector<glm::vec3> &points, constraint::path_t path_constraint, bool path_body,
                       uint32_t seconds, float start = 0.f, const glm::vec3 &offset = {})
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);

    const vierkant::transform_t path_transform = {.translation = {1.f, 4.f, -2.f},
                                                  .rotation = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0, 1, 0)),
                                                  .scale = {2.f, 1.f, 1.f}};
    vierkant::curve_t curve;
    for(const auto &p: points) { curve.points.push_back({.position = p}); }
    const auto baked = world_curve(curve, path_transform);

    auto path = object_store->create_object();
    path->set_transform(path_transform);
    path->add_component<vierkant::path_component_t>({.curve = curve});
    const auto path_id = path->add_component<vierkant::id_component_t>().id;

    // a rail on a body: a static sensor, so the sphere does not touch it
    if(path_body)
    {
        path->add_component<vierkant::physics_component_t>(
                {.shape = collision::box_t{.half_extents = glm::vec3(.1f)}, .sensor = true});
    }

    auto sphere = object_store->create_object();
    sphere->set_transform({.translation = vierkant::sample_curve(baked, start).position + offset});
    sphere->add_component<vierkant::physics_component_t>(
            {.shape = collision::sphere_t{.radius = .2f}, .mass = 1.f, .linear_damping = 0.f});
    const auto sphere_id = sphere->add_component<vierkant::id_component_t>().id;

    if(!path_constraint.path) { path_constraint.path = path_id; }
    else if(path_constraint.path == sphere_path_id)
    {
        path_constraint.path = sphere_id;
        sphere->add_component<vierkant::path_component_t>({.curve = curve});
    }
    vierkant::constraint_component_t constraint_cmp = {};
    constraint_cmp.body_constraints = {{path_constraint, sphere_id, {}}};
    sphere->add_component(constraint_cmp);

    scene->add_object(path);
    scene->add_object(sphere);

    path_run_t ret;
    for(uint32_t s = 0; s < seconds; ++s)
    {
        for(uint32_t i = 0; i < 60; ++i) { scene->update(1.0 / 60.0); }
        ret.speeds.push_back(glm::length(scene->physics_context().body_interface().velocity(sphere->id())));
    }

    const auto &transform = sphere->global_transform();
    ret.center = transform.translation;
    const glm::vec3 position = transform.translation + transform.rotation * path_constraint.point;
    ret.along = vierkant::closest_distance(baked, position);
    ret.off_path = glm::length(vierkant::sample_curve(baked, ret.along).position - position);
    ret.rotation = transform.rotation;

    // build the constraints again, to see if one is made
    ret.constrained = scene->physics_context().add_constraints(
            sphere->id(), constraint_cmp, [&scene](const vierkant::ObjectId &id) -> std::optional<uint32_t> {
                auto *obj = scene->object_by_id(id);
                return obj ? std::optional(obj->id()) : std::nullopt;
            });
    ret.frame_start = curve_frame(baked, start);
    ret.frame_end = curve_frame(baked, ret.along);
    return ret;
}

}// namespace

TEST(PhysicsContext, path_constraint_slides)
{
    // downhill, with a turn
    const std::vector<glm::vec3> points = {{0.f, 0.f, 0.f}, {1.f, -.5f, 0.f}, {2.f, -1.5f, .5f}, {3.f, -2.f, 0.f}};

    // the path fixed to the world, and to a body
    for(bool path_body: {false, true})
    {
        const auto run = run_on_path(points, {}, path_body, 1);
        EXPECT_TRUE(run.constrained);
        EXPECT_LT(run.off_path, .02f) << "path_body: " << path_body;
        EXPECT_GT(run.along, 1.f) << "path_body: " << path_body;
    }

    // no constraint, the sphere falls: a path that does not resolve, a path of length 0,
    // and a path on the sliding object itself
    for(const auto &run:
        {run_on_path(points, {.path = vierkant::ObjectId::random()}, false, 1),
         run_on_path({{0.f, 0.f, 0.f}}, {}, false, 1), run_on_path(points, {.path = sphere_path_id}, false, 1)})
    {
        EXPECT_FALSE(run.constrained);
        EXPECT_GT(run.off_path, 1.f);
    }
}

TEST(PhysicsContext, path_constraint_motor)
{
    // level, with turns. gravity does not move the sphere along it
    const std::vector<glm::vec3> points = {{0.f, 0.f, 0.f}, {2.f, 0.f, -1.f}, {4.f, 0.f, 1.f}, {6.f, 0.f, 0.f}};

    // a velocity-motor moves at its speed, also through the turns
    constraint::path_t path_constraint = {};
    path_constraint.motor.state = constraint::MotorState::Velocity;
    path_constraint.motor.target_velocity = 2.f;
    const auto run = run_on_path(points, path_constraint, false, 3);
    EXPECT_LT(run.off_path, .02f);
    EXPECT_NEAR(run.along, 6.f, .1f);
    for(float speed: run.speeds) { EXPECT_NEAR(speed, 2.f, .05f); }

    // control: without the motor it stays, also where it starts in the middle
    for(float start: {0.f, 3.f})
    {
        const auto still = run_on_path(points, {}, false, 3, start);
        EXPECT_LT(still.off_path, .02f);
        EXPECT_NEAR(still.along, start, .05f);
    }
}

TEST(PhysicsContext, path_constraint_rotation)
{
    const std::vector<glm::vec3> points = {{0.f, 0.f, 0.f}, {2.f, 0.f, -1.f}, {4.f, .5f, 1.f}, {6.f, 0.f, 0.f}};
    constraint::path_t path_constraint = {};
    path_constraint.motor.state = constraint::MotorState::Velocity;
    path_constraint.motor.target_velocity = 2.f;

    // angle between two rotations
    auto angle = [](const glm::quat &a, const glm::quat &b) { return glm::angle(glm::inverse(a) * b); };

    // the sphere turns with the frame of the path
    path_constraint.rotation = constraint::PathRotation::ConstrainToPath;
    const auto run = run_on_path(points, path_constraint, false, 2, 1.f);
    const glm::quat expected = run.frame_end * glm::inverse(run.frame_start);
    EXPECT_GT(angle(run.frame_start, run.frame_end), .5f);
    EXPECT_LT(angle(run.rotation, expected), .02f);

    // control: free, it does not turn
    path_constraint.rotation = constraint::PathRotation::Free;
    const auto free = run_on_path(points, path_constraint, false, 2, 1.f);
    EXPECT_LT(angle(free.rotation, glm::quat(1.f, 0.f, 0.f, 0.f)), .02f);
}

TEST(PhysicsContext, path_constraint_serialization)
{
    constraint::path_t path_constraint = {.path = vierkant::ObjectId::random(),
                                          .point = {1.f, 2.f, 3.f},
                                          .rotation = constraint::PathRotation::ConstrainToPath,
                                          .max_friction_force = 3.f};
    path_constraint.motor.state = constraint::MotorState::Position;
    path_constraint.motor.target_position = 1.5f;

    vierkant::constraint_component_t cmp = {};
    cmp.body_constraints = {{path_constraint, vierkant::ObjectId::random(), {}}};

    std::stringstream ss;
    {
        cereal::JSONOutputArchive archive(ss);
        archive(cereal::make_nvp("cmp", cmp));
    }
    vierkant::constraint_component_t loaded = {};
    {
        cereal::JSONInputArchive archive(ss);
        archive(cereal::make_nvp("cmp", loaded));
    }
    ASSERT_EQ(loaded.body_constraints.size(), 1);
    EXPECT_EQ(loaded.body_constraints[0].constraint, cmp.body_constraints[0].constraint);
    EXPECT_EQ(loaded.body_constraints[0].body_id1, cmp.body_constraints[0].body_id1);

    // a file written without the point loads with zero
    CEREAL_RAPIDJSON_NAMESPACE::Document doc;
    doc.Parse(ss.str().c_str());
    auto &path_json = doc["cmp"]["body_constraints"][0]["constraint"]["data"];
    ASSERT_TRUE(path_json.RemoveMember("point"));
    CEREAL_RAPIDJSON_NAMESPACE::StringBuffer buffer;
    CEREAL_RAPIDJSON_NAMESPACE::Writer<CEREAL_RAPIDJSON_NAMESPACE::StringBuffer> writer(buffer);
    doc.Accept(writer);

    std::stringstream old_ss(buffer.GetString());
    vierkant::constraint_component_t old_loaded = {};
    {
        cereal::JSONInputArchive archive(old_ss);
        archive(cereal::make_nvp("cmp", old_loaded));
    }
    EXPECT_EQ(std::get<constraint::path_t>(old_loaded.body_constraints[0].constraint).point, glm::vec3(0.f));
}

TEST(PhysicsContext, hinge_limits_serialization)
{
    auto write = [](const vierkant::constraint::hinge_t &in) {
        std::stringstream ss;
        {
            cereal::JSONOutputArchive archive(ss);
            archive(cereal::make_nvp("hinge", in));
        }
        return ss.str();
    };
    auto read = [](const std::string &json) {
        std::stringstream ss(json);
        vierkant::constraint::hinge_t out = {};
        cereal::JSONInputArchive archive(ss);
        archive(cereal::make_nvp("hinge", out));
        return out;
    };
    const std::string json = write({.limits_min = -.5f, .limits_max = 1.f});
    EXPECT_EQ(read(json).limits_min, -.5f);
    EXPECT_EQ(read(json).limits_max, 1.f);

    // a file written without limits_max loads with the default
    CEREAL_RAPIDJSON_NAMESPACE::Document doc;
    doc.Parse(json.c_str());
    ASSERT_TRUE(doc["hinge"].RemoveMember("limits_max"));
    CEREAL_RAPIDJSON_NAMESPACE::StringBuffer buffer;
    CEREAL_RAPIDJSON_NAMESPACE::Writer<CEREAL_RAPIDJSON_NAMESPACE::StringBuffer> writer(buffer);
    doc.Accept(writer);
    EXPECT_EQ(read(buffer.GetString()).limits_max, vierkant::constraint::hinge_t{}.limits_max);
}

TEST(PhysicsContext, cone_twist_axes)
{
    // a box on a cone-constraint to the world: its x-axis must turn into the world's y-axis
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);

    auto box = object_store->create_object();
    box->set_transform({.translation = {0.f, 2.f, 0.f}});
    box->add_component<vierkant::physics_component_t>(
            {.shape = collision::box_t{.half_extents = glm::vec3(.25f)}, .mass = 1.f});
    const auto box_id = box->add_component<vierkant::id_component_t>().id;

    vierkant::constraint_component_t constraint_cmp = {};
    constraint_cmp.body_constraints = {{constraint::cone_t{.point1 = {0.f, 0.f, 0.f},
                                                           .twist_axis1 = {1.f, 0.f, 0.f},
                                                           .point2 = {0.f, 2.f, 0.f},
                                                           .twist_axis2 = {0.f, 1.f, 0.f},
                                                           .half_cone_angle = .05f},
                                        box_id,
                                        {}}};
    box->add_component(constraint_cmp);
    scene->add_object(box);

    for(uint32_t i = 0; i < 120; ++i) { scene->update(1.0 / 60.0); }
    const glm::vec3 x_axis = box->global_transform().rotation * glm::vec3(1.f, 0.f, 0.f);
    EXPECT_LT(std::acos(std::clamp(glm::dot(x_axis, glm::vec3(0.f, 1.f, 0.f)), -1.f, 1.f)), .15f);
}

TEST(PhysicsContext, path_constraint_rebuild)
{
    std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
    auto scene = vierkant::PhysicsScene::create(object_store);

    // a level path, fixed to the world, and a sphere that rests 2 m along it
    vierkant::transform_t path_transform = {.translation = {1.f, 4.f, -2.f}, .scale = {2.f, 1.f, 1.f}};
    vierkant::curve_t curve;
    for(const auto &p: {glm::vec3(0.f), glm::vec3(2.f, 0.f, -1.f), glm::vec3(4.f, 0.f, 1.f), glm::vec3(6.f, 0.f, 0.f)})
    {
        curve.points.push_back({.position = p});
    }

    auto path = object_store->create_object();
    path->set_transform(path_transform);
    path->add_component<vierkant::path_component_t>({.curve = curve});
    const auto path_id = path->add_component<vierkant::id_component_t>().id;

    auto sphere = object_store->create_object();
    sphere->set_transform({.translation = vierkant::sample_curve(world_curve(curve, path_transform), 2.f).position});
    sphere->add_component<vierkant::physics_component_t>(
            {.shape = collision::sphere_t{.radius = .2f}, .mass = 1.f, .linear_damping = 0.f});
    const auto sphere_id = sphere->add_component<vierkant::id_component_t>().id;
    vierkant::constraint_component_t constraint_cmp = {};
    constraint_cmp.body_constraints = {{constraint::path_t{.path = path_id}, sphere_id, {}}};
    sphere->add_component(constraint_cmp);

    scene->add_object(path);
    scene->add_object(sphere);

    // the sphere on the current path: distance off it, and distance along it
    auto on_path = [&]() {
        for(uint32_t i = 0; i < 30; ++i) { scene->update(1.0 / 60.0); }
        const auto baked =
                world_curve(path->get_component<vierkant::path_component_t>().curve, path->global_transform());
        const glm::vec3 position = sphere->global_transform().translation;
        const float along = vierkant::closest_distance(baked, position);
        return std::make_pair(glm::length(vierkant::sample_curve(baked, along).position - position), along);
    };
    auto [off_path, along] = on_path();
    EXPECT_LT(off_path, .02f);
    EXPECT_NEAR(along, 2.f, .02f);

    // a curve edit: the sphere moves with the path
    for(auto &p: path->get_component<vierkant::path_component_t>().curve.points) { p.position.y += 1.f; }
    std::tie(off_path, along) = on_path();
    EXPECT_LT(off_path, .02f);
    EXPECT_NEAR(along, 2.f, .02f);

    // the path-object moves and turns: the sphere moves and turns with it
    path_transform.translation += glm::vec3(0.f, 0.f, 3.f);
    path_transform.rotation = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.f, 1.f, 0.f));
    path->set_transform(path_transform);
    std::tie(off_path, along) = on_path();
    EXPECT_LT(off_path, .02f);
    EXPECT_NEAR(along, 2.f, .02f);
    EXPECT_LT(glm::angle(glm::inverse(sphere->global_transform().rotation) * path_transform.rotation), .02f);

    // the path is gone: no constraint, the sphere falls
    const float height = sphere->global_transform().translation.y;
    path->remove_component<vierkant::path_component_t>();
    for(uint32_t i = 0; i < 30; ++i) { scene->update(1.0 / 60.0); }
    EXPECT_LT(sphere->global_transform().translation.y, height - .5f);
}

TEST(PhysicsContext, path_constraint_moving_path)
{
    // a level path, on a body or fixed to the world. returns if moving the path-object asks for a rebuild,
    // and the distance of the sphere to the moved path
    auto move_path = [](bool path_body) {
        std::shared_ptr<vierkant::ObjectStore> object_store = vierkant::create_object_store();
        auto scene = vierkant::PhysicsScene::create(object_store);

        vierkant::transform_t path_transform = {.translation = {1.f, 4.f, -2.f}};
        vierkant::curve_t curve = {.points = {{.position = {0.f, 0.f, 0.f}}, {.position = {6.f, 0.f, 0.f}}}};

        auto path = object_store->create_object();
        path->set_transform(path_transform);
        path->add_component<vierkant::path_component_t>({.curve = curve});
        const auto path_id = path->add_component<vierkant::id_component_t>().id;
        if(path_body)
        {
            path->add_component<vierkant::physics_component_t>(
                    {.shape = collision::box_t{.half_extents = glm::vec3(.1f)}, .sensor = true});
        }

        auto sphere = object_store->create_object();
        sphere->set_transform({.translation = path_transform.translation + glm::vec3(2.f, 0.f, 0.f)});
        sphere->add_component<vierkant::physics_component_t>(
                {.shape = collision::sphere_t{.radius = .2f}, .mass = 1.f});
        const auto sphere_id = sphere->add_component<vierkant::id_component_t>().id;
        vierkant::constraint_component_t constraint_cmp = {};
        constraint_cmp.body_constraints = {{constraint::path_t{.path = path_id}, sphere_id, {}}};
        sphere->add_component(constraint_cmp);

        scene->add_object(path);
        scene->add_object(sphere);
        for(uint32_t i = 0; i < 10; ++i) { scene->update(1.0 / 60.0); }

        path_transform.translation.z += .5f;
        path->set_transform(path_transform);
        const bool rebuild = scene->physics_context().dirty_contraint_objects().contains(sphere->id());

        for(uint32_t i = 0; i < 60; ++i) { scene->update(1.0 / 60.0); }
        const auto baked = world_curve(curve, path->global_transform());
        const glm::vec3 position = sphere->global_transform().translation;
        const float off_path = glm::length(
                vierkant::sample_curve(baked, vierkant::closest_distance(baked, position)).position - position);
        return std::make_pair(rebuild, off_path);
    };

    // on a body: jolt carries the path, no rebuild
    auto [rebuild, off_path] = move_path(true);
    EXPECT_FALSE(rebuild);
    EXPECT_LT(off_path, .02f);

    // fixed to the world: a rebuild
    std::tie(rebuild, off_path) = move_path(false);
    EXPECT_TRUE(rebuild);
    EXPECT_LT(off_path, .02f);
}

TEST(PhysicsContext, path_constraint_snap)
{
    const std::vector<glm::vec3> points = {{0.f, 0.f, 0.f}, {2.f, 0.f, -1.f}, {4.f, 0.f, 1.f}, {6.f, 0.f, 0.f}};

    // a sphere placed off the path moves onto it, and does not hang from it
    const auto run = run_on_path(points, {}, false, 1, 2.f, {0.f, -1.f, .5f});
    EXPECT_TRUE(run.constrained);
    EXPECT_LT(run.off_path, .02f);

    // a point below the center rides on the path. the frame keeps the sphere above it
    constraint::path_t path_constraint = {.point = {0.f, -.5f, 0.f},
                                          .rotation = constraint::PathRotation::ConstrainToPath};
    const auto above = run_on_path(points, path_constraint, false, 1, 2.f, {0.f, 1.f, 0.f});
    EXPECT_LT(above.off_path, .02f);
    const glm::vec3 point = above.center + above.rotation * path_constraint.point;
    EXPECT_NEAR(above.center.y - point.y, .5f, .02f);
}
