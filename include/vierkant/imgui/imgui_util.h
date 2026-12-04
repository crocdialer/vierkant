#pragma once

#include <deque>

#include <crocore/Application.hpp>

#include <vierkant/Image.hpp>
#include <vierkant/SceneRenderer.hpp>
#include <vierkant/Window.hpp>
#include <vierkant/imgui/imgui_integration.h>

namespace vierkant::gui
{

enum class GuizmoType
{
    INACTIVE = 0,
    TRANSLATE,
    ROTATE,
    SCALE
};

enum class GuizmoSpace
{
    WORLD = 0,
    LOCAL = 1
};

void draw_application_ui(const crocore::ApplicationPtr &app, const vierkant::WindowPtr &window);

void draw_logger_ui(const std::deque<std::pair<std::string, spdlog::level::level_enum>> &items);

void draw_images_ui(const std::vector<vierkant::ImagePtr> &images);

void draw_scene_ui(const vierkant::ScenePtr &scene, Object3DPtr &cam,
                   std::set<vierkant::Object3DPtr> *selection = nullptr);

//! selects the objects a reference can point to
using object_filter_fn_t = std::function<bool(const vierkant::Object3D &)>;

/**
 * @brief   object_ref_candidates lists the objects below 'root' that a reference can point to.
 *          editor-layer objects are left out. objects that are not saved with the scene (in a sub-scene
 *          instance, bones) are listed only if they have an object-id already, a new one would get lost.
 *
 * @param   root    the scene-root, not listed itself
 * @param   filter  optional, objects that fail it are left out
 * @return  the candidates, in traversal-order
 */
std::vector<vierkant::Object3D *> object_ref_candidates(vierkant::Object3D &root,
                                                        const object_filter_fn_t &filter = {});

//! a combo to pick an object by its object-id. the picked object gets an id_component_t, if it has none
bool draw_object_ref_combo(const vierkant::ScenePtr &scene, const char *label, vierkant::ObjectId &id,
                           const object_filter_fn_t &filter = {});

void draw_scene_renderer_settings_ui(const vierkant::SceneRendererPtr &scene_renderer);

void draw_scene_renderer_statistics_ui(const vierkant::SceneRendererPtr &scene_renderer);

void draw_camera_param_ui(vierkant::camera_component_t &camera_params);

//! screen-position of a world-space point, as the transform-gizmo projects it. none behind the camera
std::optional<glm::vec2> project_to_screen(const glm::vec3 &position, const vierkant::Object3D &camera,
                                           const glm::vec2 &screen_size);

bool draw_transform_guizmo(vierkant::transform_t &transform, const vierkant::Object3DConstPtr &camera, GuizmoType type,
                           GuizmoSpace space = GuizmoSpace::WORLD);

void draw_transform_guizmo(const vierkant::Object3DPtr &object, const vierkant::Object3DConstPtr &camera,
                           GuizmoType type, GuizmoSpace space = GuizmoSpace::WORLD);

void draw_transform_guizmo(const std::set<vierkant::Object3DPtr> &object_set, const vierkant::Object3DConstPtr &camera,
                           GuizmoType type, GuizmoSpace space = GuizmoSpace::WORLD);

bool draw_material_ui(vierkant::material_t &material,
                      const std::function<void(vierkant::TextureType, const std::string &)> &draw_texture_fn = {});

}// namespace vierkant::gui
