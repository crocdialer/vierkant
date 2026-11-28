#pragma once

//! test-only app component, for a build configured with
//! -DVIERKANT_EXTRA_COMPONENTS_HEADER=<this file>
//! -DVIERKANT_EXTRA_COMPONENTS_SERIALIZATION_HEADER=<test_components_cereal.hpp>
//! -DVIERKANT_EXTRA_COMPONENTS_UI_HEADER=<test_components_ui.hpp>

#define VIERKANT_TEST_EXTRA_COMPONENTS

namespace test_app
{
struct health_component_t
{
    VIERKANT_ENABLE_AS_COMPONENT();
    float value = 100.f;
};

//! has no draw_component_ui()
struct tag_component_t
{
    VIERKANT_ENABLE_AS_COMPONENT();
    int value = 0;
};
}// namespace test_app

namespace vierkant
{
template<>
struct component_traits<test_app::health_component_t>
{
    static constexpr char id[] = "test_health";
};

template<>
struct component_traits<test_app::tag_component_t>
{
    static constexpr char id[] = "test_tag";
};

using extra_components_t = type_list<test_app::health_component_t, test_app::tag_component_t>;
}// namespace vierkant
