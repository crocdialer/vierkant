#include <gtest/gtest.h>
#include <vierkant/Scene.hpp>

#include <cereal/archives/json.hpp>
#include <serialization/component_list_json.hpp>
#include <vierkant/scene_data.hpp>

#ifdef VIERKANT_EXTRA_COMPONENTS_UI_HEADER
#include VIERKANT_EXTRA_COMPONENTS_UI_HEADER
#endif

#ifdef VIERKANT_TEST_EXTRA_COMPONENTS_UI
#include <backends/imgui_impl_null.cpp>
#include <backends/imgui_impl_null.h>
#include <vierkant/imgui/imgui_util.h>
#endif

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

TEST(ExtraComponents, scene_round_trip)
{
#ifndef VIERKANT_TEST_EXTRA_COMPONENTS
    GTEST_SKIP() << "needs VIERKANT_EXTRA_COMPONENTS_HEADER=tests/extra_components/test_components.hpp";
#else
    auto scene = vierkant::Scene::create();
    auto obj = scene->create_object();
    obj->add_component<test_app::health_component_t>({.value = 7.f});
    scene->add_object(obj);

    std::stringstream ss;
    save_scene_data(ss, create_scene_data(*scene->root()));
    auto loaded = load_scene_data(ss);
    ASSERT_TRUE(loaded);

    const std::unordered_map<MeshId, MeshPtr> no_meshes;
    auto built = create_scene_objects(*scene, {{SceneId::random(), &*loaded, &no_meshes}});
    ASSERT_EQ(built[0].objects.size(), 1);
    EXPECT_EQ(built[0].objects[0]->get_component<test_app::health_component_t>().value, 7.f);
#endif
}

TEST(ExtraComponents, inspector)
{
#ifndef VIERKANT_TEST_EXTRA_COMPONENTS_UI
    GTEST_SKIP() << "needs VIERKANT_EXTRA_COMPONENTS_UI_HEADER=tests/extra_components/test_components_ui.hpp";
#else
    auto scene = vierkant::Scene::create();
    auto obj = scene->create_object();
    scene->add_object(obj);
    obj->add_component<test_app::health_component_t>();
    obj->add_component<test_app::tag_component_t>();
    std::set<Object3DPtr> selection = {obj};
    Object3DPtr camera;

    // headless imgui, no input and no output
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui_ImplNullPlatform_Init();
    ImGui_ImplNullRender_Init();

    auto draw_frame = [&] {
        ImGui_ImplNullPlatform_NewFrame();
        ImGui_ImplNullRender_NewFrame();
        ImGui::NewFrame();
        ImGui::Begin("inspector");
        vierkant::gui::draw_scene_ui(scene, camera, &selection);
        ImGui::End();
        ImGui::Render();
    };

    test_app::num_health_ui_calls = 0;
    draw_frame();
    EXPECT_EQ(test_app::num_health_ui_calls, 1);

    obj->remove_component<test_app::health_component_t>();
    draw_frame();
    EXPECT_EQ(test_app::num_health_ui_calls, 1);

    ImGui_ImplNullRender_Shutdown();
    ImGui_ImplNullPlatform_Shutdown();
    ImGui::DestroyContext();
#endif
}
