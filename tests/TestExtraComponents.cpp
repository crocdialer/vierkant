#include <gtest/gtest.h>
#include <vierkant/Scene.hpp>

#include <cereal/archives/json.hpp>
#include <serialization/component_list_json.hpp>

using namespace vierkant;

TEST(ExtraComponents, save_load)
{
#ifndef VIERKANT_TEST_EXTRA_COMPONENTS
    GTEST_SKIP() << "needs VIERKANT_EXTRA_COMPONENTS_HEADER=tests/extra_components/test_components.hpp";
#else
    using test_app::health_component_t;

    component_list_t list;
    list.entries = {physics_component_t{.mass = 2.f}, health_component_t{.value = 42.f}};

    std::stringstream ss;
    {
        cereal::JSONOutputArchive archive(ss);
        archive(cereal::make_nvp("cmp", list));
    }
    CEREAL_RAPIDJSON_NAMESPACE::Document doc;
    doc.Parse(ss.str().c_str());
    ASSERT_TRUE(doc["cmp"].HasMember("test_health"));
    EXPECT_EQ(doc["cmp"]["test_health"]["value"].GetFloat(), 42.f);

    component_list_t loaded;
    {
        cereal::JSONInputArchive archive(ss);
        archive(cereal::make_nvp("cmp", loaded));
    }
    ASSERT_EQ(loaded.entries.size(), 2);
    EXPECT_EQ(std::get<physics_component_t>(loaded.entries[0]).mass, 2.f);
    EXPECT_EQ(std::get<health_component_t>(loaded.entries[1]).value, 42.f);

    // the default hooks apply
    auto scene = vierkant::Scene::create();
    auto obj = scene->create_object();
    EXPECT_TRUE(component_addable<health_component_t>);
    EXPECT_FALSE(component_exists<health_component_t>(*obj));
    component_add<health_component_t>(*obj);
    EXPECT_TRUE(component_exists<health_component_t>(*obj));
#endif
}
