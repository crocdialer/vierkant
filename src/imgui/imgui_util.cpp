//
// Created by crocdialer on 4/20/18.
//

#include <algorithm>
#include <cmath>
#include <ranges>


#include <vierkant/PBRDeferred.hpp>
#include <vierkant/PBRPathTracer.hpp>
#include <vierkant/imgui/imgui_util.h>
#include <vierkant/physics_context.hpp>

#include "imgui_internal.h"
#include <vierkant/Visitor.hpp>
#include <vierkant/punctual_light.hpp>
#include <vierkant/serializable_components.hpp>

// draw_component_ui() for app components, see CMakeLists.txt
#ifdef VIERKANT_EXTRA_COMPONENTS_UI_HEADER
#include VIERKANT_EXTRA_COMPONENTS_UI_HEADER
#endif

using namespace crocore;

namespace vierkant::gui
{

constexpr ImVec4 gray(.6f, .6f, .6f, 1.f);

struct scoped_child_window_t
{
    bool is_child_window = false;
    bool is_open = false;

    explicit scoped_child_window_t(const std::string &window_name)
    {
        is_child_window = ImGui::GetCurrentContext()->CurrentWindowStack.Size > 1;

        if(is_child_window)
        {
            is_open = ImGui::BeginChild(window_name.c_str(), ImVec2(0, 0), false, ImGuiWindowFlags_NoTitleBar);
        }
        else
        {
            is_open = ImGui::Begin(window_name.c_str());
        }
    }

    ~scoped_child_window_t()
    {
        if(is_child_window) { ImGui::EndChild(); }
        else
        {
            ImGui::End();
        }
    }
};

//! asset-names are optional and not unique -> disambiguate with a short id-prefix
template<typename Id>
std::string asset_label(const std::string &name, const Id &id)
{ return (name.empty() ? "<unnamed>" : name) + " [" + id.str().substr(0, 8) + "]"; }

/**
 * @brief   'draw_id_combo' provides a filterable combo to pick an asset-id from an asset-map,
 *          whose values are expected to provide a 'name'.
 *
 * the candidate-list is only built while the popup is open and rendered via a clipper,
 * so per-frame cost is a single map-lookup for the preview-label.
 */
template<typename Id, typename T>
bool draw_id_combo(const char *label, Id &id, const std::unordered_map<Id, T> &assets)
{
    bool changed = false;
    const auto it = assets.find(id);
    const std::string preview = it != assets.end() ? asset_label(it->second.name, id) : "<none>";

    if(ImGui::BeginCombo(label, preview.c_str()))
    {
        static ImGuiTextFilter filter;

        if(ImGui::IsWindowAppearing())
        {
            filter.Clear();
            ImGui::SetKeyboardFocusHere();
        }
        filter.Draw("##filter");

        std::vector<std::pair<Id, std::string>> items;
        items.reserve(assets.size());

        for(const auto &[asset_id, asset]: assets)
        {
            auto item_label = asset_label(asset.name, asset_id);
            if(filter.PassFilter(item_label.c_str())) { items.emplace_back(asset_id, std::move(item_label)); }
        }
        std::ranges::sort(items, {}, &std::pair<Id, std::string>::second);

        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(items.size()));

        while(clipper.Step())
        {
            for(int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
            {
                const auto &[item_id, item_label] = items[i];

                ImGui::PushID(i);
                if(ImGui::Selectable(item_label.c_str(), item_id == id) && item_id != id)
                {
                    id = item_id;
                    changed = true;
                }
                ImGui::PopID();
            }
        }
        ImGui::EndCombo();
    }
    return changed;
}

//! set dirty-flags on an object, adding a flag_component_t if needed
void mark_dirty(const vierkant::Object3DPtr &object, uint32_t flags)
{
    if(auto *flag_cmp_ptr = object->get_component_ptr<flag_component_t>()) { flag_cmp_ptr->flags |= flags; }
    else
    {
        object->add_component<flag_component_t>().flags |= flags;
    }
}

std::vector<vierkant::Object3D *> object_ref_candidates(vierkant::Object3D &root, const object_filter_fn_t &filter)
{
    std::vector<vierkant::Object3D *> ret;

    // 'in_instance': below a sub-scene instance, which is saved as a reference only
    auto visit = [&](auto &self, vierkant::Object3D &obj, bool in_instance) -> void {
        if(obj.layers & vierkant::LAYER_EDITOR) { return; }
        const auto *subscene_cmp = obj.get_component_ptr<vierkant::subscene_component_t>();
        in_instance |= &obj != &root && subscene_cmp && subscene_cmp->scene_id;

        // bones are created again on load, objects below them are saved
        const bool saved = !in_instance && !obj.has_component<vierkant::bone_component_t>();

        if(&obj != &root && (saved || obj.has_component<vierkant::id_component_t>()) && (!filter || filter(obj)))
        {
            ret.push_back(&obj);
        }
        for(const auto &child: obj.children) { self(self, *child, in_instance); }
    };
    visit(visit, root, false);
    return ret;
}

bool draw_object_ref_combo(const vierkant::ScenePtr &scene, const char *label, vierkant::ObjectId &id,
                           const object_filter_fn_t &filter)
{
    bool changed = false;
    const auto *current = id ? scene->object_by_id(id) : nullptr;
    const std::string preview = current ? asset_label(current->name, id)
                                : id    ? asset_label("<missing>", id)
                                        : "<none>";

    if(ImGui::BeginCombo(label, preview.c_str()))
    {
        static ImGuiTextFilter text_filter;

        if(ImGui::IsWindowAppearing())
        {
            text_filter.Clear();
            ImGui::SetKeyboardFocusHere();
        }
        text_filter.Draw("##filter");

        if(ImGui::Selectable("<none>", !id) && id)
        {
            id = vierkant::ObjectId::nil();
            changed = true;
        }

        // objects without an object-id get one when picked
        std::vector<std::pair<vierkant::Object3D *, std::string>> items;
        for(auto *obj: object_ref_candidates(*scene->root(), filter))
        {
            const auto *id_cmp = obj->get_component_ptr<vierkant::id_component_t>();
            auto item_label = id_cmp ? asset_label(obj->name, id_cmp->id) : obj->name.empty() ? "<unnamed>" : obj->name;
            if(text_filter.PassFilter(item_label.c_str())) { items.emplace_back(obj, std::move(item_label)); }
        }
        std::ranges::sort(items, {}, &std::pair<vierkant::Object3D *, std::string>::second);

        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(items.size()));

        while(clipper.Step())
        {
            for(int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
            {
                auto &[obj, item_label] = items[i];
                const auto *id_cmp = obj->get_component_ptr<vierkant::id_component_t>();
                const bool selected = id_cmp && id_cmp->id == id;

                ImGui::PushID(i);
                if(ImGui::Selectable(item_label.c_str(), selected) && !selected)
                {
                    id = id_cmp ? id_cmp->id : obj->add_component<vierkant::id_component_t>().id;
                    changed = true;
                }
                ImGui::PopID();
            }
        }
        ImGui::EndCombo();
    }
    return changed;
}

void draw_object_ui(const vierkant::ScenePtr &scene, const vierkant::Object3DPtr &object, vierkant::Object3DPtr &camera,
                    std::optional<curve_selection_t> *curve_selection);

void draw_selection_ui(const vierkant::ScenePtr &scene, const std::set<vierkant::Object3DPtr> &selection);

void draw_mesh_ui(const vierkant::ScenePtr &scene, const vierkant::Object3DPtr &object,
                  vierkant::mesh_component_t &mesh_component);

bool draw_material_ui(const vierkant::ScenePtr &scene, const MaterialId &material_id);

bool draw_light_ui(vierkant::lightsource_t &light);

void draw_application_ui(const crocore::ApplicationPtr &app, const vierkant::WindowPtr &window)
{
    int corner = 0;
    bool is_open = true;
    bool is_fullscreen = window->fullscreen();
    bool v_sync = window->swapchain().v_sync();
    auto color_mode = window->swapchain().color_mode();
    VkSampleCountFlagBits msaa_current = window->swapchain().sample_count();

    auto create_swapchain = [app, window](VkSampleCountFlagBits sample_count, bool v_sync,
                                          vierkant::SwapChain::ColorMode color_mode) {
        app->main_queue().post([window, sample_count, v_sync, color_mode]() {
            window->create_swapchain(window->swapchain().device(), sample_count, v_sync, color_mode);
        });
    };

    ImGuiIO &io = ImGui::GetIO();
    bool is_child_window = ImGui::GetCurrentContext()->CurrentWindowStack.Size > 1;

    if(!is_child_window)
    {
        float bg_alpha = .35f;
        const float DISTANCE = 10.0f;
        ImVec2 window_pos = ImVec2((corner & 1) ? io.DisplaySize.x - DISTANCE : DISTANCE,
                                   (corner & 2) ? io.DisplaySize.y - DISTANCE : DISTANCE);
        ImVec2 window_pos_pivot = ImVec2((corner & 1) ? 1.0f : 0.0f, (corner & 2) ? 1.0f : 0.0f);
        ImGui::SetNextWindowPos(window_pos, ImGuiCond_Always, window_pos_pivot);
        ImGui::SetNextWindowBgAlpha(bg_alpha);

        ImGui::Begin("about: blank", &is_open,
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_AlwaysAutoResize |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                             ImGuiWindowFlags_NoNav);
    }

    ImGui::Text("time: %s | frame: %d", crocore::secs_to_time_str(static_cast<float>(app->application_time())).c_str(),
                static_cast<uint32_t>(window->num_frames()));
    ImGui::Spacing();

    ImGui::Text("%.0f x %.0f", io.DisplaySize.x, io.DisplaySize.y);
    ImGui::SameLine();

    if(ImGui::Checkbox("fullscreen", &is_fullscreen))
    {
        app->main_queue().post([window, is_fullscreen]() {
            size_t monitor_index = window->monitor_index();
            window->set_fullscreen(is_fullscreen, monitor_index);
        });
    }
    ImGui::SameLine();

    if(ImGui::Checkbox("vsync", &v_sync))
    {
        create_swapchain(window->swapchain().sample_count(), v_sync, color_mode);
        app->loop_throttling = !v_sync;
    }

    const auto &color_modes = window->swapchain().supported_color_modes();

    if(color_modes.size() > 1)
    {
        const char *color_mode_names[] = {"SDR", "SDR10", "HDR10"};
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.f);

        if(ImGui::BeginCombo("color mode", color_mode_names[static_cast<uint32_t>(color_mode)]))
        {
            for(auto mode: color_modes)
            {
                if(ImGui::Selectable(color_mode_names[static_cast<uint32_t>(mode)], mode == color_mode) &&
                   mode != color_mode)
                {
                    create_swapchain(window->swapchain().sample_count(), v_sync, mode);
                }
            }
            ImGui::EndCombo();
        }
    }
    if(!v_sync)
    {
        auto target_fps = static_cast<float>(app->target_loop_frequency);
        if(ImGui::SliderFloat("fps", &target_fps, 0.f, 1000.f)) { app->target_loop_frequency = target_fps; }
    }
    ImGui::Spacing();

    auto clear_color = window->swapchain().framebuffers().front().clear_color;

    if(ImGui::ColorEdit4("clear color", glm::value_ptr(clear_color)))
    {
        for(auto &framebuffer: window->swapchain().framebuffers()) { framebuffer.clear_color = clear_color; }
    }

    auto &display_settings = window->display_settings();
    ImGui::SliderFloat("exposure", &display_settings.exposure, 0.f, 10.f);
    ImGui::SliderFloat("gamma", &display_settings.gamma, 0.f, 10.f);

    if(window->swapchain().hdr())
    {
        ImGui::SliderFloat("peak nits", &display_settings.peak_nits, 100.f, 10000.f);
        ImGui::SliderFloat("paper white nits", &display_settings.paper_white_nits, 80.f, 500.f);
    }

    VkSampleCountFlagBits const msaa_levels[] = {VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_2_BIT, VK_SAMPLE_COUNT_4_BIT,
                                                 VK_SAMPLE_COUNT_8_BIT};
    const char *msaa_items[] = {"None", "MSAA 2x", "MSAA 4x", "MSAA 8x"};
    int msaa_index = 0;

    for(auto lvl: msaa_levels)
    {
        if(msaa_current == lvl) { break; }
        msaa_index++;
    }

    if(ImGui::Combo("multisampling", &msaa_index, msaa_items, IM_ARRAYSIZE(msaa_items)))
    {
        create_swapchain(msaa_levels[msaa_index], v_sync, color_mode);
    }

    ImGui::Spacing();
    auto loop_time = app->current_loop_time();
    ImGui::Text("fps: %.1f (%.1f ms)", 1.f / loop_time, loop_time * 1000.f);

    if(!is_child_window) { ImGui::End(); }
}

void draw_logger_ui(const std::deque<std::pair<std::string, spdlog::level::level_enum>> &items)
{
    constexpr char window_name[] = "log";
    constexpr int corner = 2;
    const float DISTANCE = 10.0f;

    ImGuiIO &io = ImGui::GetIO();

    auto w = ImGui::FindWindowByName(window_name);
    bool is_minimized = w != nullptr && w->Collapsed;

    ImVec2 window_pos = ImVec2((corner & 1) ? io.DisplaySize.x - DISTANCE : DISTANCE,
                               (corner & 2) ? io.DisplaySize.y - DISTANCE : DISTANCE);
    ImVec2 window_pos_pivot = ImVec2((corner & 1) ? 1.0f : 0.0f, (corner & 2) ? 1.0f : 0.0f);

    float min_width = is_minimized ? 100 : io.DisplaySize.x - 2 * DISTANCE;
    float max_height = 2 * io.DisplaySize.y / 3.f;

    ImGui::SetNextWindowSizeConstraints(ImVec2(min_width, 0), ImVec2(min_width, max_height));
    ImGui::SetNextWindowPos(window_pos, ImGuiCond_Always, window_pos_pivot);

    if(ImGui::Begin(window_name, nullptr,
                    ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav))
    {
        uint32_t color_white = 0xFFFFFFFF;
        uint32_t color_error = 0xFF6666FF;
        uint32_t color_warn = 0xFF09AADD;
        uint32_t color_debug = 0xFFFFCCDD;

        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(items.size()));

        while(clipper.Step())
        {
            for(int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++)
            {
                const auto &[msg, log_level] = items[i];
                uint32_t color = color_white;
                if(log_level == spdlog::level::err) { color = color_error; }
                else if(log_level == spdlog::level::warn) { color = color_warn; }
                else if(log_level == spdlog::level::debug) { color = color_debug; }

                ImGui::PushStyleColor(ImGuiCol_Text, color);
                ImGui::Text("%s", msg.c_str());
                ImGui::PopStyleColor();
            }
        }
        clipper.End();
        if(ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) { ImGui::SetScrollHereY(); }
    }
    ImGui::End();
}

void draw_images_ui(const std::vector<vierkant::ImagePtr> &images)
{
    constexpr char window_name[] = "textures";
    bool is_child_window = ImGui::GetCurrentContext()->CurrentWindowStack.Size > 1;

    if(!is_child_window) { ImGui::Begin(window_name); }

    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec2 uv_0(0, 0), uv_1(1, 1);

    for(const auto &tex: images)
    {
        if(tex)
        {
            ImVec2 sz(w, w / (static_cast<float>(tex->width()) / static_cast<float>(tex->height())));
            ImGui::Image((ImTextureID) (tex.get()), sz, uv_0, uv_1);
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
        }
    }
    // end window
    if(!is_child_window) { ImGui::End(); }
}

void draw_scene_renderer_settings_ui_intern(const PBRDeferredPtr &pbr_renderer)
{
    int res[2] = {static_cast<int>(pbr_renderer->settings.resolution.x),
                  static_cast<int>(pbr_renderer->settings.resolution.y)};
    if(ImGui::InputInt2("internal", res) && res[0] > 0 && res[1] > 0)
    {
        pbr_renderer->settings.resolution = {res[0], res[1]};
    }

    res[0] = static_cast<int>(pbr_renderer->settings.output_resolution.x);
    res[1] = static_cast<int>(pbr_renderer->settings.output_resolution.y);

    if(ImGui::InputInt2("output", res) && res[0] > 0 && res[1] > 0)
    {
        pbr_renderer->settings.output_resolution = {res[0], res[1]};
    }

    ImGui::Checkbox("skybox", &pbr_renderer->settings.draw_skybox);
    ImGui::Checkbox("disable material", &pbr_renderer->settings.disable_material);

    // blend-mode
    const char *debug_flag_items[] = {"None", "Draw-ID", "LOD-index"};
    constexpr Rasterizer::DebugFlagBits flags[] = {Rasterizer::DebugFlagBits::NONE, Rasterizer::DebugFlagBits::DRAW_ID,
                                                   Rasterizer::DebugFlagBits::LOD};
    int debug_flag_index = 0;

    for(auto flag: flags)
    {
        if(pbr_renderer->settings.debug_draw_flags == flag) { break; }
        debug_flag_index++;
    }

    if(ImGui::Combo("debug view", &debug_flag_index, debug_flag_items, IM_ARRAYSIZE(debug_flag_items)))
    {
        pbr_renderer->settings.debug_draw_flags = flags[debug_flag_index];
    }

    ImGui::Checkbox("frustum culling", &pbr_renderer->settings.frustum_culling);
    ImGui::Checkbox("occlusion culling", &pbr_renderer->settings.occlusion_culling);
    ImGui::Checkbox("enable lod", &pbr_renderer->settings.enable_lod);
    ImGui::Checkbox("indirect draw", &pbr_renderer->settings.indirect_draw);
    ImGui::Checkbox("meshlet pipeline", &pbr_renderer->settings.use_meshlet_pipeline);
    ImGui::Checkbox("tesselation", &pbr_renderer->settings.tesselation);
    ImGui::Checkbox("wireframe", &pbr_renderer->settings.wireframe);
    ImGui::Checkbox("taa", &pbr_renderer->settings.use_taa);
    ImGui::Checkbox("fxaa", &pbr_renderer->settings.use_fxaa);
    ImGui::Checkbox("ambient occlusion", &pbr_renderer->settings.ambient_occlusion);
    ImGui::Checkbox("use ray queries", &pbr_renderer->settings.use_ray_queries);
    ImGui::SliderFloat("max_ao_distance", &pbr_renderer->settings.max_ao_distance, 0.01f, 1.f);
    ImGui::Checkbox("bloom", &pbr_renderer->settings.bloom);
    ImGui::Checkbox("motionblur", &pbr_renderer->settings.motionblur);
    ImGui::Checkbox("depth of field", &pbr_renderer->settings.depth_of_field);
    ImGui::Checkbox("dof focus-overlay", &pbr_renderer->settings.use_dof_focus_overlay);

    // motionblur gain
    ImGui::SliderFloat("motionblur gain", &pbr_renderer->settings.motionblur_gain, 0.f, 10.f);

    if(pbr_renderer)
    {
        const auto &pbr_images = pbr_renderer->image_bundle();

        auto extent = pbr_images.albedo->extent();

        if(ImGui::TreeNode("g-buffer", "g-buffer (%d)", vierkant::G_BUFFER_SIZE))
        {
            vierkant::gui::draw_images_ui({pbr_images.albedo, pbr_images.normals, pbr_images.emission,
                                           pbr_images.ao_rough_metal, pbr_images.motion});
            ImGui::TreePop();
        }
        if(ImGui::TreeNode("lighting buffer", "lighting buffer (%d x %d)", extent.width, extent.height))
        {
            vierkant::gui::draw_images_ui({pbr_images.lighting, pbr_images.occlusion});
            ImGui::TreePop();
        }
    }
}

void draw_scene_renderer_statistics_ui_intern(const PBRDeferredPtr &pbr_renderer)
{
    const auto &stats = pbr_renderer->statistics();
    PBRDeferred::statistics_t last_stats = {};
    if(!stats.empty()) { last_stats = stats.back(); }
    const auto &draw_result = last_stats.draw_cull_result;

    std::vector<PBRDeferred::statistics_t> values(stats.begin(), stats.end());
    auto max_axis_x = static_cast<double>(pbr_renderer->settings.timing_history_size);

    ImGui::BulletText("drawcount: %d / %d", draw_result.num_visible, draw_result.draw_count);
    ImGui::BulletText("num_triangles: %d", draw_result.num_triangles);
    ImGui::BulletText("num_meshlets: %d", draw_result.num_meshlets);
    ImGui::BulletText("num_frustum_culled: %d", draw_result.num_frustum_culled);
    ImGui::BulletText("num_contribution_culled: %d", draw_result.num_contribution_culled);
    ImGui::BulletText("num_occlusion_culled: %d", draw_result.num_occlusion_culled);

    // drawcall/culling plots
    if(!values.empty() && ImGui::TreeNode("culling-plots"))
    {
        if(ImPlot::BeginPlot("##drawcalls"))
        {

            float bg_alpha = .0f;
            ImVec4 *implot_colors = ImPlot::GetStyle().Colors;
            implot_colors[ImPlotCol_FrameBg] = ImVec4(0, 0, 0, bg_alpha);

            uint32_t max_draws = (std::max_element(values.begin(), values.end(), [](const auto &lhs, const auto &rhs) {
                                     return lhs.draw_cull_result.draw_count < rhs.draw_cull_result.draw_count;
                                 }))->draw_cull_result.draw_count;

            ImPlot::SetupAxes("frames", "count", ImPlotAxisFlags_None, ImPlotAxisFlags_NoLabel);
            ImPlot::SetupAxesLimits(0, max_axis_x, 0, max_draws, ImPlotCond_Always);

            // stacked area: frustum-culled [0, f], occlusion-culled [f, f + o]
            const int n = static_cast<int>(values.size());
            std::vector<double> xs(n), y_frustum(n), y_stacked(n);
            for(int i = 0; i < n; ++i)
            {
                const auto &cull = values[i].draw_cull_result;
                xs[i] = i;
                y_frustum[i] = cull.num_frustum_culled;
                y_stacked[i] = static_cast<double>(cull.num_frustum_culled) + cull.num_occlusion_culled;
            }
            ImPlotSpec frustum_spec(ImPlotProp_FillColor, ImVec4(0.20f, 0.55f, 0.90f, 1.f), ImPlotProp_FillAlpha, 0.7f);
            ImPlotSpec occluded_spec(ImPlotProp_FillColor, ImVec4(0.90f, 0.45f, 0.20f, 1.f), ImPlotProp_FillAlpha,
                                     0.7f);
            ImPlot::PlotShaded("frustum culled", xs.data(), y_frustum.data(), n, 0.0, frustum_spec);
            ImPlot::PlotShaded("occluded", xs.data(), y_frustum.data(), y_stacked.data(), n, occluded_spec);
            ImPlot::EndPlot();
        }
        ImGui::TreePop();
    }
    ImGui::Separator();
    ImGui::Spacing();

    const auto &last = last_stats.timings;
    ImGui::BulletText("mesh_compute: %.3f ms", last.mesh_compute_ms);
    ImGui::BulletText("g_buffer_main: %.3f ms", last.g_buffer_pre_ms);
    ImGui::BulletText("depth_pyramid: %.3f ms", last.depth_pyramid_ms);
    ImGui::BulletText("culling: %.3f ms", last.culling_ms);
    ImGui::BulletText("g_buffer_post: %.3f ms", last.g_buffer_post_ms);
    ImGui::BulletText("ambient_occlusion: %.3f ms", last.ambient_occlusion_ms);
    ImGui::BulletText("lighting: %.3f ms", last.lighting_ms);
    ImGui::BulletText("taa: %.3f ms", last.taa_ms);
    ImGui::BulletText("fxaa: %.3f ms", last.fxaa_ms);
    ImGui::BulletText("bloom: %.3f ms", last.bloom_ms);
    ImGui::BulletText("tonemap/composition: %.3f ms", last.tonemap_ms);
    ImGui::BulletText("depth_of_field_ms: %.3f ms", last.depth_of_field_ms);
    ImGui::BulletText("total_ms: %.3f ms", last.total_ms);

    if(!values.empty() && ImGui::TreeNode("timing-plots"))
    {
        if(ImPlot::BeginPlot("##pbr_timings"))
        {
            const double max_ms = std::max_element(values.begin(), values.end(), [](const auto &lhs, const auto &rhs) {
                                      return lhs.timings.total_ms < rhs.timings.total_ms;
                                  })->timings.total_ms;

            ImPlot::SetupAxes("frames", "ms", ImPlotAxisFlags_None, ImPlotAxisFlags_NoLabel);
            ImPlot::SetupAxesLimits(0, max_axis_x, 0, max_ms, ImPlotCond_Always);
            ImPlotSpec timing_spec(ImPlotProp_FillAlpha, 0.5f, ImPlotProp_Stride,
                                   static_cast<int>(sizeof(PBRDeferred::statistics_t)));
            const auto *ptr = reinterpret_cast<double *>((uint8_t *) values.data() +
                                                         offsetof(PBRDeferred::statistics_t, timings.total_ms));
            ImPlot::PlotShaded("total ms", ptr, static_cast<int>(values.size()), 0.0, 1.0, 0.0, timing_spec);
            ImPlot::EndPlot();
        }
        ImGui::TreePop();
    }
}

void draw_scene_renderer_settings_ui_intern(const PBRPathTracerPtr &path_tracer)
{
    int res[2] = {static_cast<int>(path_tracer->settings.resolution.x),
                  static_cast<int>(path_tracer->settings.resolution.y)};
    if(ImGui::InputInt2("resolution", res) && res[0] > 0 && res[1] > 0)
    {
        path_tracer->settings.resolution = {res[0], res[1]};
    }

    ImGui::Text("%s", (std::to_string(path_tracer->current_batch()) + " / ").c_str());
    ImGui::SameLine();
    int max_num_batches = static_cast<int>(path_tracer->settings.max_num_batches);
    int num_samples = static_cast<int>(path_tracer->settings.num_samples);
    int max_trace_depth = static_cast<int>(path_tracer->settings.max_trace_depth);
    float max_path_beta = path_tracer->settings.max_path_beta;
    float rr_threshold = path_tracer->settings.rr_threshold;
    float nee_beta_scale = path_tracer->settings.nee_beta_scale;

    if(ImGui::InputInt("num batches", &max_num_batches) && max_num_batches >= 0)
    {
        path_tracer->settings.max_num_batches = max_num_batches;
    }

    // maximum accumulated smear, as a fraction of image-height. 0 -> off (reset on camera-motion),
    // 1 -> a full image-height, i.e. the limit never binds
    ImGui::DragFloat("max accumulation drift", &path_tracer->settings.max_accumulation_drift, 0.001f, 0.f, 1.f, "%.4f");
    if(ImGui::InputInt("spp (samples/pixel)", &num_samples) && num_samples >= 0)
    {
        path_tracer->settings.num_samples = num_samples;
    }
    if(ImGui::InputInt("max bounces", &max_trace_depth) && max_trace_depth >= 0)
    {
        path_tracer->settings.max_trace_depth = max_trace_depth;
    }
    if(ImGui::InputFloat("max_path_beta", &max_path_beta) && max_path_beta >= 0.f)
    {
        path_tracer->settings.max_path_beta = max_path_beta;
    }
    if(ImGui::InputFloat("rr_threshold", &rr_threshold) && rr_threshold >= 0.f)
    {
        path_tracer->settings.rr_threshold = rr_threshold;
    }
    if(ImGui::InputFloat("nee_beta_scale", &nee_beta_scale) && nee_beta_scale >= 0.f)
    {
        path_tracer->settings.nee_beta_scale = nee_beta_scale;
    }
    ImGui::Checkbox("skybox", &path_tracer->settings.draw_skybox);
    ImGui::Checkbox("suspend_trace_when_done", &path_tracer->settings.suspend_trace_when_done);
    ImGui::Checkbox("disable material", &path_tracer->settings.disable_material);

    // debug: force a single direct-light estimator (all modes must converge to the same image)
    constexpr const char *mis_mode_items[] = {"MIS", "NEE only", "BSDF only"};
    int mis_mode = static_cast<int>(path_tracer->settings.mis_mode);
    if(ImGui::Combo("direct-light estimator", &mis_mode, mis_mode_items, IM_ARRAYSIZE(mis_mode_items)))
    {
        path_tracer->settings.mis_mode = static_cast<uint32_t>(mis_mode);
    }
    // 0: light-selection fully weighted by estimated power, 1: uniform picking
    ImGui::SliderFloat("uniform light-mix", &path_tracer->settings.light_selection_uniform_mix, 0.f, 1.f);
    ImGui::Checkbox("denoiser", &path_tracer->settings.denoising);
    ImGui::Checkbox("bloom", &path_tracer->settings.bloom);

    ImGui::Checkbox("depth of field", &path_tracer->settings.depth_of_field);
    ImGui::Checkbox("suppress reset", &path_tracer->settings.suppress_reset);
    ImGui::Checkbox("variance view", &path_tracer->settings.debug_variance);

    // optional global medium the camera is submerged in (fog/underwater/haze).
    // same material-facing knobs as a volumetric material; converted via vierkant::to_media().
    bool camera_medium_enabled = path_tracer->settings.camera_medium.has_value();
    if(ImGui::Checkbox("camera medium", &camera_medium_enabled))
    {
        if(camera_medium_enabled) { path_tracer->settings.camera_medium = vierkant::medium_params_t{}; }
        else
        {
            path_tracer->settings.camera_medium.reset();
        }
    }
    if(path_tracer->settings.camera_medium)
    {
        auto &medium = *path_tracer->settings.camera_medium;
        ImGui::ColorEdit3("attenuation color", &medium.attenuation_color[0]);
        ImGui::DragFloat("attenuation distance", &medium.attenuation_distance, 0.01f, 0.001f, 1000.f);
        ImGui::SliderFloat("scatter factor", &medium.scatter_factor, 0.f, 1.f);
        ImGui::ColorEdit3("scatter color", &medium.scatter_color[0]);
        ImGui::SliderFloat("phase g", &medium.phase_asymmetry_g, -vierkant::MAX_PHASE_ASYMMETRY_G,
                           vierkant::MAX_PHASE_ASYMMETRY_G);
        ImGui::SliderFloat("medium ior", &medium.ior, 1.f, vierkant::MAX_IOR);
    }

    // optional directional sunlight (disc-light). direction is normalized before tracing.
    bool sunlight_enabled = path_tracer->settings.sunlight_params.has_value();
    if(ImGui::Checkbox("sunlight", &sunlight_enabled))
    {
        if(sunlight_enabled)
        {
            path_tracer->settings.sunlight_params =
                    vierkant::sunlight_params_t{.color = glm::vec3(1.f, 0.6f, 0.4f),
                                                .intensity = 25000.f,
                                                .angular_size = glm::radians(0.524167f)};
        }
        else
        {
            path_tracer->settings.sunlight_params.reset();
        }
    }
    if(path_tracer->settings.sunlight_params)
    {
        auto &sun = *path_tracer->settings.sunlight_params;
        ImGui::ColorEdit3("sun color", &sun.color[0]);
        ImGui::DragFloat("sun intensity", &sun.intensity, 10.f, 0.f, 1e6f);

        glm::vec2 degrees = glm::degrees(sun.spherical_coords);
        if(ImGui::SliderFloat("elevation", &degrees.x, -90.f, 90.f) ||
           ImGui::SliderFloat("azimuth", &degrees.y, 0.f, 360.f))
        {
            sun.spherical_coords = glm::radians(degrees);
        }

        float angular_deg = glm::degrees(sun.angular_size);
        if(ImGui::SliderFloat("sun angular size", &angular_deg, 0.f, 10.f))
        {
            sun.angular_size = glm::radians(angular_deg);
        }
    }

    const auto &images = path_tracer->image_bundle();
    if(images.radiance && ImGui::TreeNode("images"))
    {
        std::vector<vierkant::ImagePtr> image_list = {images.radiance};
        if(images.variance_swizzle) { image_list.push_back(images.variance_swizzle); }
        vierkant::gui::draw_images_ui(image_list);
        ImGui::TreePop();
    }
}

void draw_scene_renderer_statistics_ui_intern(const PBRPathTracerPtr &path_tracer)
{
    const auto &stats = path_tracer->statistics();
    PBRPathTracer::timings_t last = {};
    if(!stats.empty()) { last = stats.back().timings; };
    ImGui::BulletText("mesh_compute_ms: %.3f ms", last.raybuilder_timings.mesh_compute_ms);
    ImGui::BulletText("update_bottom_ms: %.3f ms", last.raybuilder_timings.update_bottom_ms);
    ImGui::BulletText("update_top_ms: %.3f ms", last.raybuilder_timings.update_top_ms);
    ImGui::BulletText("raytrace_ms: %.3f ms", last.raytrace_ms);
    ImGui::BulletText("denoise_ms: %.3f ms", last.denoise_ms);
    ImGui::BulletText("bloom_ms: %.3f ms", last.bloom_ms);
    ImGui::BulletText("tonemap_ms: %.3f ms", last.tonemap_ms);
    ImGui::BulletText("total_ms: %.3f ms", last.total_ms);
    ImGui::BulletText("cpu_ms: %.3f ms", last.cpu_ms);

    if(!stats.empty() && ImGui::TreeNode("timing-plots"))
    {
        if(ImPlot::BeginPlot("##pathtracer_timings"))
        {
            std::vector<PBRPathTracer::statistics_t> values(stats.begin(), stats.end());
            auto max_axis_x = static_cast<double>(path_tracer->settings.timing_history_size);

            const double max_ms = std::max_element(values.begin(), values.end(), [](const auto &lhs, const auto &rhs) {
                                      return lhs.timings.total_ms < rhs.timings.total_ms;
                                  })->timings.total_ms;

            ImPlot::SetupAxes("frames", "ms", ImPlotAxisFlags_None, ImPlotAxisFlags_NoLabel);
            ImPlot::SetupAxesLimits(0, max_axis_x, 0, max_ms, ImPlotCond_Always);
            ImPlotSpec timing_spec(ImPlotProp_FillAlpha, 0.5f, ImPlotProp_Stride,
                                   static_cast<int>(sizeof(PBRPathTracer::statistics_t)));
            const auto *ptr = reinterpret_cast<double *>((uint8_t *) values.data() +
                                                         offsetof(PBRPathTracer::statistics_t, timings.total_ms));
            ImPlot::PlotShaded("total ms", ptr, static_cast<int>(values.size()), 0.0, 1.0, 0.0, timing_spec);
            ImPlot::EndPlot();
        }
        ImGui::TreePop();
    }
}

void draw_scene_renderer_settings_ui(const SceneRendererPtr &scene_renderer)
{
    // constexpr char window_name[] = "scene_renderer_settings";
    // scoped_child_window_t child_window(window_name);

    if(auto pbr_renderer = std::dynamic_pointer_cast<vierkant::PBRDeferred>(scene_renderer))
    {
        draw_scene_renderer_settings_ui_intern(pbr_renderer);
    }
    else if(auto path_tracer = std::dynamic_pointer_cast<vierkant::PBRPathTracer>(scene_renderer))
    {
        draw_scene_renderer_settings_ui_intern(path_tracer);
    }
}

void draw_scene_renderer_statistics_ui(const vierkant::SceneRendererPtr &scene_renderer)
{
    // constexpr char window_name[] = "scene_renderer_stats";
    // scoped_child_window_t child_window(window_name);

    if(auto pbr_renderer = std::dynamic_pointer_cast<vierkant::PBRDeferred>(scene_renderer))
    {
        draw_scene_renderer_statistics_ui_intern(pbr_renderer);
    }
    else if(auto path_tracer = std::dynamic_pointer_cast<vierkant::PBRPathTracer>(scene_renderer))
    {
        draw_scene_renderer_statistics_ui_intern(path_tracer);
    }
}

vierkant::Object3DPtr draw_scenegraph_ui_helper(const vierkant::Object3DPtr &obj,
                                                const std::set<vierkant::Object3DPtr> *selection,
                                                ImGuiTreeNodeFlags flags = 0)
{
    vierkant::Object3DPtr ret;

    // editor-layer objects (viewport-camera, gizmos) are tool-state, not scene-content
    if(obj->layers & vierkant::LAYER_EDITOR) { return ret; }

    ImGuiTreeNodeFlags node_flags = flags | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick;
    node_flags |= selection && selection->contains(obj) ? ImGuiTreeNodeFlags_Selected : 0;

    // push object id
    ImGui::PushID(static_cast<int>(obj->id()));
    bool is_enabled = obj->enabled;
    if(ImGui::Checkbox("", &is_enabled)) { obj->enabled = is_enabled; }
    ImGui::SameLine();

    if(!is_enabled) { ImGui::PushStyleColor(ImGuiCol_Text, gray); }

    bool is_sub_scene = obj->has_component<vierkant::subscene_component_t>();
    std::string obj_name_str = std::format("{}{}", obj->name, is_sub_scene ? " (read-only)" : "");

    if(obj->children.empty())
    {
        node_flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;// ImGuiTreeNodeFlags_Bullet
        ImGui::TreeNodeEx((void *) (uintptr_t) obj->id(), node_flags, "%s", obj_name_str.c_str());
        if(ImGui::IsItemClicked()) { ret = obj; }
    }
    else
    {
        bool is_open = ImGui::TreeNodeEx((void *) (uintptr_t) obj->id(), node_flags, "%s", obj_name_str.c_str());
        if(ImGui::IsItemClicked()) { ret = obj; }

        if(is_open)
        {
            for(auto &c: obj->children)
            {
                auto clicked_obj = draw_scenegraph_ui_helper(c, selection);
                if(!ret) { ret = clicked_obj; }
            }
            ImGui::TreePop();
        }
    }
    if(!is_enabled) { ImGui::PopStyleColor(); }
    ImGui::PopID();
    return ret;
}

void draw_scene_ui(const ScenePtr &scene, Object3DPtr &camera, std::set<vierkant::Object3DPtr> *selection,
                   std::optional<curve_selection_t> *curve_selection)
{
    // multiplier for environment light
    ImGui::SliderFloat("environment", &scene->environment_factor, 0.f, 5.f);

    ImGui::BeginTabBar("scene_tabs");
    if(ImGui::BeginTabItem("scenegraph"))
    {
        if(ImGui::BeginMenu("add"))
        {
            if(ImGui::Button("empty object"))
            {
                auto new_obj = scene->create_object();
                new_obj->name = spdlog::fmt_lib::format("blank_{}", new_obj->id() % 1000);
                scene->add_object(new_obj);
            }

            // a path of two points, for objects to follow
            if(ImGui::Button("path"))
            {
                auto path_obj = scene->create_object();
                path_obj->name = spdlog::fmt_lib::format("path_{}", path_obj->id() % 1000);
                path_obj->set_transform({});
                path_obj->add_component<vierkant::path_component_t>().curve.points = {
                        {.position = {0.f, 0.f, 0.f}}, {.position = {0.f, 0.f, -5.f}}};
                scene->add_object(path_obj);
            }

            ImGui::BeginDisabled(!scene->asset_provider()->has_mesh_factory());
            if(ImGui::BeginMenu("primitive"))
            {
                constexpr std::pair<vierkant::primitive_type, const char *> primitives[] = {
                        {vierkant::primitive_type::PLANE, "plane"},
                        {vierkant::primitive_type::BOX, "box"},
                        {vierkant::primitive_type::SPHERE, "sphere"},
                        {vierkant::primitive_type::CYLINDER, "cylinder"},
                        {vierkant::primitive_type::CAPSULE, "capsule"}};

                for(const auto &[type, label]: primitives)
                {
                    if(ImGui::Button(label))
                    {
                        if(auto new_object = scene->create_primitive_object(type))
                        {
                            new_object->name = spdlog::fmt_lib::format("{}_{}", label, new_object->id() % 1000);
                            scene->add_object(new_object);
                        }
                    }
                }
                ImGui::EndMenu();
            }

            // emitter, spawning physics-cubes from a disabled template-child
            if(ImGui::Button("emitter"))
            {
                auto emitter = scene->create_object();
                emitter->name = spdlog::fmt_lib::format("emitter_{}", emitter->id() % 1000);
                emitter->set_transform({});
                emitter->add_component<vierkant::emitter_component_t>({.burst = 25, .extents = glm::vec3(1.f)});

                if(auto tmpl = scene->create_primitive_object(vierkant::primitive_type::BOX))
                {
                    tmpl->name = "cube";
                    tmpl->enabled = false;
                    const auto &mesh = tmpl->get_component<vierkant::mesh_component_t>().mesh;
                    tmpl->add_component<vierkant::physics_component_t>(
                            {.shape = vierkant::collision::box_t{mesh->entries.front().bounding_box.half_extents()},
                             .mass = 1.f});
                    emitter->add_child(tmpl);
                }
                scene->add_object(emitter);
            }
            ImGui::EndDisabled();
            ImGui::EndMenu();
        }
        ImGui::Spacing();

        // draw a scrollable tree for all scene-objects
        ImGui::BeginChild("scrolling", ImVec2(0, 400), ImGuiChildFlags_ResizeY);
        auto clicked_obj = draw_scenegraph_ui_helper(scene->root(), selection, ImGuiTreeNodeFlags_DefaultOpen);
        ImGui::EndChild();

        // add / remove an object from selection
        if(clicked_obj && selection)
        {
            if(ImGui::IsKeyDown(ImGuiKey_LeftCtrl) || ImGui::IsKeyDown(ImGuiKey_RightCtrl))
            {
                if(selection->contains(clicked_obj)) { selection->erase(clicked_obj); }
                else
                {
                    selection->insert(clicked_obj);
                }
            }
            else
            {
                selection->clear();
                selection->insert(clicked_obj);
            }
        }
        ImGui::Separator();
        if(selection)
        {
            if(selection->size() == 1) { draw_object_ui(scene, *selection->begin(), camera, curve_selection); }
            else if(selection->size() > 1) { draw_selection_ui(scene, *selection); }
        }

        ImGui::EndTabItem();
    }
    if(ImGui::BeginTabItem("materials"))
    {
        auto *assets = scene->asset_provider().get();

        if(ImGui::Button("add material")) { assets->add_material({}); }
        ImGui::SameLine();
        if(ImGui::Button("prune unused")) { scene->prune_assets(); }

        // deferred mutations (avoid modifying the material-map mid-iteration)
        vierkant::MaterialId material_to_remove = vierkant::MaterialId::nil();
        std::optional<vierkant::material_t> material_to_add;

        for(const auto &mat_id: std::views::keys(assets->materials()))
        {
            auto &mat = *scene->asset_provider()->material(mat_id);

            auto draw_texture = [&scene, &mat](vierkant::TextureType type, const std::string &text) {
                if(const auto it = mat.texture_data.find(type); it != mat.texture_data.end())
                {
                    const auto &tex_data = it->second;

                    if(const auto img = scene->asset_provider()->texture({tex_data.texture_id, tex_data.sampler_id}))
                    {
                        constexpr uint32_t buf_size = 16;
                        char buf[buf_size];
                        const bool is_bc5 = img->format().format == VK_FORMAT_BC5_UNORM_BLOCK ||
                                            img->format().format == VK_FORMAT_BC5_SNORM_BLOCK;
                        const bool is_bc7 = img->format().format == VK_FORMAT_BC7_UNORM_BLOCK ||
                                            img->format().format == VK_FORMAT_BC7_SRGB_BLOCK;
                        snprintf(buf, buf_size, "%s", is_bc7 ? " - BC7" : is_bc5 ? " - BC5" : "");

                        auto w = ImGui::GetContentRegionAvail().x;
                        ImVec2 sz(w, w / (static_cast<float>(img->width()) / static_cast<float>(img->height())));
                        ImGui::BulletText("%s (%d x %d%s)", text.c_str(), img->width(), img->height(), buf);
                        ImGui::Image((ImTextureID) (img.get()), sz);
                        ImGui::Separator();
                    }
                    else
                    {
                        ImGui::Text("missing image: %s", tex_data.texture_id.str().c_str());
                    }
                }
            };
            auto mat_name = mat.name.empty() ? mat_id.str() : mat.name;

            if(ImGui::TreeNode(&mat, "%s", mat_name.c_str()))
            {
                if(ImGui::SmallButton("duplicate"))
                {
                    auto dup = mat;
                    dup.id = vierkant::MaterialId::random();
                    material_to_add = std::move(dup);
                }
                ImGui::SameLine();
                if(ImGui::SmallButton("remove")) { material_to_remove = mat_id; }

                draw_material_ui(mat, draw_texture);
                ImGui::Separator();
                ImGui::TreePop();
            }
        }

        if(material_to_add) { assets->add_material(std::move(*material_to_add)); }
        if(material_to_remove) { assets->remove_material(material_to_remove); }

        ImGui::EndTabItem();
    }

    if(ImGui::BeginTabItem("textures"))
    {
        constexpr float thumb_size = 80.0f;
        constexpr float thumb_padding = 4.0f;
        static vierkant::TextureId selected_texture_id = vierkant::TextureId::nil();

        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);

        const float cell_width = thumb_size + thumb_padding;
        const int cols = std::max(1, static_cast<int>(ImGui::GetContentRegionAvail().x / cell_width));

        // dedupe the composite-keyed store by texture-id; prefer the {id, nil} base representative
        std::map<vierkant::TextureId, vierkant::ImagePtr> unique_textures;
        for(const auto &[key, texture]: scene->asset_provider()->textures())
        {
            if(!unique_textures.contains(key.texture_id) || !key.sampler_id)
            {
                unique_textures[key.texture_id] = texture;
            }
        }

        int col = 0;
        for(const auto &[texture_id, texture]: unique_textures)
        {
            if(col > 0) { ImGui::SameLine(0.0f, thumb_padding); }

            ImGui::PushID(texture.get());
            const bool selected = (selected_texture_id == texture_id);
            if(selected)
            {
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2, 2));
                ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
            }

            if(ImGui::ImageButton("##t", reinterpret_cast<ImTextureID>(texture.get()), ImVec2(thumb_size, thumb_size)))
            {
                selected_texture_id = selected ? vierkant::TextureId::nil() : texture_id;
            }
            if(selected)
            {
                ImGui::PopStyleVar(2);
                ImGui::PopStyleColor();
            }

            if(ImGui::IsItemHovered())
            {
                ImGui::BeginTooltip();
                ImGui::TextUnformatted(texture_id.str().c_str());
                ImGui::Text("%d x %d", texture->width(), texture->height());
                ImGui::EndTooltip();
            }
            ImGui::PopID();

            if(++col >= cols) { col = 0; }
        }
        ImGui::PopStyleVar(2);

        if(const auto it = unique_textures.find(selected_texture_id); it != unique_textures.end())
        {
            const auto &[texture_id, texture] = *it;
            ImGui::Separator();

            constexpr uint32_t buf_size = 128;
            char buf[buf_size];
            const bool is_bc5 = texture->format().format == VK_FORMAT_BC5_UNORM_BLOCK ||
                                texture->format().format == VK_FORMAT_BC5_SNORM_BLOCK;
            const bool is_bc7 = texture->format().format == VK_FORMAT_BC7_UNORM_BLOCK ||
                                texture->format().format == VK_FORMAT_BC7_SRGB_BLOCK;
            snprintf(buf, buf_size, "%s", is_bc7 ? " - BC7" : is_bc5 ? " - BC5" : "");
            ImGui::BulletText("%d x %d%s", texture->width(), texture->height(), buf);
            ImGui::BulletText("mipmaps: %d - layers: %d", texture->num_mip_levels(), texture->num_layers());

            strcpy(buf, texture_id.str().c_str());
            ImGui::InputText("texture-id", buf, sizeof(buf), ImGuiInputTextFlags_ReadOnly);

            const float w = ImGui::GetContentRegionAvail().x;
            const ImVec2 sz(w, w / (static_cast<float>(texture->width()) / static_cast<float>(texture->height())));
            ImGui::Image(reinterpret_cast<ImTextureID>(texture.get()), sz);
        }
        ImGui::EndTabItem();// textures
    }
    if(ImGui::BeginTabItem("lights"))
    {
        auto *assets = scene->asset_provider().get();

        if(ImGui::Button("add light")) { assets->add_light({}); }
        ImGui::SameLine();
        if(ImGui::Button("add light-object"))
        {
            auto new_light = scene->create_lightsource();
            new_light->name = "light_" + std::to_string(new_light->id());
            new_light->set_global_transform(camera->global_transform());
            scene->add_object(new_light);
        }
        ImGui::SameLine();
        if(ImGui::Button("prune unused")) { scene->prune_assets(); }

        for(const auto &light_id: std::views::keys(assets->lights()))
        {
            auto &light = *assets->light(light_id);

            if(ImGui::TreeNode(&light, "%s", light.name.empty() ? "<unnamed>" : light.name.c_str()))
            {
                draw_light_ui(light);
                ImGui::Spacing();
                ImGui::Separator();
                ImGui::TreePop();
            }
        }
        ImGui::EndTabItem();
    }
    if(ImGui::BeginTabItem("cameras"))
    {
        if(ImGui::Button("add camera"))
        {
            auto new_cam = scene->create_camera();
            new_cam->name = "camera_" + std::to_string(new_cam->id());
            new_cam->set_global_transform(camera->global_transform());
            scene->add_object(new_cam);
        }

        // includes the editor-layer, so the viewport-camera is listed alongside the scene-cameras
        // and switching back to it is the same gesture as switching away
        auto visit_fn = [&camera](Object3D &obj) {
            if(!obj.has_component<camera_component_t>()) { return true; }

            // push object id
            ImGui::PushID(static_cast<int>(std::hash<vierkant::Object3D *>()(&obj)));
            if(ImGui::RadioButton("", &obj == camera.get())) { camera = obj.shared_from_this(); }
            ImGui::PopID();
            ImGui::SameLine();

            if(ImGui::TreeNode((void *) (uint64_t) obj.id(), "%s", obj.name.c_str()))
            {
                vierkant::gui::draw_camera_param_ui(obj.get_component<camera_component_t>());
                ImGui::Spacing();
                ImGui::Separator();
                ImGui::TreePop();
            }
            return true;
        };

        vierkant::LambdaVisitor visitor;
        visitor.traverse(*scene->root(), visit_fn);
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
}

bool draw_material_ui(vierkant::material_t &material,
                      const std::function<void(vierkant::TextureType, const std::string &)> &draw_texture_fn)
{
    bool changed = false;

    // name
    constexpr size_t buf_size = 4096;
    char text_buf[buf_size];

    // allow grabbing the materia-id
    strcpy(text_buf, material.id.str().c_str());
    ImGui::InputText("material-id", text_buf, sizeof(text_buf), ImGuiInputTextFlags_ReadOnly);

    strcpy(text_buf, material.name.c_str());
    if(ImGui::InputText("name", text_buf, IM_ARRAYSIZE(text_buf), ImGuiInputTextFlags_EnterReturnsTrue))
    {
        material.name = text_buf;
    }
    ImGui::Separator();

    auto tex_uuid_input = [&material, &text_buf, &changed](vierkant::TextureType type) {
        // reset buf
        *text_buf = 0;

        if(const auto it = material.texture_data.find(type); it != material.texture_data.end())
        {
            strcpy(text_buf, it->second.texture_id.str().c_str());
        }
        ImGui::PushID(static_cast<int>(type));
        if(ImGui::InputText("texture-id:", text_buf, buf_size, ImGuiInputTextFlags_EnterReturnsTrue))
        {
            changed = true;
            auto &tex_data = material.texture_data[type];
            tex_data.texture_id = TextureId::from_string(text_buf);

            // a hand-assigned raw texture has no realized sampler-permutation -> resolve to the {id, nil} base
            tex_data.sampler_id = SamplerId::nil();
        }
        ImGui::PopID();
    };

    // base color
    changed |= ImGui::ColorEdit4("base color", glm::value_ptr(material.base_color));
    tex_uuid_input(TextureType::Color);
    if(draw_texture_fn) { draw_texture_fn(TextureType::Color, "base color"); }

    // emissive color
    changed |= ImGui::ColorEdit3("emission color", glm::value_ptr(material.emission));
    changed |= ImGui::InputFloat("emissive strength", &material.emissive_strength);
    if(draw_texture_fn) { draw_texture_fn(vierkant::TextureType::Emission, "emission"); }
    tex_uuid_input(TextureType::Emission);

    // normalmap
    if(draw_texture_fn) { draw_texture_fn(vierkant::TextureType::Normal, "normals"); }
    tex_uuid_input(TextureType::Normal);

    ImGui::Separator();

    // roughness
    changed |= ImGui::SliderFloat("roughness", &material.roughness, 0.f, 1.f);

    // metalness
    changed |= ImGui::SliderFloat("metalness", &material.metalness, 0.f, 1.f);

    // occlusion
    changed |= ImGui::SliderFloat("occlusion", &material.occlusion, 0.f, 1.f);

    // ambient-occlusion / roughness / metalness
    if(draw_texture_fn) { draw_texture_fn(vierkant::TextureType::Ao_rough_metal, "occlusion / roughness / metalness"); }
    tex_uuid_input(TextureType::Ao_rough_metal);

    ImGui::Separator();

    ImGui::Text("blending/transmission");

    // blend-mode
    const char *blend_items[] = {"Opaque", "Blend", "Mask"};
    constexpr BlendMode blend_modes[] = {BlendMode::Opaque, BlendMode::Blend, BlendMode::Mask};
    int blend_mode_index = 0;

    for(auto blend_mode: blend_modes)
    {
        if(material.blend_mode == blend_mode) { break; }
        blend_mode_index++;
    }

    if(ImGui::Combo("blend-mode", &blend_mode_index, blend_items, IM_ARRAYSIZE(blend_items)))
    {
        material.blend_mode = blend_modes[blend_mode_index];
        changed = true;
    }

    if(material.blend_mode == BlendMode::Mask)
    {
        // alpha-cutoff
        changed |= ImGui::SliderFloat("alpha-cutoff", &material.alpha_cutoff, 0.f, 1.f);
    }

    // two-sided
    changed |= ImGui::Checkbox("two-sided", &material.twosided);

    // null-surface
    changed |= ImGui::Checkbox("null-surface", &material.null_surface);

    // transmission
    changed |= ImGui::SliderFloat("transmission", &material.transmission, 0.f, 1.f);
    if(draw_texture_fn) { draw_texture_fn(vierkant::TextureType::Transmission, "transmission"); }

    // diffuse (Lambertian) transmission (glTF KHR_materials_diffuse_transmission)
    changed |= ImGui::SliderFloat("diffuse_transmission", &material.diffuse_transmission, 0.f, 1.f);
    changed |= ImGui::ColorEdit3("diffuse_transmission_color", glm::value_ptr(material.diffuse_transmission_color));
    if(draw_texture_fn)
    {
        const auto &tex_data = material.texture_data;
        const auto f = tex_data.find(TextureType::DiffuseTransmission),
                   c = tex_data.find(TextureType::DiffuseTransmissionColor);
        const bool same = f != tex_data.end() && c != tex_data.end() && f->second.texture_id == c->second.texture_id;
        draw_texture_fn(TextureType::DiffuseTransmission,
                        same ? "diffuse_transmission" : "diffuse_transmission (factor)");
        if(!same) { draw_texture_fn(TextureType::DiffuseTransmissionColor, "diffuse_transmission (color)"); }
    }

    // attenuation distance
    changed |= ImGui::InputFloat("attenuation distance", &material.attenuation_distance);

    // attenuation color
    changed |= ImGui::ColorEdit3("attenuation color", glm::value_ptr(material.attenuation_color));

    // phase_asymmetry_g
    changed |= ImGui::SliderFloat("phase_asymmetry_g", &material.phase_asymmetry_g, -vierkant::MAX_PHASE_ASYMMETRY_G,
                                  vierkant::MAX_PHASE_ASYMMETRY_G);

    // scatter_factor
    changed |= ImGui::SliderFloat("scatter_factor", &material.scatter_factor, 0.f, 1.f);

    // scatter_color (multi-scatter albedo)
    changed |= ImGui::ColorEdit3("scatter_color", glm::value_ptr(material.scatter_color));

    // index of refraction - ior
    changed |= ImGui::SliderFloat("ior", &material.ior, 1.f, vierkant::MAX_IOR);

    // chromatic dispersion (glTF KHR_materials_dispersion)
    changed |= ImGui::SliderFloat("dispersion", &material.dispersion, 0.f, 1.f);

    // sheen
    ImGui::Separator();
    ImGui::Text("sheen");
    changed |= ImGui::ColorEdit3("sheen color", glm::value_ptr(material.sheen_color));
    changed |= ImGui::SliderFloat("sheen roughness", &material.sheen_roughness, 0.f, 1.f);

    // iridescence
    ImGui::Separator();
    ImGui::Text("iridescence");
    changed |= ImGui::SliderFloat("iridescence", &material.iridescence_factor, 0.f, 1.f);
    changed |= ImGui::InputFloat("iridescence-ior", &material.iridescence_ior);
    changed |= ImGui::InputFloat2("iridescence thickness", glm::value_ptr(material.iridescence_thickness_range));

    // clearcoat
    ImGui::Separator();
    ImGui::Text("clearcoat");
    changed |= ImGui::SliderFloat("clearcoat factor", &material.clearcoat_factor, 0.f, 1.f);
    changed |= ImGui::SliderFloat("clearcoat roughness", &material.clearcoat_roughness_factor, 0.f, 1.f);
    return changed;
}

bool draw_material_ui(const vierkant::ScenePtr &scene, const MaterialId &material_id)
{
    const float w = ImGui::GetContentRegionAvail().x;
    auto *material = scene->asset_provider()->material(material_id);

    auto draw_texture = [&scene, material, w](vierkant::TextureType type, const std::string &text) {
        if(const auto it = material->texture_data.find(type); it != material->texture_data.end())
        {
            const auto &tex_data = it->second;

            if(const auto img = scene->asset_provider()->texture({tex_data.texture_id, tex_data.sampler_id}))
            {
                constexpr uint32_t buf_size = 16;
                char buf[buf_size];
                const bool is_bc5 = img->format().format == VK_FORMAT_BC5_UNORM_BLOCK ||
                                    img->format().format == VK_FORMAT_BC5_SNORM_BLOCK;
                const bool is_bc7 = img->format().format == VK_FORMAT_BC7_UNORM_BLOCK ||
                                    img->format().format == VK_FORMAT_BC7_SRGB_BLOCK;
                snprintf(buf, buf_size, "%s", is_bc7 ? " - BC7" : is_bc5 ? " - BC5" : "");
                ImVec2 sz(w, w / (static_cast<float>(img->width()) / static_cast<float>(img->height())));
                ImGui::BulletText("%s (%d x %d%s)", text.c_str(), img->width(), img->height(), buf);
                ImGui::Image((ImTextureID) (img.get()), sz);
                ImGui::Separator();
            }
            else
            {
                ImGui::Text("missing image: %s", tex_data.texture_id.str().c_str());
            }
        }
    };

    return material && draw_material_ui(*material, draw_texture);
}

bool draw_light_ui(vierkant::lightsource_t &light)
{
    bool changed = false;

    constexpr size_t buf_size = 4096;
    char text_buf[buf_size];

    // allow grabbing the light-id
    strcpy(text_buf, light.id.str().c_str());
    ImGui::InputText("light-id", text_buf, sizeof(text_buf), ImGuiInputTextFlags_ReadOnly);

    strcpy(text_buf, light.name.c_str());
    if(ImGui::InputText("name", text_buf, IM_ARRAYSIZE(text_buf), ImGuiInputTextFlags_EnterReturnsTrue))
    {
        light.name = text_buf;
    }
    ImGui::Separator();

    const char *light_type_strings[] = {"Omni", "Spot", "Directional", "Rect", "Sphere", "Tube", "Disk"};
    constexpr vierkant::LightType light_types[] = {LightType::Omni, LightType::Spot,   LightType::Directional,
                                                   LightType::Rect, LightType::Sphere, LightType::Tube,
                                                   LightType::Disk};
    int light_type_index = 0;

    for(auto type: light_types)
    {
        if(light.type == type) { break; }
        light_type_index++;
    }

    if(ImGui::Combo("type", &light_type_index, light_type_strings, IM_ARRAYSIZE(light_type_strings)))
    {
        light.type = light_types[light_type_index];
        changed = true;
    }
    changed |= ImGui::ColorEdit3("color", glm::value_ptr(light.color));
    changed |= ImGui::InputFloat("intensity", &light.intensity);
    changed |= ImGui::InputFloat("range", &light.range);

    if(light.type == LightType::Spot)
    {
        changed |= ImGui::SliderAngle("inner_cone_angle", &light.inner_cone_angle, 0.f, 89.f);
        changed |= ImGui::SliderAngle("outer_cone_angle", &light.outer_cone_angle, 0.f, 89.f);
    }
    else if(light.type == LightType::Rect)
    {
        changed |= ImGui::InputFloat2("half_extents", glm::value_ptr(light.size));
    }
    else if(light.type == LightType::Sphere || light.type == LightType::Disk)
    {
        changed |= ImGui::InputFloat("radius", &light.size.x);
    }
    else if(light.type == LightType::Tube)
    {
        changed |= ImGui::InputFloat("radius", &light.size.x);
        changed |= ImGui::InputFloat("half_length", &light.size.y);
    }

    // projector-cookie: only Spot/Omni sample one, hide the field elsewhere so it cannot be authored
    if(light.type == LightType::Spot || light.type == LightType::Omni)
    {
        *text_buf = 0;
        if(light.cookie) { strcpy(text_buf, light.cookie->texture_id.str().c_str()); }

        if(ImGui::InputText("cookie texture-id", text_buf, buf_size, ImGuiInputTextFlags_EnterReturnsTrue))
        {
            // a hand-assigned raw texture has no realized sampler-permutation -> resolve to the {id, nil} base
            if(*text_buf)
            {
                vierkant::texture_data_t tex_data = {};
                tex_data.texture_id = vierkant::TextureId::from_string(text_buf);
                light.cookie = tex_data;
            }
            else
            {
                light.cookie.reset();
            }
            changed = true;
        }
    }
    return changed;
}

void draw_mesh_ui(const vierkant::ScenePtr &scene, const vierkant::Object3DPtr &object,
                  vierkant::mesh_component_t &mesh_component)
{
    const auto &mesh = mesh_component.mesh;
    const auto &material_ids = mesh_component.material_ids ? *mesh_component.material_ids : mesh->material_ids;

    if(!object || !mesh) { return; }

    size_t num_vertices = 0, num_faces = 0;

    for(const auto &e: mesh->entries)
    {
        num_vertices += e.num_vertices;
        num_faces += e.lods.empty() ? 0 : e.lods[0].num_indices / 3;
    }
    ImGui::Separator();
    ImGui::BulletText("mesh: %s", mesh->id.str().c_str());
    ImGui::BulletText("%zu positions", num_vertices);
    ImGui::BulletText("%zu faces", num_faces);
    ImGui::BulletText("%d bones", vierkant::nodes::num_nodes_in_hierarchy(mesh->root_bone));

    // mirror the bones as objects, so things can be attached to them via the scenegraph
    if(mesh->root_bone)
    {
        ImGui::SameLine();
        ImGui::BeginDisabled(vierkant::bone_mirror_root(*object) != nullptr);
        if(ImGui::Button("create bone-objects")) { scene->ensure_bone_mirror(*object); }
        ImGui::EndDisabled();
    }
    if(ImGui::Checkbox("receive decals", &mesh_component.receive_decals))
    {
        mark_dirty(object, flag_component_t::DIRTY_MESH);
    }
    ImGui::Separator();
    ImGui::Spacing();

    bool material_changed = false;

    // entries
    if(ImGui::TreeNode("entries", "entries (%zu)", mesh->entries.size()))
    {
        constexpr size_t buf_size = 64;
        char text_buf[buf_size];

        size_t entry_idx = 0;
        std::hash<vierkant::MeshConstPtr> hash;

        for(auto &e: mesh->entries)
        {
            bool entry_enabled = !mesh_component.entry_indices || mesh_component.entry_indices->contains(entry_idx);
            int mesh_id = static_cast<int>(hash(mesh));

            // push object id
            ImGui::PushID(static_cast<int>(mesh_id + entry_idx));
            if(ImGui::Checkbox("", &entry_enabled))
            {
                if(!mesh_component.entry_indices)
                {
                    mesh_component.entry_indices = std::unordered_set<uint32_t>();
                    for(uint32_t i = 0; i < mesh->entries.size(); ++i) { mesh_component.entry_indices->insert(i); }
                }
                if(entry_enabled) { mesh_component.entry_indices->insert(entry_idx); }
                else
                {
                    mesh_component.entry_indices->erase(entry_idx);
                }
                if(mesh_component.entry_indices->size() == mesh->entries.size()) { mesh_component.entry_indices = {}; }

                mark_dirty(object, flag_component_t::DIRTY_MESH);
            }
            ImGui::SameLine();

            if(!entry_enabled) { ImGui::PushStyleColor(ImGuiCol_Text, gray); }
            auto entry_name = e.name.empty() ? ("entry " + std::to_string(entry_idx)) : e.name;

            if(ImGui::TreeNodeEx((void *) (mesh_id + entry_idx), 0, "%s", entry_name.c_str()))
            {
                auto mesh_info_str =
                        spdlog::fmt_lib::format("positions: {}\nfaces: {}\nlods: {}\nmaterial_index: {}",
                                                e.num_vertices, e.lods[0].num_indices, e.lods.size(), e.material_index);
                ImGui::Text("%s", mesh_info_str.c_str());
                ImGui::Separator();

                auto material_id =
                        e.material_index < material_ids.size() ? material_ids[e.material_index] : MaterialId::nil();

                // assign a material-override, either picked from a list or pasted as an id
                auto assign_material = [&scene, &mesh_component, &material_id, &material_changed,
                                        &e](const vierkant::MaterialId &new_mat_id) {
                    // check if material is defined
                    if(scene->asset_provider()->material(new_mat_id))
                    {
                        // create material_id override, if necessary
                        if(!mesh_component.material_ids)
                        {
                            mesh_component.material_ids = mesh_component.mesh->material_ids;
                        }

                        // set new material-id as override
                        material_id = new_mat_id;

                        // avoid overflow, only ever grow (shrinking drops the other slots)
                        if(e.material_index >= mesh_component.material_ids->size())
                        {
                            mesh_component.material_ids->resize(e.material_index + 1);
                        }
                        mesh_component.material_ids.value()[e.material_index] = new_mat_id;
                        material_changed = true;
                    }
                };

                auto picked_id = material_id;
                if(draw_id_combo("material", picked_id, scene->asset_provider()->materials()))
                {
                    assign_material(picked_id);
                }

                strcpy(text_buf, material_id.str().c_str());
                if(ImGui::InputText("material_id", text_buf, sizeof(text_buf)))
                {
                    assign_material(vierkant::MaterialId::from_string(text_buf));
                }

                // material ui
                material_changed |= draw_material_ui(scene, material_id);
                ImGui::TreePop();
            }

            if(!entry_enabled) { ImGui::PopStyleColor(); }
            ImGui::PopID();
            entry_idx++;
        }
        ImGui::Separator();
        ImGui::TreePop();
    }

    // materials
    if(!mesh->entries.empty() && ImGui::TreeNode("materials", "materials (%zu)", material_ids.size()))
    {
        for(uint32_t i = 0; i < material_ids.size(); ++i)
        {
            const auto &mesh_material_id = material_ids[i];

            if(const auto *mat = scene->asset_provider()->material(mesh_material_id))
            {
                auto mat_name = mat->name.empty() ? std::to_string(i) : mat->name;

                if(mat && ImGui::TreeNode(mat, "%s", mat_name.c_str()))
                {
                    material_changed |= draw_material_ui(scene, mesh_material_id);
                    ImGui::Separator();
                    ImGui::TreePop();
                }
            }
            else
            {
                ImGui::Text("Not found: %d", i);
            }
        }
        ImGui::Separator();
        ImGui::TreePop();
    }

    if(material_changed) { mark_dirty(object, flag_component_t::DIRTY_MATERIAL); }

    // animation
    if(!mesh->node_animations.empty() && ImGui::TreeNode("animation") && object->has_component<animation_component_t>())
    {
        auto &animation_cmp = object->get_component<animation_component_t>();

        // animation index
        int animation_index = static_cast<int>(animation_cmp.index);

        std::vector<const char *> animation_items;
        for(auto &anim: mesh->node_animations) { animation_items.push_back(anim.name.c_str()); }

        if(ImGui::Combo("name", &animation_index, animation_items.data(), static_cast<int>(animation_items.size())))
        {
            animation_cmp.index = animation_index;
            if(mesh->node_animations.size() > animation_cmp.index)
            {
                animation_cmp.interpolation_mode = mesh->node_animations[animation_index].interpolation_mode;
            }
        }

        auto &animation = mesh->node_animations[animation_cmp.index];

        // animation speed
        auto speed = static_cast<float>(animation_cmp.animation_speed);
        if(ImGui::SliderFloat("speed", &speed, -3.f, 3.f)) { animation_cmp.animation_speed = speed; }
        ImGui::SameLine();
        if(ImGui::Checkbox("play", &animation_cmp.playing)) {}

        // interpolation-mode
        const char *interpolation_mode_items[] = {"Linear", "Step", "CubicSpline"};
        constexpr InterpolationMode interpolation_modes[] = {InterpolationMode::Linear, InterpolationMode::Step,
                                                             InterpolationMode::CubicSpline};
        int mode_index = 0;

        for(const auto mode: interpolation_modes)
        {
            if(animation_cmp.interpolation_mode == mode) { break; }
            mode_index++;
        }

        if(ImGui::Combo("interpolation", &mode_index, interpolation_mode_items, IM_ARRAYSIZE(interpolation_mode_items)))
        {
            animation_cmp.interpolation_mode = interpolation_modes[mode_index];
        }

        float current_time = static_cast<float>(animation_cmp.current_time) / animation.ticks_per_sec;
        float start_time = animation.start_time / animation.ticks_per_sec;
        float duration = animation.duration / animation.ticks_per_sec;

        // animation current time / max time
        if(ImGui::SliderFloat(("/ " + crocore::to_string(duration, 2) + " s").c_str(), &current_time, start_time,
                              start_time + duration))
        {
            animation_cmp.current_time = current_time * animation.ticks_per_sec;
        }
        ImGui::Separator();
        ImGui::TreePop();
    }
}

bool draw_transform(vierkant::transform_t &t, const std::string &label = "transform")
{
    bool changed = false;

    // transform
    if(ImGui::TreeNode(label.c_str()))
    {
        glm::vec3 position = t.translation;
        glm::vec3 rotation = glm::degrees(glm::eulerAngles(t.rotation));
        glm::vec3 scale = t.scale;

        constexpr char fmt[] = "%.4f";
        changed = ImGui::InputFloat3("position", glm::value_ptr(position), fmt);
        changed = ImGui::InputFloat3("rotation", glm::value_ptr(rotation), fmt) || changed;
        changed = ImGui::InputFloat3("scale", glm::value_ptr(scale), fmt) || changed;

        if(changed)
        {
            t.translation = position;
            t.rotation = glm::quat(glm::radians(rotation));
            t.scale = scale;
        }
        ImGui::TreePop();
    }
    return changed;
}

//! mesh-objects in the subtrees of 'objects', skipping editor-layer objects and sub-scenes
std::set<vierkant::Object3DPtr> collect_mesh_objects(const std::set<vierkant::Object3DPtr> &objects)
{
    std::set<vierkant::Object3DPtr> ret;
    vierkant::LambdaVisitor visitor;

    for(const auto &object: objects)
    {
        visitor.traverse(*object, [&ret](vierkant::Object3D &obj) -> bool {
            if(obj.layers & vierkant::LAYER_EDITOR) { return false; }

            auto *subscene_cmp = obj.get_component_ptr<vierkant::subscene_component_t>();
            if(subscene_cmp && subscene_cmp->scene_id) { return false; }

            auto *mesh_cmp = obj.get_component_ptr<vierkant::mesh_component_t>();
            if(mesh_cmp && mesh_cmp->mesh) { ret.insert(obj.shared_from_this()); }
            return true;
        });
    }
    return ret;
}

//! assign one material to all slots of all provided mesh-objects
void draw_material_assign_ui(const vierkant::ScenePtr &scene, const std::set<vierkant::Object3DPtr> &mesh_objects)
{
    ImGui::Text("%zu mesh objects", mesh_objects.size());

    // preview a material shared by all slots of all meshes, nil otherwise
    std::optional<vierkant::MaterialId> common_id;
    for(const auto &object: mesh_objects)
    {
        const auto &mesh_cmp = object->get_component<vierkant::mesh_component_t>();
        for(const auto &id: mesh_cmp.material_ids ? *mesh_cmp.material_ids : mesh_cmp.mesh->material_ids)
        {
            if(!common_id) { common_id = id; }
            else if(*common_id != id) { common_id = vierkant::MaterialId::nil(); }
        }
    }
    auto picked_id = common_id.value_or(vierkant::MaterialId::nil());

    ImGui::BeginDisabled(mesh_objects.empty());
    if(draw_id_combo("material", picked_id, scene->asset_provider()->materials()))
    {
        for(const auto &object: mesh_objects)
        {
            auto &mesh_cmp = object->get_component<vierkant::mesh_component_t>();
            mesh_cmp.material_ids = std::vector<vierkant::MaterialId>(mesh_cmp.mesh->material_ids.size(), picked_id);
            mark_dirty(object, flag_component_t::DIRTY_MATERIAL);
        }
    }
    ImGui::EndDisabled();
}

void draw_selection_ui(const vierkant::ScenePtr &scene, const std::set<vierkant::Object3DPtr> &selection)
{
    constexpr char window_name[] = "selection";
    scoped_child_window_t child_window(window_name);

    ImGui::Text("%zu objects selected", selection.size());
    ImGui::Separator();
    draw_material_assign_ui(scene, collect_mesh_objects(selection));
}

//! a new point at 'index': the middle of the segment it splits, or one step on from the last point
static vierkant::curve_point_t new_curve_point(const vierkant::curve_t &curve, size_t index)
{
    const auto &points = curve.points;
    const bool splits_segment = points.size() >= 2 && (index < points.size() || curve.closed);
    if(splits_segment)
    {
        const auto s = vierkant::bake_curve(curve).segments[index - 1];
        return {.position = (s[0] + 3.f * s[1] + 3.f * s[2] + s[3]) / 8.f};
    }
    if(points.size() >= 2) { return {.position = 2.f * points.back().position - points[points.size() - 2].position}; }
    if(points.size() == 1) { return {.position = points.back().position + glm::vec3(1.f, 0.f, 0.f)}; }
    return {};
}

//! points and handles of a curve. 'camera' and 'curve_selection' are optional
static void draw_curve_ui(const vierkant::Object3DPtr &object, vierkant::curve_t &curve,
                          const vierkant::Object3DPtr &camera, std::optional<curve_selection_t> *curve_selection)
{
    auto &points = curve.points;
    std::optional<size_t> insert_at, remove_at;

    // world-space position for a new point
    std::optional<glm::vec3> insert_position;

    // the selected point of this curve
    std::optional<size_t> selected_index;
    if(curve_selection && *curve_selection && (*curve_selection)->object == object)
    {
        selected_index = (*curve_selection)->index;
    }

    ImGui::Checkbox("closed", &curve.closed);

    if(ImGui::TreeNodeEx(&curve, ImGuiTreeNodeFlags_DefaultOpen, "points: %d", static_cast<int>(points.size())))
    {
        // auto-handles are shown as they are resolved
        const auto handles = vierkant::curve_handles(curve);

        for(size_t i = 0; i < points.size(); ++i)
        {
            auto &p = points[i];
            ImGui::PushID(static_cast<int>(i));

            const bool is_open = ImGui::TreeNodeEx("##point", selected_index == i ? ImGuiTreeNodeFlags_Selected : 0,
                                                   "point %d", static_cast<int>(i));
            if(ImGui::IsItemClicked() && curve_selection)
            {
                *curve_selection = curve_selection_t{object, i, CurvePart::Point};
            }

            if(is_open)
            {
                ImGui::InputFloat3("position", glm::value_ptr(p.position));

                // keep the shape: a free point starts with the handles it had
                if(bool auto_handles = p.auto_handles; ImGui::Checkbox("auto handles", &auto_handles))
                {
                    if(!auto_handles) { std::tie(p.in_handle, p.out_handle) = handles[i]; }
                    p.auto_handles = auto_handles;
                }

                auto [in_handle, out_handle] = p.auto_handles ? handles[i] : std::pair(p.in_handle, p.out_handle);
                ImGui::BeginDisabled(p.auto_handles);
                if(ImGui::InputFloat3("in handle", glm::value_ptr(in_handle))) { p.in_handle = in_handle; }
                if(ImGui::InputFloat3("out handle", glm::value_ptr(out_handle))) { p.out_handle = out_handle; }
                ImGui::EndDisabled();

                if(ImGui::Button("insert after")) { insert_at = i + 1; }
                ImGui::SameLine();
                if(ImGui::Button("remove")) { remove_at = i; }
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        if(ImGui::Button("add point")) { insert_at = points.size(); }

        // after the selected point, or at the end
        if(camera)
        {
            ImGui::SameLine();
            if(ImGui::Button("add point at view"))
            {
                insert_at = selected_index ? *selected_index + 1 : points.size();
                insert_position = camera->global_transform().translation;
            }
        }
        ImGui::TreePop();
    }

    // indices move, the selection of this curve is gone
    if(remove_at)
    {
        points.erase(points.begin() + static_cast<ptrdiff_t>(*remove_at));
        if(selected_index) { curve_selection->reset(); }
    }
    else if(insert_at)
    {
        points.insert(points.begin() + static_cast<ptrdiff_t>(*insert_at), new_curve_point(curve, *insert_at));
        if(insert_position)
        {
            set_curve_part_position(curve, object->global_transform(), *insert_at, CurvePart::Point, *insert_position);
        }
        if(curve_selection) { *curve_selection = curve_selection_t{object, *insert_at, CurvePart::Point}; }
    }
}

//! checked checkbox for a present component, returns false once unchecked
static bool keep_component(const char *label)
{
    bool keep = true;
    ImGui::Checkbox(label, &keep);
    return keep;
}

//! app component: a remove-checkbox, then draw_component_ui(T &) if the UI header has one
template<typename T>
static void draw_extra_component_ui(Object3D &object)
{
    if(!component_exists<T>(object)) { return; }
    if(!keep_component(component_traits<T>::id))
    {
        object.remove_component<T>();
        return;
    }
    if constexpr(requires(T &cmp) { draw_component_ui(cmp); })
    {
        ImGui::PushID(component_traits<T>::id);
        draw_component_ui(object.get_component<T>());
        ImGui::PopID();
    }
}

void draw_object_ui(const vierkant::ScenePtr &scene, const Object3DPtr &object, vierkant::Object3DPtr &camera,
                    std::optional<curve_selection_t> *curve_selection)
{
    constexpr char window_name[] = "object";
    scoped_child_window_t child_window(window_name);

    // name
    constexpr size_t buf_size = 4096;
    char text_buf[buf_size];
    strcpy(text_buf, object->name.c_str());

    if(ImGui::InputText("name", text_buf, IM_ARRAYSIZE(text_buf), ImGuiInputTextFlags_EnterReturnsTrue))
    {
        object->name = text_buf;
    }
    ImGui::BulletText("id: %d", object->id());
    ImGui::Separator();

    // groups: act on mesh-objects in the subtree
    if(!object->children.empty())
    {
        auto mesh_objects = collect_mesh_objects({object});
        bool has_mesh_children = mesh_objects.size() > mesh_objects.count(object);

        if(has_mesh_children && ImGui::TreeNode("children"))
        {
            draw_material_assign_ui(scene, mesh_objects);
            ImGui::TreePop();
        }
    }

    // bounds
    if(ImGui::TreeNode("bounds (m)"))
    {
        auto aabb = object->aabb().transform(object->global_transform());
        float w = aabb.width(), h = aabb.height(), d = aabb.depth();
        bool change = ImGui::InputFloat("width", &w);
        change |= ImGui::InputFloat("height", &h);
        change |= ImGui::InputFloat("depth", &d);
        if(change && object->transform())
        {
            auto local = *object->transform();
            local.scale *= glm::vec3(w / aabb.width(), h / aabb.height(), d / aabb.depth());
            object->set_transform(local);
        }
        ImGui::TreePop();
    }

    // transform
    if(object->transform())
    {
        // draw_transform edits in place, so operate on a copy and write it back through the setter
        auto transform = *object->transform();
        if(draw_transform(transform)) { object->set_transform(transform); }

        // channels marked world-space ignore the parent, so the values above are not all relative
        uint8_t space = object->transform_space();
        const uint8_t prev_space = space;

        auto space_checkbox = [&space](const char *label, uint8_t flag) {
            bool absolute = space & flag;
            if(ImGui::Checkbox(label, &absolute))
            {
                space = static_cast<uint8_t>(absolute ? (space | flag) : (space & ~flag));
            }
        };
        space_checkbox("world T", vierkant::transform_component_t::ABSOLUTE_TRANSLATION);
        ImGui::SameLine();
        space_checkbox("world R", vierkant::transform_component_t::ABSOLUTE_ROTATION);
        ImGui::SameLine();
        space_checkbox("world S", vierkant::transform_component_t::ABSOLUTE_SCALE);

        if(space != prev_space)
        {
            // re-interpreting the stored channels would teleport the object, convert instead
            const auto global = object->global_transform();
            object->set_transform_space(space);
            object->set_global_transform(global);
        }
    }

    // components: listed below when present, unchecking removes them
    bool can_add = false;
    for_each_component_type([&]<typename T>(std::type_identity<T>) {
        can_add |= component_addable<T> && !component_exists<T>(*object);
    });
    if(can_add && ImGui::BeginCombo("##add_component", "add component"))
    {
        for_each_component_type([&]<typename T>(std::type_identity<T>) {
            if(component_addable<T> && !component_exists<T>(*object) && ImGui::Selectable(component_traits<T>::id))
            {
                component_add<T>(*object);
            }
        });
        ImGui::EndCombo();
    }

    // lightsource-component: references a lightsource-asset by id
    bool light_changed = false;
    bool has_light = object->has_component<vierkant::lightsource_component_t>();
    if(has_light && !keep_component("lightsource"))
    {
        object->remove_component<vierkant::lightsource_component_t>();
        has_light = false;
        light_changed = true;
    }
    if(has_light)
    {
        auto &light_cmp = object->get_component<vierkant::lightsource_component_t>();

        light_changed |= draw_id_combo("light", light_cmp.light_id, scene->asset_provider()->lights());

        strcpy(text_buf, light_cmp.light_id.str().c_str());
        if(ImGui::InputText("light-id", text_buf, sizeof(text_buf), ImGuiInputTextFlags_EnterReturnsTrue))
        {
            light_cmp.light_id = vierkant::LightId::from_string(text_buf);
            light_changed = true;
        }

        if(auto *light_asset = scene->asset_provider()->light(light_cmp.light_id))
        {
            if(ImGui::TreeNode(light_asset, "%s", light_asset->name.empty() ? "<unnamed>" : light_asset->name.c_str()))
            {
                light_changed |= draw_light_ui(*light_asset);
                ImGui::TreePop();
            }
        }
    }

    if(light_changed) { mark_dirty(object, flag_component_t::DIRTY_LIGHT); }

    // camera-component: the camera in use has to stay a camera
    if(object->has_component<vierkant::camera_component_t>())
    {
        ImGui::BeginDisabled(object == camera);
        const bool keep_camera = keep_component("camera");
        ImGui::SameLine();
        if(ImGui::Button("view through")) { camera = object; }
        ImGui::EndDisabled();

        if(keep_camera)
        {
            auto &cam_cmp = object->get_component<vierkant::camera_component_t>();
            ImGui::PushID(&cam_cmp);
            draw_camera_param_ui(cam_cmp);
            ImGui::PopID();
        }
        else
        {
            object->remove_component<vierkant::camera_component_t>();
        }
    }

    // decal-component: projects a material onto the surfaces inside the object's box
    bool has_decal = object->has_component<vierkant::decal_component_t>();
    if(has_decal && !keep_component("decal"))
    {
        object->remove_component<vierkant::decal_component_t>();
        has_decal = false;
    }
    if(has_decal)
    {
        auto &decal_cmp = object->get_component<vierkant::decal_component_t>();
        ImGui::PushID(&decal_cmp);
        draw_id_combo("material", decal_cmp.material, scene->asset_provider()->materials());

        // only these material-channels are taken from the decal
        auto channel_checkbox = [&decal_cmp](const char *label, vierkant::TextureType type) {
            const auto bit = static_cast<uint32_t>(type);
            bool enabled = decal_cmp.channels & bit;
            if(ImGui::Checkbox(label, &enabled)) { decal_cmp.channels ^= bit; }
        };
        channel_checkbox("color", vierkant::TextureType::Color);
        ImGui::SameLine();
        channel_checkbox("normal", vierkant::TextureType::Normal);
        ImGui::SameLine();
        channel_checkbox("ao/rough/metal", vierkant::TextureType::Ao_rough_metal);
        ImGui::SameLine();
        channel_checkbox("emission", vierkant::TextureType::Emission);

        ImGui::SliderFloat("albedo mix", &decal_cmp.albedo_mix, 0.f, 1.f);
        ImGui::SliderFloat("normal fade", &decal_cmp.normal_fade, 0.f, 1.f);
        ImGui::DragFloat("upper fade", &decal_cmp.upper_fade, .01f, 0.f, 16.f);
        ImGui::DragFloat("lower fade", &decal_cmp.lower_fade, .01f, 0.f, 16.f);
        ImGui::InputInt("sort order", &decal_cmp.sort_order);
        ImGui::PopID();
    }

    // lifetime-component: removes its object when it runs out
    if(auto *lifetime_cmp = object->get_component_ptr<vierkant::lifetime_component_t>())
    {
        if(!keep_component("lifetime")) { object->remove_component<vierkant::lifetime_component_t>(); }
        else
        {
            ImGui::SameLine();
            ImGui::InputDouble("remaining (s)", &lifetime_cmp->remaining, 0.0, 0.0, "%.2f");
        }
    }

    // emitter-component: spawns clones of the object's disabled children
    bool has_emitter = object->has_component<vierkant::emitter_component_t>();
    if(has_emitter && !keep_component("emitter"))
    {
        object->remove_component<vierkant::emitter_component_t>();
        has_emitter = false;
    }
    if(has_emitter)
    {
        auto &emitter_cmp = object->get_component<vierkant::emitter_component_t>();
        ImGui::SameLine();
        if(ImGui::Button("emit")) { emitter_cmp.emit(); }

        const auto num_templates = std::ranges::count_if(object->children, [](const auto &c) { return !c->enabled; });
        if(ImGui::TreeNodeEx(&emitter_cmp, ImGuiTreeNodeFlags_DefaultOpen, "templates: %d",
                             static_cast<int>(num_templates)))
        {
            if(ImGui::InputDouble("rate (1/s)", &emitter_cmp.rate, 0.0, 0.0, "%.2f"))
            {
                emitter_cmp.rate = std::max(emitter_cmp.rate, 0.0);
            }

            int burst = static_cast<int>(emitter_cmp.burst);
            if(ImGui::InputInt("burst", &burst)) { emitter_cmp.burst = static_cast<uint32_t>(std::max(burst, 0)); }

            ImGui::InputFloat3("extents", glm::value_ptr(emitter_cmp.extents));

            // a new seed restarts the random-sequence
            int seed = static_cast<int>(emitter_cmp.seed);
            if(ImGui::InputInt("seed", &seed))
            {
                emitter_cmp.seed = static_cast<uint32_t>(seed);
                emitter_cmp.rng.reset();
            }

            bool has_clone_lifetime = emitter_cmp.lifetime.has_value();
            if(ImGui::Checkbox("clone lifetime", &has_clone_lifetime))
            {
                emitter_cmp.lifetime = has_clone_lifetime ? std::optional(glm::vec2(1.f)) : std::nullopt;
            }
            if(emitter_cmp.lifetime)
            {
                ImGui::SameLine();
                ImGui::InputFloat2("##clone_lifetime", &emitter_cmp.lifetime->x, "%.2f s");
            }

            bool has_clone_speed = emitter_cmp.speed.has_value();
            if(ImGui::Checkbox("clone speed", &has_clone_speed))
            {
                emitter_cmp.speed = has_clone_speed ? std::optional(glm::vec2(5.f)) : std::nullopt;
            }
            if(emitter_cmp.speed)
            {
                ImGui::SameLine();
                ImGui::InputFloat2("##clone_speed", &emitter_cmp.speed->x, "%.2f m/s");
                ImGui::InputFloat3("direction", glm::value_ptr(emitter_cmp.direction));
                ImGui::SliderAngle("cone angle", &emitter_cmp.cone_angle, 0.f, 180.f);
            }

            bool has_clone_angular_speed = emitter_cmp.angular_speed.has_value();
            if(ImGui::Checkbox("clone angular speed", &has_clone_angular_speed))
            {
                emitter_cmp.angular_speed = has_clone_angular_speed ? std::optional(glm::vec2(1.f)) : std::nullopt;
            }
            if(emitter_cmp.angular_speed)
            {
                ImGui::SameLine();
                ImGui::InputFloat2("##clone_angular_speed", &emitter_cmp.angular_speed->x, "%.2f rad/s");
            }
            ImGui::TreePop();
        }
    }

    // references to the object itself make no sense
    auto not_self = [&object](const Object3D &obj) { return &obj != object.get(); };

    // look-at-component: turns the object towards a target
    if(auto *look_at_cmp = object->get_component_ptr<vierkant::look_at_component_t>())
    {
        if(!keep_component("look_at")) { object->remove_component<vierkant::look_at_component_t>(); }
        else
        {
            ImGui::PushID("look_at");
            draw_object_ref_combo(scene, "target", look_at_cmp->target, not_self);
            ImGui::InputFloat3("point", glm::value_ptr(look_at_cmp->point));
            ImGui::InputFloat3("up", glm::value_ptr(look_at_cmp->up));
            ImGui::Checkbox("auto focus", &look_at_cmp->auto_focus);
            ImGui::PopID();
        }
    }

    // path-component: a curve in the object's space
    if(auto *path_cmp = object->get_component_ptr<vierkant::path_component_t>())
    {
        if(!keep_component("path")) { object->remove_component<vierkant::path_component_t>(); }
        else
        {
            ImGui::PushID("path");
            draw_curve_ui(object, path_cmp->curve, camera, curve_selection);
            ImGui::PopID();
        }
    }

    // follow-path-component: moves the object along a path
    if(auto *follow_cmp = object->get_component_ptr<vierkant::follow_path_component_t>())
    {
        if(!keep_component("follow_path")) { object->remove_component<vierkant::follow_path_component_t>(); }
        else
        {
            ImGui::PushID("follow_path");
            draw_object_ref_combo(scene, "path", follow_cmp->path, [&not_self](const Object3D &obj) {
                return not_self(obj) && obj.has_component<vierkant::path_component_t>();
            });
            if(ImGui::InputFloat("duration (s)", &follow_cmp->duration))
            {
                follow_cmp->duration = std::max(follow_cmp->duration, 0.f);
            }
            if(ImGui::InputFloat("ease in (s)", &follow_cmp->ease_in))
            {
                follow_cmp->ease_in = std::max(follow_cmp->ease_in, 0.f);
            }
            if(ImGui::InputFloat("ease out (s)", &follow_cmp->ease_out))
            {
                follow_cmp->ease_out = std::max(follow_cmp->ease_out, 0.f);
            }
            ImGui::Checkbox("loop", &follow_cmp->loop);
            ImGui::SameLine();
            ImGui::Checkbox("orient", &follow_cmp->orient);

            // playback. at the end of a path without loop, play starts again
            if(ImGui::Button(follow_cmp->playing ? "pause" : "play"))
            {
                follow_cmp->playing = !follow_cmp->playing;
                auto &t = follow_cmp->current_time;
                const bool backwards = scene->animation_speed < 0.0;
                if(follow_cmp->playing && !follow_cmp->loop)
                {
                    if(!backwards && t >= follow_cmp->duration) { t = 0.f; }
                    if(backwards && t <= 0.f) { t = follow_cmp->duration; }
                }
            }
            if(scene->animation_speed == 0.0)
            {
                ImGui::SameLine();
                ImGui::TextColored(gray, "scene paused");
            }

            // scrub: the follower moves also while not playing
            ImGui::SliderFloat("time (s)", &follow_cmp->current_time, 0.f, follow_cmp->duration, "%.2f");

            ImGui::PopID();
        }
    }

    // physics-component: removal is deferred, the PhysicsScene releases the body first
    bool has_physics = component_exists<vierkant::physics_component_t>(*object);
    if(has_physics && !keep_component("physics"))
    {
        object->get_component<vierkant::physics_component_t>().mode = physics_component_t::REMOVE;
        has_physics = false;
    }

    if(has_physics)
    {
        vierkant::object_component auto &phys_cmp = object->get_component<vierkant::physics_component_t>();

        ImGui::SameLine();
        if(ImGui::TreeNodeEx(&phys_cmp, ImGuiTreeNodeFlags_DefaultOpen, "mass: %.2f", phys_cmp.mass))
        {
            // constraints reference bodies by object-id
            if(const auto *id_cmp = object->get_component_ptr<vierkant::id_component_t>())
            {
                strcpy(text_buf, id_cmp->id.str().c_str());
                ImGui::InputText("object-id", text_buf, sizeof(text_buf), ImGuiInputTextFlags_ReadOnly);
            }
            else if(ImGui::Button("assign object-id")) { object->add_component<vierkant::id_component_t>(); }

            bool change = false;

            const char *shape_items[] = {"None", "Plane", "Box", "Sphere", "Cylinder", "Capsule", "Mesh"};
            int shape_index = 0;

            std::visit(
                    [&shape_index](auto &&shape) {
                        using T = std::decay_t<decltype(shape)>;
                        if constexpr(std::is_same_v<T, collision::plane_t>) { shape_index = 1; }
                        if constexpr(std::is_same_v<T, collision::box_t>) { shape_index = 2; }
                        if constexpr(std::is_same_v<T, collision::sphere_t>) { shape_index = 3; }
                        if constexpr(std::is_same_v<T, collision::cylinder_t>) { shape_index = 4; }
                        if constexpr(std::is_same_v<T, collision::capsule_t>) { shape_index = 5; }
                        if constexpr(std::is_same_v<T, collision::mesh_t>) { shape_index = 6; }
                    },
                    phys_cmp.shape);
            if(ImGui::Combo("shape", &shape_index, shape_items, IM_ARRAYSIZE(shape_items)))
            {
                auto aabb = object->aabb().valid() ? object->aabb() : vierkant::AABB(-glm::vec3(.5f), glm::vec3(.5f));
                change = true;
                bool need_shape_transform = true;

                switch(shape_index)
                {
                    case 0:
                        phys_cmp.shape = collision::none_t();
                        need_shape_transform = false;
                        break;
                    case 1: phys_cmp.shape = collision::plane_t(); break;
                    case 2: phys_cmp.shape = collision::box_t({aabb.half_extents()}); break;
                    case 3: phys_cmp.shape = collision::sphere_t({glm::compMax(aabb.half_extents())}); break;
                    case 4:
                        phys_cmp.shape = collision::cylinder_t({glm::compMax(aabb.half_extents().xz()), aabb.height()});
                        break;
                    case 5:
                    {
                        // capsule_t::height denotes the cylinder-section only, caps add another 2 * radius
                        float radius = glm::compMax(aabb.half_extents().xz());
                        phys_cmp.shape = collision::capsule_t({radius, std::max(0.f, aabb.height() - 2.f * radius)});
                        break;
                    }
                    case 6:
                        phys_cmp.shape.emplace<collision::mesh_t>();
                        need_shape_transform = false;
                        break;
                    default: break;
                }

                if(need_shape_transform)
                {
                    phys_cmp.shape_transform.emplace();
                    phys_cmp.shape_transform->translation += aabb.center() * object->global_transform().scale;
                }
                else
                {
                    phys_cmp.shape_transform.reset();
                }
            }

            std::visit(
                    [&change, &phys_cmp](auto &&shape) mutable {
                        using T = std::decay_t<decltype(shape)>;
                        if constexpr(std::is_same_v<T, CollisionShapeId>) { return; }
                        if constexpr(std::is_same_v<T, collision::plane_t>)
                        {
                            change |= ImGui::InputFloat4("coefficients", glm::value_ptr(shape.coefficients));
                            change |= ImGui::InputFloat("half_extent", &shape.half_extent);
                        }
                        if constexpr(std::is_same_v<T, collision::box_t>)
                        {
                            change |= ImGui::InputFloat3("half-extents", &shape.half_extents.x);
                        }
                        if constexpr(std::is_same_v<T, collision::sphere_t>)
                        {
                            change |= ImGui::InputFloat("radius", &shape.radius);
                        }
                        if constexpr(std::is_same_v<T, collision::cylinder_t> ||
                                     std::is_same_v<T, collision::capsule_t>)
                        {
                            change |= ImGui::InputFloat("radius", &shape.radius);
                            change |= ImGui::InputFloat("height", &shape.height);
                        }
                        if constexpr(std::is_same_v<T, collision::mesh_t>)
                        {
                            change |= ImGui::Checkbox("convex_hull", &shape.convex_hull);

                            int lod_bias = shape.lod_bias;
                            if(ImGui::InputInt("lod-bias", &lod_bias))
                            {
                                change = true;
                                shape.lod_bias = static_cast<uint32_t>(lod_bias);
                            }
                        }

                        bool has_offset = phys_cmp.shape_transform.has_value();
                        if(ImGui::Checkbox("offset", &has_offset))
                        {
                            if(has_offset) { phys_cmp.shape_transform = vierkant::transform_t{}; }
                            else
                            {
                                phys_cmp.shape_transform = {};
                            }
                        }

                        if(phys_cmp.shape_transform)
                        {
                            ImGui::SameLine();
                            change |= draw_transform(*phys_cmp.shape_transform);
                        }
                    },
                    phys_cmp.shape);

            change |= ImGui::InputFloat("mass", &phys_cmp.mass);
            change |= ImGui::InputFloat("friction", &phys_cmp.friction);
            change |= ImGui::InputFloat("restitution", &phys_cmp.restitution);
            change |= ImGui::InputFloat("linear_damping", &phys_cmp.linear_damping);
            change |= ImGui::InputFloat("angular_damping", &phys_cmp.angular_damping);

            // read back from the simulation each frame, an edit re-creates the body with it
            change |= ImGui::InputFloat3("linear_velocity", glm::value_ptr(phys_cmp.linear_velocity));
            change |= ImGui::InputFloat3("angular_velocity", glm::value_ptr(phys_cmp.angular_velocity));
            change |= ImGui::Checkbox("kinematic", &phys_cmp.kinematic);
            change |= ImGui::Checkbox("sensor", &phys_cmp.sensor);
            bool is_character = phys_cmp.character.has_value();
            if(ImGui::Checkbox("character", &is_character))
            {
                change = true;
                if(is_character) { phys_cmp.character = vierkant::character_t{}; }
                else
                {
                    phys_cmp.character = {};
                }
            }

            if(phys_cmp.character)
            {
                auto &character = *phys_cmp.character;
                ImGui::SameLine();
                if(ImGui::TreeNodeEx(&character, ImGuiTreeNodeFlags_DefaultOpen, "max_speed: %.2f",
                                     character.max_speed))
                {
                    // consumed when creating the body, requires a rebuild
                    change |= ImGui::SliderAngle("max_slope_angle", &character.max_slope_angle, 0.f, 89.f);

                    // locomotion-tuning is consumed each frame. deliberately not folded into 'change':
                    // a rebuild would drop velocity and ground-state while dragging a slider
                    ImGui::InputFloat("max_speed", &character.max_speed);
                    ImGui::InputFloat("t_accel_ground", &character.t_accel_ground);
                    ImGui::InputFloat("t_accel_air", &character.t_accel_air);
                    ImGui::InputFloat("max_accel_ground", &character.max_accel_ground);
                    ImGui::InputFloat("max_accel_air", &character.max_accel_air);
                    ImGui::InputFloat("jump_height", &character.jump_height);
                    ImGui::InputFloat("coyote_time", &character.coyote_time);
                    ImGui::InputFloat("eye_height", &character.eye_height);
                    ImGui::TreePop();
                }
            }
            if(change) { phys_cmp.mode = physics_component_t::UPDATE; };

            auto *constraint_cmp = object->get_component_ptr<vierkant::constraint_component_t>();

            if(ImGui::Button("add constraint"))
            {
                change = true;
                constraint_cmp =
                        constraint_cmp ? constraint_cmp : &object->add_component<vierkant::constraint_component_t>();
                assert(constraint_cmp);
                auto &new_constraint = constraint_cmp->body_constraints.emplace_back();
                const auto *id_cmp = object->get_component_ptr<vierkant::id_component_t>();
                new_constraint.body_id1 = id_cmp ? id_cmp->id : object->add_component<vierkant::id_component_t>().id;
            }

            if(constraint_cmp)
            {
                auto body_constraint_it = constraint_cmp->body_constraints.begin();
                while(body_constraint_it != constraint_cmp->body_constraints.end())
                {
                    auto &body_constraint = *body_constraint_it;

                    const char *constraint_items[] = {"None", "Point", "Distance",   "Slider", "Hinge",
                                                      "Gear", "Cone",  "SwingTwist", "Path"};
                    int constraint_index = 0;

                    std::visit(
                            [&constraint_index](auto &&constraint) {
                                using T = std::decay_t<decltype(constraint)>;
                                if constexpr(std::is_same_v<T, constraint::point_t>) { constraint_index = 1; }
                                if constexpr(std::is_same_v<T, constraint::distance_t>) { constraint_index = 2; }
                                if constexpr(std::is_same_v<T, constraint::slider_t>) { constraint_index = 3; }
                                if constexpr(std::is_same_v<T, constraint::hinge_t>) { constraint_index = 4; }
                                if constexpr(std::is_same_v<T, constraint::gear_t>) { constraint_index = 5; }
                                if constexpr(std::is_same_v<T, constraint::cone_t>) { constraint_index = 6; }
                                if constexpr(std::is_same_v<T, constraint::swing_twist_t>) { constraint_index = 7; }
                                if constexpr(std::is_same_v<T, constraint::path_t>) { constraint_index = 8; }
                            },
                            body_constraint.constraint);

                    if(ImGui::TreeNodeEx(&body_constraint, ImGuiTreeNodeFlags_None, "constraint (%s)",
                                         constraint_items[constraint_index]))
                    {
                        if(ImGui::Button("remove constraint"))
                        {
                            body_constraint_it = constraint_cmp->body_constraints.erase(body_constraint_it);
                            change = true;
                            ImGui::TreePop();
                            continue;
                        }

                        // the 2nd body, by object-id. "<none>" is the world. a path-constraint does not use it
                        if(!std::holds_alternative<constraint::path_t>(body_constraint.constraint))
                        {
                            change |= draw_object_ref_combo(
                                    scene, "body_id2", body_constraint.body_id2, [&not_self](const Object3D &obj) {
                                        return not_self(obj) && component_exists<vierkant::physics_component_t>(obj);
                                    });
                        }

                        auto draw_contraint_space = [](constraint::ConstraintSpace &space) {
                            const char *space_items[] = {"LocalToBodyCOM", "World"};
                            int space_index = static_cast<int>(space);
                            if(ImGui::Combo("space", &space_index, space_items, IM_ARRAYSIZE(space_items)))
                            {
                                space = static_cast<constraint::ConstraintSpace>(space_index);
                                return true;
                            }
                            return false;
                        };

                        auto draw_spring_settings = [](vierkant::constraint::spring_settings_t &s,
                                                       const std::string &name = {}) -> bool {
                            bool change = false;
                            if(ImGui::TreeNodeEx(&s, ImGuiTreeNodeFlags_None, "%s",
                                                 name.empty() ? "spring" : name.c_str()))
                            {
                                const char *mode_items[] = {"FrequencyAndDamping", "StiffnessAndDamping"};
                                int mode_index = static_cast<int>(s.mode);
                                if(ImGui::Combo("mode", &mode_index, mode_items, IM_ARRAYSIZE(mode_items)))
                                {
                                    s.mode = static_cast<constraint::SpringMode>(mode_index);
                                    change = true;
                                }

                                change |= ImGui::InputFloat("frequency_or_stiffness", &s.frequency_or_stiffness);
                                change |= ImGui::InputFloat("damping", &s.damping);
                                ImGui::TreePop();
                            }
                            return change;
                        };

                        auto draw_motor_state =
                                [draw_spring_settings](vierkant::constraint::motor_t &m, const std::string &name = {},
                                                       std::optional<glm::vec2> pos_limit = {}) -> bool {
                            bool change = false;
                            if(ImGui::TreeNodeEx(&m, ImGuiTreeNodeFlags_None, "%s",
                                                 name.empty() ? "motor" : name.c_str()))
                            {
                                const char *motor_state_items[] = {"Off", "Velocity", "Position"};
                                int motor_state_index = static_cast<int>(m.state);
                                if(ImGui::Combo("state", &motor_state_index, motor_state_items,
                                                IM_ARRAYSIZE(motor_state_items)))
                                {
                                    m.state = static_cast<constraint::MotorState>(motor_state_index);
                                    change = true;
                                }
                                change |= ImGui::InputFloat("velocity", &m.target_velocity);

                                if(pos_limit && !glm::any(glm::isinf(*pos_limit)))
                                {
                                    change |= ImGui::SliderFloat("position", &m.target_position, pos_limit->x,
                                                                 pos_limit->y);
                                }
                                else
                                {
                                    change |= ImGui::InputFloat("position", &m.target_position);
                                }

                                change |= draw_spring_settings(m.spring_settings, "spring_settings");

                                if(ImGui::TreeNodeEx(&m.min_force_limit, ImGuiTreeNodeFlags_None, "limits"))
                                {
                                    change |= ImGui::InputFloat("min_force_limit", &m.min_force_limit);
                                    change |= ImGui::InputFloat("max_force_limit", &m.max_force_limit);
                                    change |= ImGui::InputFloat("min_torque_limit", &m.min_torque_limit);
                                    change |= ImGui::InputFloat("max_torque_limit", &m.max_torque_limit);
                                    ImGui::TreePop();
                                }

                                ImGui::TreePop();
                            }
                            return change;
                        };

                        if(ImGui::Combo("type", &constraint_index, constraint_items, IM_ARRAYSIZE(constraint_items)))
                        {
                            switch(constraint_index)
                            {
                                case 0: body_constraint.constraint = constraint::none_t{}; break;
                                case 1: body_constraint.constraint = constraint::point_t{}; break;
                                case 2: body_constraint.constraint = constraint::distance_t{}; break;
                                case 3: body_constraint.constraint = constraint::slider_t{}; break;
                                case 4: body_constraint.constraint = constraint::hinge_t{}; break;
                                case 5: body_constraint.constraint = constraint::gear_t{}; break;
                                case 6: body_constraint.constraint = constraint::cone_t{}; break;
                                case 7: body_constraint.constraint = constraint::swing_twist_t{}; break;
                                case 8: body_constraint.constraint = constraint::path_t{}; break;
                                default: break;
                            }
                            change = true;
                        }

                        std::visit(
                                [&change, &scene, &not_self, draw_spring_settings, draw_motor_state,
                                 draw_contraint_space](auto &&constraint) mutable {
                                    using T = std::decay_t<decltype(constraint)>;
                                    if constexpr(std::is_same_v<T, ConstraintId>) { return; }
                                    if constexpr(std::is_same_v<T, constraint::point_t>)
                                    {
                                        change |= draw_contraint_space(constraint.space);
                                        change |= ImGui::InputFloat3("point1", glm::value_ptr(constraint.point1));
                                        change |= ImGui::InputFloat3("point2", glm::value_ptr(constraint.point2));
                                    }
                                    if constexpr(std::is_same_v<T, constraint::distance_t>)
                                    {
                                        change |= draw_contraint_space(constraint.space);
                                        change |= ImGui::InputFloat3("point1", glm::value_ptr(constraint.point1));
                                        change |= ImGui::InputFloat3("point2", glm::value_ptr(constraint.point2));
                                        change |= ImGui::InputFloat("min_distance", &constraint.min_distance);
                                        change |= ImGui::InputFloat("max_distance", &constraint.max_distance);
                                        change |= draw_spring_settings(constraint.spring_settings);
                                    }
                                    if constexpr(std::is_same_v<T, constraint::slider_t>)
                                    {
                                        change |= draw_contraint_space(constraint.space);
                                        change |= ImGui::Checkbox("auto_detect_point", &constraint.auto_detect_point);
                                        change |= ImGui::InputFloat3("point1", glm::value_ptr(constraint.point1));
                                        change |= ImGui::InputFloat3("slider_axis1",
                                                                     glm::value_ptr(constraint.slider_axis1));
                                        change |= ImGui::InputFloat3("point2", glm::value_ptr(constraint.point2));
                                        change |= ImGui::InputFloat3("slider_axis2",
                                                                     glm::value_ptr(constraint.slider_axis2));
                                        change |= ImGui::InputFloat("limits_min", &constraint.limits_min);
                                        change |= ImGui::InputFloat("limits_max", &constraint.limits_max);
                                        change |= draw_spring_settings(constraint.limits_spring_settings,
                                                                       "limits_spring_settings");
                                        change |=
                                                ImGui::InputFloat("max_friction_force", &constraint.max_friction_force);
                                        change |= draw_motor_state(
                                                constraint.motor, {},
                                                glm::vec2(constraint.limits_min, constraint.limits_max));
                                    }
                                    if constexpr(std::is_same_v<T, constraint::hinge_t>)
                                    {
                                        change |= draw_contraint_space(constraint.space);
                                        change |= ImGui::InputFloat3("point1", glm::value_ptr(constraint.point1));
                                        change |= ImGui::InputFloat3("hinge_axis1",
                                                                     glm::value_ptr(constraint.hinge_axis1));
                                        change |= ImGui::InputFloat3("point2", glm::value_ptr(constraint.point2));
                                        change |= ImGui::InputFloat3("hinge_axis2",
                                                                     glm::value_ptr(constraint.hinge_axis2));
                                        change |= ImGui::InputFloat("limits_min", &constraint.limits_min);
                                        change |= ImGui::InputFloat("limits_max", &constraint.limits_max);
                                        change |= draw_spring_settings(constraint.limits_spring_settings,
                                                                       "limits_spring_settings");
                                        change |= ImGui::InputFloat("max_friction_torque",
                                                                    &constraint.max_friction_torque);
                                        change |= draw_motor_state(
                                                constraint.motor, {},
                                                glm::vec2(constraint.limits_min, constraint.limits_max));
                                    }

                                    if constexpr(std::is_same_v<T, constraint::gear_t>)
                                    {
                                        change |= draw_contraint_space(constraint.space);
                                        change |= ImGui::InputFloat3("hinge_axis1",
                                                                     glm::value_ptr(constraint.hinge_axis1));
                                        change |= ImGui::InputFloat3("hinge_axis2",
                                                                     glm::value_ptr(constraint.hinge_axis2));
                                        change |= ImGui::InputFloat("ratio", &constraint.ratio);
                                    }

                                    if constexpr(std::is_same_v<T, constraint::cone_t>)
                                    {
                                        change |= draw_contraint_space(constraint.space);
                                        change |= ImGui::InputFloat3("point1", glm::value_ptr(constraint.point1));
                                        change |= ImGui::InputFloat3("twist_axis1",
                                                                     glm::value_ptr(constraint.twist_axis1));
                                        change |= ImGui::InputFloat3("point2", glm::value_ptr(constraint.point2));
                                        change |= ImGui::InputFloat3("twist_axis2",
                                                                     glm::value_ptr(constraint.twist_axis2));
                                        change |= ImGui::InputFloat("half_cone_angle", &constraint.half_cone_angle);
                                    }

                                    if constexpr(std::is_same_v<T, constraint::swing_twist_t>)
                                    {
                                        change |= draw_contraint_space(constraint.space);
                                        change |= ImGui::InputFloat3("position1", glm::value_ptr(constraint.position1));
                                        change |= ImGui::InputFloat3("twist_axis1",
                                                                     glm::value_ptr(constraint.twist_axis1));
                                        change |= ImGui::InputFloat3("position2", glm::value_ptr(constraint.position2));
                                        change |= ImGui::InputFloat3("twist_axis2",
                                                                     glm::value_ptr(constraint.twist_axis2));

                                        const char *swing_type_items[] = {"Cone", "Pyramid"};
                                        int type_index = static_cast<int>(constraint.swing_type);
                                        if(ImGui::Combo("swing-type", &type_index, swing_type_items,
                                                        IM_ARRAYSIZE(swing_type_items)))
                                        {
                                            constraint.swing_type = static_cast<constraint::SwingType>(type_index);
                                            change = true;
                                        }

                                        change |= ImGui::InputFloat("normal_half_cone_angle",
                                                                    &constraint.normal_half_cone_angle);
                                        change |= ImGui::InputFloat("plane_half_cone_angle",
                                                                    &constraint.plane_half_cone_angle);
                                        change |= ImGui::InputFloat("twist_min_angle", &constraint.twist_min_angle);
                                        change |= ImGui::InputFloat("twist_max_angle", &constraint.twist_max_angle);
                                        change |= ImGui::InputFloat("max_friction_torque",
                                                                    &constraint.max_friction_torque);

                                        change |= draw_motor_state(constraint.swing_motor, "swing_motor");
                                        change |= draw_motor_state(
                                                constraint.twist_motor, "twist_motor",
                                                glm::vec2(constraint.twist_min_angle, constraint.twist_max_angle));
                                    }

                                    if constexpr(std::is_same_v<T, constraint::path_t>)
                                    {
                                        // sharp corners are not supported: jolt treats the path as smooth
                                        change |= draw_object_ref_combo(
                                                scene, "path", constraint.path, [&not_self](const Object3D &obj) {
                                                    return not_self(obj) &&
                                                           obj.has_component<vierkant::path_component_t>();
                                                });

                                        // the point of the body that rides on the path
                                        change |= ImGui::InputFloat3("point", glm::value_ptr(constraint.point));

                                        const char *rotation_items[] = {"Free",
                                                                        "ConstrainAroundTangent",
                                                                        "ConstrainAroundNormal",
                                                                        "ConstrainAroundBinormal",
                                                                        "ConstrainToPath",
                                                                        "FullyConstrained"};
                                        int rotation_index = static_cast<int>(constraint.rotation);
                                        if(ImGui::Combo("rotation", &rotation_index, rotation_items,
                                                        IM_ARRAYSIZE(rotation_items)))
                                        {
                                            constraint.rotation = static_cast<constraint::PathRotation>(rotation_index);
                                            change = true;
                                        }
                                        change |=
                                                ImGui::InputFloat("max_friction_force", &constraint.max_friction_force);
                                        change |= draw_motor_state(constraint.motor);
                                    }
                                },
                                body_constraint.constraint);

                        ImGui::TreePop();
                    }
                    body_constraint_it++;
                }// while(body_constraint_it != constraint_cmp->body_constraints.end())
            }
            if(change && phys_cmp.mode != physics_component_t::UPDATE)
            {
                phys_cmp.mode = physics_component_t::CONSTRAINT_UPDATE;
            };
            ImGui::TreePop();
        }
    }

    // app components
    [&]<typename... Ts>(type_list<Ts...>) { (draw_extra_component_ui<Ts>(*object), ...); }(extra_components_t{});

    // check for a mesh-component
    if(object->has_component<vierkant::mesh_component_t>())
    {
        draw_mesh_ui(scene, object, object->get_component<vierkant::mesh_component_t>());
    }
}

//! the projection of the transform-gizmo: y up, as ImGuizmo expects
static glm::mat4 guizmo_projection(const vierkant::camera_component_t &cam_cmp, float aspect)
{
    if(cam_cmp.projection == vierkant::camera_component_t::ORTHO)
    {
        const auto &ortho_params = cam_cmp.ortho;
        return glm::orthoRH(ortho_params.left, ortho_params.right, ortho_params.bottom, ortho_params.top,
                            ortho_params.near_, ortho_params.far_);
    }
    const auto &perspective_params = cam_cmp.physical;
    return glm::perspectiveRH(perspective_params.fovy(), aspect, perspective_params.clipping_distances.x,
                              perspective_params.clipping_distances.y);
}

std::optional<glm::vec2> project_to_screen(const glm::vec3 &position, const vierkant::Object3D &camera,
                                           const glm::vec2 &screen_size)
{
    const auto *cam_cmp = camera.get_component_ptr<vierkant::camera_component_t>();
    if(!cam_cmp || screen_size.x <= 0.f || screen_size.y <= 0.f) { return {}; }

    // only points in front of the camera
    const glm::vec3 view_pos = camera::view_transform(&camera) * position;
    if(view_pos.z >= 0.f) { return {}; }

    const glm::vec4 clip = guizmo_projection(*cam_cmp, screen_size.x / screen_size.y) * glm::vec4(view_pos, 1.f);
    const glm::vec2 ndc = glm::vec2(clip) / clip.w;
    return glm::vec2(.5f * (ndc.x + 1.f), .5f * (1.f - ndc.y)) * screen_size;
}

std::vector<curve_marker_t> curve_markers(const vierkant::curve_t &curve, const vierkant::transform_t &transform,
                                          const vierkant::Object3D &camera, const glm::vec2 &screen_size)
{
    std::vector<curve_marker_t> ret;
    const auto &points = curve.points;
    const auto handles = vierkant::curve_handles(curve);

    for(size_t i = 0; i < points.size(); ++i)
    {
        const auto point_pos = project_to_screen(transform * points[i].position, camera, screen_size);
        if(!point_pos) { continue; }
        ret.push_back({i, CurvePart::Point, *point_pos});

        // an open curve does not use the in-handle of its first and the out-handle of its last point
        const bool has_in = curve.closed || i > 0, has_out = curve.closed || i + 1 < points.size();

        for(const auto &[part, handle, used]: {std::tuple(CurvePart::InHandle, handles[i].first, has_in),
                                               std::tuple(CurvePart::OutHandle, handles[i].second, has_out)})
        {
            if(!used) { continue; }
            if(auto pos = project_to_screen(transform * (points[i].position + handle), camera, screen_size))
            {
                ret.push_back({i, part, *pos});
            }
        }
    }
    return ret;
}

std::optional<curve_marker_t> pick_curve_marker(const std::vector<curve_marker_t> &markers, const glm::vec2 &position,
                                                float radius)
{
    std::optional<curve_marker_t> ret;
    float min_dist = radius;

    for(const auto &marker: markers)
    {
        if(const float dist = glm::length(marker.position - position); dist <= min_dist)
        {
            min_dist = dist;
            ret = marker;
        }
    }
    return ret;
}

glm::vec3 curve_part_position(const vierkant::curve_t &curve, const vierkant::transform_t &transform, size_t index,
                              CurvePart part)
{
    const auto &point = curve.points[index];
    if(part == CurvePart::Point) { return transform * point.position; }
    const auto handles = vierkant::curve_handles(curve);
    return transform * (point.position + (part == CurvePart::InHandle ? handles[index].first : handles[index].second));
}

void set_curve_part_position(vierkant::curve_t &curve, const vierkant::transform_t &transform, size_t index,
                             CurvePart part, const glm::vec3 &position)
{
    auto &point = curve.points[index];
    const glm::vec3 local = vierkant::inverse(transform) * position;

    if(part == CurvePart::Point)
    {
        point.position = local;
        return;
    }

    // keep the shape: a free point starts with the handles it had
    if(point.auto_handles)
    {
        std::tie(point.in_handle, point.out_handle) = vierkant::curve_handles(curve)[index];
        point.auto_handles = false;
    }
    auto &moved = part == CurvePart::InHandle ? point.in_handle : point.out_handle;
    auto &other = part == CurvePart::InHandle ? point.out_handle : point.in_handle;
    moved = local - point.position;

    // aligned: no kink at the point
    if(const float length = glm::length(moved); length > 1.e-6f) { other = -moved / length * glm::length(other); }
}

bool draw_transform_guizmo(vierkant::transform_t &transform, const vierkant::Object3DConstPtr &camera, GuizmoType type,
                           GuizmoSpace space)
{
    bool changed = false;

    if(camera && type != GuizmoType::INACTIVE)
    {
        int32_t current_gizmo = -1;

        switch(type)
        {
            case GuizmoType::TRANSLATE: current_gizmo = ImGuizmo::TRANSLATE; break;
            case GuizmoType::ROTATE: current_gizmo = ImGuizmo::ROTATE; break;
            case GuizmoType::SCALE: current_gizmo = ImGuizmo::SCALE; break;
            default: break;
        }
        glm::mat4 m = vierkant::mat4_cast(transform);

        auto *cam_cmp = camera->get_component_ptr<vierkant::camera_component_t>();
        assert(cam_cmp);

        const bool is_ortho = cam_cmp->projection == vierkant::camera_component_t::ORTHO;
        ImGuizmo::SetOrthographic(is_ortho);

        const ImGuizmo::MODE mode = space == GuizmoSpace::WORLD ? ImGuizmo::WORLD : ImGuizmo::LOCAL;
        auto sz = ImGui::GetIO().DisplaySize;
        auto view = vierkant::mat4_cast(camera::view_transform(camera.get()));
        auto proj = guizmo_projection(*cam_cmp, sz.x / sz.y);
        changed = ImGuizmo::Manipulate(glm::value_ptr(view), glm::value_ptr(proj), ImGuizmo::OPERATION(current_gizmo),
                                       mode, glm::value_ptr(m));
        if(changed) { transform = vierkant::transform_cast(m); }
    }
    return changed;
}

void draw_transform_guizmo(const vierkant::Object3DPtr &object, const vierkant::Object3DConstPtr &camera,
                           GuizmoType type, GuizmoSpace space)
{
    if(camera && type != GuizmoType::INACTIVE)
    {
        auto transform = object->global_transform();
        if(draw_transform_guizmo(transform, camera, type, space)) { object->set_global_transform(transform); }
    }
}

void draw_transform_guizmo(const std::set<vierkant::Object3DPtr> &object_set, const vierkant::Object3DConstPtr &camera,
                           GuizmoType type, GuizmoSpace space)
{
    if(object_set.size() > 1)
    {
        // only support translation for group-selections
        if(type == GuizmoType::TRANSLATE)
        {
            // average translation
            vierkant::transform_t transform;
            for(const auto &object: object_set) { transform.translation += object->global_transform().translation; }
            transform.translation /= static_cast<float>(object_set.size());
            auto diff = transform.translation;

            if(draw_transform_guizmo(transform, camera, type, space))
            {
                diff = transform.translation - diff;
                for(const auto &object: object_set)
                {
                    transform = object->global_transform();
                    transform.translation += diff;
                    object->set_global_transform(transform);
                }
            }
        }
    }
    else if(!object_set.empty()) { draw_transform_guizmo(*object_set.begin(), camera, type, space); }
}

void draw_camera_param_ui(vierkant::camera_component_t &camera_params)
{
    const bool is_ortho = camera_params.projection == vierkant::camera_component_t::ORTHO;

    if(ImGui::RadioButton("perspective", !is_ortho))
    {
        camera_params.projection = vierkant::camera_component_t::PERSPECTIVE;
    }
    ImGui::SameLine();
    if(ImGui::RadioButton("ortho", is_ortho)) { camera_params.projection = vierkant::camera_component_t::ORTHO; }

    if(!is_ortho)
    {
        auto *phys_cam_params = &camera_params.physical;
        // focal-length in mm
        float focal_length_mm = 1000.f * phys_cam_params->focal_length;
        if(ImGui::SliderFloat("focal-length (mm)", &focal_length_mm, 0.1f, 500.f))
        {
            phys_cam_params->focal_length = focal_length_mm / 1000.f;
        }

        // focal-length in mm
        float sensor_width_mm = 1000.f * phys_cam_params->sensor_width;
        if(ImGui::InputFloat("sensor (mm)", &sensor_width_mm, 0.1f, 1000.f))
        {
            phys_cam_params->sensor_width = sensor_width_mm / 1000.f;
        }

        // clipping planes
        ImGui::InputFloat2("near/far", glm::value_ptr(phys_cam_params->clipping_distances));

        ImGui::BulletText("hfov: %.1f", glm::degrees(phys_cam_params->fovx()));
        ImGui::BulletText("aspect: %.2f", phys_cam_params->aspect);

        ImGui::Separator();

        // focal distance (dof)
        ImGui::SliderFloat("focal distance (m)", &phys_cam_params->focal_distance,
                           phys_cam_params->clipping_distances.x, phys_cam_params->clipping_distances.y, "%.2f",
                           ImGuiSliderFlags_Logarithmic);

        // f-stop/aperture
        constexpr float f_stop_min = 0.1f, f_stop_max = 128.f;
        ImGui::BulletText("aperture: %.1f mm", phys_cam_params->aperture_size() * 1000);
        ImGui::SliderFloat("f-stop", &phys_cam_params->fstop, f_stop_min, f_stop_max, "%.2f",
                           ImGuiSliderFlags_Logarithmic);
    }
    else
    {
        auto *ortho_cam_params = &camera_params.ortho;

        // frustum extents
        ImGui::InputFloat("left", &ortho_cam_params->left);
        ImGui::InputFloat("right", &ortho_cam_params->right);
        ImGui::InputFloat("bottom", &ortho_cam_params->bottom);
        ImGui::InputFloat("top", &ortho_cam_params->top);

        ImGui::BulletText("width: %.2f", ortho_cam_params->right - ortho_cam_params->left);
        ImGui::BulletText("height: %.2f", ortho_cam_params->top - ortho_cam_params->bottom);

        ImGui::Separator();

        // clipping planes
        ImGui::InputFloat("near", &ortho_cam_params->near_);
        ImGui::InputFloat("far", &ortho_cam_params->far_);
    }
}

}// namespace vierkant::gui
