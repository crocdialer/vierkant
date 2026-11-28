#pragma once

//! test-only draw code, see test_components.hpp

#define VIERKANT_TEST_EXTRA_COMPONENTS_UI

#include <imgui.h>
#include <vierkant/serializable_components.hpp>

namespace test_app
{
//! calls to the draw function below
inline int num_health_ui_calls = 0;

inline void draw_component_ui(health_component_t &health)
{
    ++num_health_ui_calls;
    ImGui::InputFloat("value", &health.value);
}
}// namespace test_app
