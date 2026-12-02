#include <algorithm>
#include <array>
#include <cfloat>

#include <vierkant/imgui/view_gizmo.h>

#include "imgui.h"

namespace vierkant::gui
{

namespace
{

// proportions, relative to the gizmo-radius
constexpr float ball_distance = 0.78f;
constexpr float ball_radius = 0.2f;
constexpr float line_width = 0.05f;
constexpr float ring_width = 0.03f;
constexpr float font_scale = 0.27f;

// axes closer than this (squared) to the view-direction count as aligned
constexpr float aligned_eps2 = 1.e-6f;

constexpr glm::vec3 axis_colors[3] = {{.93f, .22f, .32f}, {.54f, .80f, .10f}, {.19f, .55f, .95f}};
constexpr glm::vec3 fade_color = glm::vec3(.23f);
constexpr ImU32 disc_color = IM_COL32(255, 255, 255, 50);

struct ball_t
{
    glm::vec3 axis;
    uint32_t index;
    bool positive;

    // in [-1, 1], positive values face the viewer
    float depth;

    // axis is parallel to the view-direction
    bool aligned;

    glm::vec2 pos;
    float radius;
};

inline glm::vec2 to_glm(const ImVec2 &v) { return {v.x, v.y}; }

inline ImVec2 to_im(const glm::vec2 &v) { return {v.x, v.y}; }

inline ImU32 to_color(const glm::vec3 &c) { return ImGui::ColorConvertFloat4ToU32({c.x, c.y, c.z, 1.f}); }

//! axis-balls in screen-space, sorted back to front
std::array<ball_t, 6> create_balls(const glm::quat &camera_rotation, const glm::vec2 &center, float radius)
{
    std::array<ball_t, 6> ret = {};
    const glm::quat view_rotation = glm::inverse(camera_rotation);

    for(uint32_t i = 0; i < ret.size(); ++i)
    {
        auto &ball = ret[i];
        ball.index = i / 2;
        ball.positive = i % 2 == 0;
        ball.axis[static_cast<int>(ball.index)] = ball.positive ? 1.f : -1.f;

        const glm::vec3 v = view_rotation * ball.axis;
        ball.depth = v.z;
        ball.aligned = v.x * v.x + v.y * v.y < aligned_eps2;
        ball.pos = center + radius * ball_distance * glm::vec2(v.x, -v.y);
        ball.radius = radius * ball_radius * (1.f + 0.08f * v.z);
    }
    std::ranges::sort(ret, [](const ball_t &lhs, const ball_t &rhs) { return lhs.depth < rhs.depth; });
    return ret;
}

void draw_ball(ImDrawList *draw_list, const ball_t &ball, const glm::vec2 &center, float radius, bool highlight)
{
    const glm::vec3 axis_color = axis_colors[ball.index];
    const ImU32 color = to_color(glm::mix(fade_color, axis_color, 0.75f + 0.25f * ball.depth));

    if(ball.positive)
    {
        draw_list->AddLine(to_im(center), to_im(ball.pos), color, radius * line_width);
        draw_list->AddCircleFilled(to_im(ball.pos), ball.radius, color);
    }
    else
    {
        draw_list->AddCircleFilled(to_im(ball.pos), ball.radius, to_color(glm::mix(fade_color, axis_color, 0.3f)));
        draw_list->AddCircle(to_im(ball.pos), ball.radius, color, 0, radius * ring_width);
    }

    if(ball.positive || ball.aligned || highlight)
    {
        constexpr const char *labels[3][2] = {{"-X", "X"}, {"-Y", "Y"}, {"-Z", "Z"}};
        const char *label = labels[ball.index][ball.positive];
        ImFont *font = ImGui::GetFont();
        const float font_size = radius * font_scale;
        const glm::vec2 text_size = to_glm(font->CalcTextSizeA(font_size, FLT_MAX, 0.f, label));
        const bool bright = highlight || !ball.positive;
        draw_list->AddText(font, font_size, to_im(glm::round(ball.pos - text_size / 2.f)),
                           bright ? IM_COL32_WHITE : IM_COL32_BLACK, label);
    }
}

}// namespace

view_gizmo_result_t view_gizmo(const char *id, const glm::quat &camera_rotation, const glm::vec2 &center, float radius,
                               bool interactive)
{
    view_gizmo_result_t ret = {};
    const ImGuiIO &io = ImGui::GetIO();
    const glm::vec2 mouse_pos = to_glm(io.MousePos);
    const glm::vec2 press_pos = to_glm(io.MouseClickedPos[ImGuiMouseButton_Left]);
    const glm::vec2 top_left = center - radius;

    auto in_disc = [&](const glm::vec2 &p) { return glm::distance(p, center) <= radius; };

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                             ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav |
                             ImGuiWindowFlags_NoDocking;

    // pass input through in the corners. hover is tested with last frame's flags, so keep it on outside the rect
    const bool in_rect = glm::all(glm::lessThanEqual(glm::abs(mouse_pos - center), glm::vec2(radius)));
    const bool in_corner = in_rect && !in_disc(mouse_pos);
    if(!interactive || (in_corner && !io.MouseDown[ImGuiMouseButton_Left])) { flags |= ImGuiWindowFlags_NoInputs; }

    ImGui::SetNextWindowPos(to_im(top_left));
    ImGui::SetNextWindowSize(to_im(glm::vec2(2.f * radius)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 0.f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    const bool visible = ImGui::Begin(id, nullptr, flags);
    ImGui::PopStyleVar(2);

    if(visible)
    {
        const bool released = ImGui::InvisibleButton("##disc", to_im(glm::vec2(2.f * radius)));
        const bool active = interactive && ImGui::IsItemActive() && in_disc(press_pos);
        const bool hovered = interactive && ImGui::IsItemHovered() && in_disc(mouse_pos);

        // the last movement before a release is not part of MouseDragMaxDistanceSqr
        const float threshold2 = io.MouseDragThreshold * io.MouseDragThreshold;
        const glm::vec2 press_diff = mouse_pos - press_pos;
        const bool dragged = io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Left] >= threshold2 ||
                             glm::dot(press_diff, press_diff) >= threshold2;

        if(active && dragged) { ret.drag = to_glm(io.MouseDelta); }

        const auto balls = create_balls(camera_rotation, center, radius);
        const ball_t *hovered_ball = nullptr;

        if(hovered && !(active && dragged))
        {
            for(const auto &ball: balls)
            {
                // last match is closest to the viewer
                if(glm::distance(mouse_pos, ball.pos) <= ball.radius) { hovered_ball = &ball; }
            }
        }

        if(released && hovered_ball && !dragged && in_disc(press_pos))
        {
            // already looking along this axis -> flip to the opposite side
            const bool flip = hovered_ball->aligned && hovered_ball->depth > 0.f;
            ret.clicked_axis = flip ? -hovered_ball->axis : hovered_ball->axis;
        }

        auto *draw_list = ImGui::GetWindowDrawList();
        if(hovered || active) { draw_list->AddCircleFilled(to_im(center), radius, disc_color); }

        for(const auto &ball: balls)
        {
            // hidden behind its opposite
            if(ball.aligned && ball.depth < 0.f) { continue; }
            draw_ball(draw_list, ball, center, radius, &ball == hovered_ball);
        }
    }
    ImGui::End();
    return ret;
}

}// namespace vierkant::gui
