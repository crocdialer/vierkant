#include <gtest/gtest.h>

#include <glm/gtc/constants.hpp>

#include <vierkant/imgui/view_gizmo.h>

#include "imgui.h"

namespace
{

constexpr glm::vec2 center = {400.f, 100.f};
constexpr float radius = 75.f;

//! distance of a ball from the center, if its axis is perpendicular to the view
constexpr float ball_offset = 0.78f * radius;

const glm::quat facing_z = glm::quat(1.f, 0.f, 0.f, 0.f);
const glm::vec2 pos_x = center + glm::vec2(ball_offset, 0.f);
const glm::vec2 neg_x = center - glm::vec2(ball_offset, 0.f);
const glm::vec2 pos_y = center - glm::vec2(0.f, ball_offset);
const glm::vec2 outside = {100.f, 400.f};

//! inside the disc, but not on any ball
const glm::vec2 background = center + glm::vec2(30.f, 30.f);

//! inside the bounding rectangle, but outside of the disc
const glm::vec2 corner = center + glm::vec2(70.f, 70.f);

}// namespace

class ViewGizmo : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ImGui::CreateContext();
        auto &io = ImGui::GetIO();
        io.DisplaySize = {800.f, 600.f};
        io.DeltaTime = 1.f / 60.f;
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

        // let the window appear
        frame(outside, false);
        frame(outside, false);
    }

    void TearDown() override { ImGui::DestroyContext(); }

    vierkant::gui::view_gizmo_result_t frame(const glm::vec2 &mouse, bool down)
    {
        auto &io = ImGui::GetIO();
        io.AddMousePosEvent(mouse.x, mouse.y);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
        ImGui::NewFrame();

        if(covered)
        {
            ImGui::SetNextWindowPos({200.f, 0.f});
            ImGui::SetNextWindowSize({400.f, 300.f});
            ImGui::Begin("cover");
            ImGui::End();
        }
        auto ret = vierkant::gui::view_gizmo("view_gizmo", rotation, center, radius, interactive);
        ImGui::Render();
        return ret;
    }

    //! press and release at the same position
    vierkant::gui::view_gizmo_result_t click(const glm::vec2 &pos)
    {
        frame(pos, false);
        frame(pos, false);
        frame(pos, true);
        return frame(pos, false);
    }

    glm::quat rotation = facing_z;
    bool interactive = true;
    bool covered = false;
};

TEST_F(ViewGizmo, click_reports_axis)
{
    EXPECT_EQ(click(pos_x).clicked_axis, glm::vec3(1, 0, 0));
    EXPECT_EQ(click(neg_x).clicked_axis, glm::vec3(-1, 0, 0));
    EXPECT_EQ(click(pos_y).clicked_axis, glm::vec3(0, 1, 0));
    EXPECT_FALSE(click(background).clicked_axis);
    EXPECT_FALSE(click(outside).clicked_axis);
}

TEST_F(ViewGizmo, balls_follow_camera_rotation)
{
    // camera at +x, looking along -x: +z points left, -z points right
    rotation = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0, 1, 0));
    EXPECT_EQ(click(neg_x).clicked_axis, glm::vec3(0, 0, 1));
    EXPECT_EQ(click(pos_x).clicked_axis, glm::vec3(0, 0, -1));
}

TEST_F(ViewGizmo, click_on_facing_axis_flips)
{
    EXPECT_EQ(click(center).clicked_axis, glm::vec3(0, 0, -1));

    rotation = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0, 1, 0));
    EXPECT_EQ(click(center).clicked_axis, glm::vec3(-1, 0, 0));

    // nearly, but not quite aligned: snap to the facing axis
    rotation = glm::angleAxis(0.05f, glm::vec3(0, 1, 0));
    EXPECT_EQ(click(center).clicked_axis, glm::vec3(0, 0, 1));
}

TEST_F(ViewGizmo, click_requires_press_on_gizmo)
{
    frame(outside, true);
    frame(pos_x, true);
    frame(pos_x, true);
    auto result = frame(pos_x, false);
    EXPECT_FALSE(result.clicked_axis);
    EXPECT_EQ(result.drag, glm::vec2(0.f));
}

TEST_F(ViewGizmo, drag_is_not_a_click)
{
    frame(pos_x, false);
    frame(pos_x, false);
    frame(pos_x, true);

    // below threshold
    EXPECT_EQ(frame(pos_x + glm::vec2(2.f, 0.f), true).drag, glm::vec2(0.f));

    // drags may start on a ball
    EXPECT_EQ(frame(pos_x + glm::vec2(2.f, 20.f), true).drag, glm::vec2(0.f, 20.f));

    // back to where it started
    EXPECT_EQ(frame(pos_x, true).drag, glm::vec2(-2.f, -20.f));
    EXPECT_FALSE(frame(pos_x, false).clicked_axis);
}

TEST_F(ViewGizmo, moving_while_releasing_is_not_a_click)
{
    frame(neg_x, false);
    frame(neg_x, false);
    frame(neg_x, true);
    EXPECT_FALSE(frame(pos_x, false).clicked_axis);
}

TEST_F(ViewGizmo, mouse_is_captured_during_drag)
{
    frame(outside, false);
    EXPECT_FALSE(ImGui::GetIO().WantCaptureMouse);

    frame(background, false);
    frame(background, false);
    EXPECT_TRUE(ImGui::GetIO().WantCaptureMouse);

    frame(background, true);
    EXPECT_EQ(frame(outside, true).drag, outside - background);
    EXPECT_TRUE(ImGui::GetIO().WantCaptureMouse);
    EXPECT_EQ(frame(outside + 10.f, true).drag, glm::vec2(10.f));
    EXPECT_TRUE(ImGui::GetIO().WantCaptureMouse);

    frame(outside, false);
    frame(outside, false);
    EXPECT_FALSE(ImGui::GetIO().WantCaptureMouse);
}

TEST_F(ViewGizmo, corners_pass_through)
{
    frame(corner, false);
    frame(corner, false);
    EXPECT_FALSE(ImGui::GetIO().WantCaptureMouse);

    frame(corner, true);
    EXPECT_EQ(frame(corner + 20.f, true).drag, glm::vec2(0.f));
    EXPECT_FALSE(ImGui::GetIO().WantCaptureMouse);
}

TEST_F(ViewGizmo, press_in_corner_does_not_drag)
{
    // jump into the corner and press within the same frame
    frame(corner, true);
    EXPECT_EQ(frame(background, true).drag, glm::vec2(0.f));
    EXPECT_FALSE(frame(pos_x, false).clicked_axis);
}

TEST_F(ViewGizmo, covered_by_window_ignores_input)
{
    covered = true;
    EXPECT_FALSE(click(pos_x).clicked_axis);
}

TEST_F(ViewGizmo, non_interactive_ignores_input)
{
    interactive = false;
    frame(outside, false);
    EXPECT_FALSE(click(pos_x).clicked_axis);
    EXPECT_FALSE(ImGui::GetIO().WantCaptureMouse);
}
