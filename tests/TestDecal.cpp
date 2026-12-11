#include <gtest/gtest.h>

#include <vierkant/culling.hpp>
#include <vierkant/decal.hpp>

#include <glm/gtc/epsilon.hpp>

using namespace vierkant;

namespace
{

glm::vec3 to_box(const decal_t &decal, const glm::vec3 &p)
{
    const glm::vec4 p4(p, 1.f);
    return {glm::dot(decal.world_to_box[0], p4), glm::dot(decal.world_to_box[1], p4),
            glm::dot(decal.world_to_box[2], p4)};
}

void expect_near(const glm::vec3 &lhs, const glm::vec3 &rhs)
{ EXPECT_TRUE(glm::all(glm::epsilonEqual(lhs, rhs, 1.e-5f))) << lhs.x << ", " << lhs.y << ", " << lhs.z; }

}// namespace

TEST(Decal, convert_box_transform)
{
    transform_t t;
    t.translation = {1.f, 2.f, 3.f};
    t.rotation = glm::angleAxis(glm::radians(30.f), glm::normalize(glm::vec3(1.f, 2.f, 3.f)));
    t.scale = {2.f, .5f, 4.f};

    const auto decal = convert_decal({}, {}, t);

    // the object's unit-box maps to [-1, 1]^3, each axis on its own
    expect_near(to_box(decal, t.translation), glm::vec3(0.f));
    for(const auto &q: {glm::vec3(1.f, 1.f, 1.f), glm::vec3(-1.f, .5f, 0.f), glm::vec3(0.f, -1.f, .25f)})
    {
        expect_near(to_box(decal, t * q), q);
    }
}

TEST(Decal, convert_material)
{
    material_t material;
    material.base_color = {.1f, .2f, .3f, .4f};
    material.emission = {1.f, 2.f, 3.f};
    material.emissive_strength = 2.f;
    material.roughness = .25f;
    material.metalness = .75f;
    material.occlusion = .5f;

    decal_component_t cmp;
    cmp.channels = static_cast<uint32_t>(TextureType::Normal) | static_cast<uint32_t>(TextureType::Displacement);
    cmp.albedo_mix = .6f;
    cmp.normal_fade = .7f;
    cmp.upper_fade = .8f;
    cmp.lower_fade = .9f;

    const auto decal = convert_decal(cmp, material, {});
    EXPECT_EQ(decal.base_color, material.base_color);
    EXPECT_EQ(decal.emission, material.emission);
    EXPECT_EQ(decal.emissive_strength, 2.f);
    EXPECT_EQ(decal.roughness, .25f);
    EXPECT_EQ(decal.metalness, .75f);
    EXPECT_EQ(decal.occlusion, .5f);
    EXPECT_EQ(decal.albedo_mix, .6f);
    EXPECT_EQ(decal.normal_fade, .7f);
    EXPECT_EQ(decal.upper_fade, .8f);
    EXPECT_EQ(decal.lower_fade, .9f);

    // channels outside the decal-set are dropped
    EXPECT_EQ(decal.channels, static_cast<uint32_t>(TextureType::Normal));

    // renderers resolve the texture-indices
    EXPECT_EQ(decal.base_color_index, 0);
    EXPECT_EQ(decal.normal_index, 0);
    EXPECT_EQ(decal.ao_rough_metal_index, 0);
    EXPECT_EQ(decal.emission_index, 0);
}

TEST(Decal, gather_order)
{
    auto scene = Scene::create();
    material_t material;
    material.id = MaterialId::random();
    material.roughness = .5f;
    scene->asset_provider()->add_material(material);

    // x-translation tags each decal
    auto add_decal = [&](float tag, int32_t sort_order, float scale, MaterialId material_id) {
        auto obj = scene->create_object();
        obj->set_transform({.translation = {tag, 0.f, 0.f}, .scale = glm::vec3(scale)});
        obj->add_component<decal_component_t>({.material = material_id, .sort_order = sort_order});
        scene->add_object(obj);
        return obj;
    };
    add_decal(1.f, 0, 2.f, material.id);
    add_decal(2.f, 1, 4.f, material.id);
    add_decal(3.f, 0, 1.f, material.id);
    add_decal(4.f, -1, 1.f, material.id);

    // skipped: no material, disabled, other layer
    add_decal(5.f, 9, 1.f, MaterialId::random());
    add_decal(6.f, 9, 1.f, material.id)->enabled = false;
    add_decal(7.f, 9, 1.f, material.id)->layers = LAYER_EDITOR;

    const auto decals = gather_decals(scene, LAYER_DEFAULT);
    std::vector<float> tags;
    for(const auto &[decal, material_id, aabb]: decals)
    {
        EXPECT_EQ(material_id, material.id);
        EXPECT_EQ(decal.roughness, .5f);

        // the box center maps to 0, so the tag is -world_to_box.w / x-scale
        const float tag = -decal.world_to_box[0].w / decal.world_to_box[0].x;
        tags.push_back(tag);

        // the world-box is the unit-box, scaled and moved
        const float scale = 1.f / decal.world_to_box[0].x;
        expect_near(aabb.center(), glm::vec3(tag, 0.f, 0.f));
        expect_near(aabb.half_extents(), glm::vec3(scale));
    }

    // higher sort_order first, then the smaller box
    EXPECT_EQ(tags, (std::vector<float>{2.f, 3.f, 1.f, 4.f}));
}
