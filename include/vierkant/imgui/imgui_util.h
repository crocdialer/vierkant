#pragma once

#include <deque>

#include <crocore/Application.hpp>

#include <vierkant/Image.hpp>
#include <vierkant/SceneRenderer.hpp>
#include <vierkant/Window.hpp>
#include <vierkant/curve.hpp>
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

//! a point of a curve, or one of its handles
enum class CurvePart : uint8_t
{
    Point = 0,
    InHandle,
    OutHandle
};

//! a selected point or handle of a path
struct curve_selection_t
{
    //! object with a path_component_t
    vierkant::Object3DPtr object;

    size_t index = 0;
    CurvePart part = CurvePart::Point;
};

/**
 * @brief   draw_scene_ui draws the scene-tree, the inspector of the selected object and the asset-tabs.
 *
 * @param   scene           a provided scene
 * @param   cam             the camera the scene is viewed through, the cameras-tab can change it
 * @param   selection       optional object-selection
 * @param   curve_selection optional point-selection, for the path-inspector
 */
void draw_scene_ui(const vierkant::ScenePtr &scene, Object3DPtr &cam,
                   std::set<vierkant::Object3DPtr> *selection = nullptr,
                   std::optional<curve_selection_t> *curve_selection = nullptr);

//! a point or handle of a curve on screen
struct curve_marker_t
{
    size_t index = 0;
    CurvePart part = CurvePart::Point;

    //! screen-position
    glm::vec2 position = {};
};

/**
 * @brief   curve_markers lists the points and handles of a curve on screen. parts behind the camera are left
 *          out, handles also when their point is. so are the handles that an open curve does not use.
 *
 * @param   curve       a provided curve
 * @param   transform   global transform of the curve's object
 * @param   camera      the camera the scene is viewed through
 * @param   screen_size size of the screen in pixels
 * @return  per point: the point, then its handles
 */
std::vector<curve_marker_t> curve_markers(const vierkant::curve_t &curve, const vierkant::transform_t &transform,
                                          const vierkant::Object3D &camera, const glm::vec2 &screen_size);

//! the marker closest to 'position', if it is within 'radius' pixels
std::optional<curve_marker_t> pick_curve_marker(const std::vector<curve_marker_t> &markers, const glm::vec2 &position,
                                                float radius);

//! world-space position of a point or handle, auto-handles resolved
glm::vec3 curve_part_position(const vierkant::curve_t &curve, const vierkant::transform_t &transform, size_t index,
                              CurvePart part);

/**
 * @brief   set_curve_part_position moves a point or handle to a world-space position.
 *          moving a handle makes its point free, with the handles it had. the other handle turns to the
 *          opposite direction and keeps its length.
 */
void set_curve_part_position(vierkant::curve_t &curve, const vierkant::transform_t &transform, size_t index,
                             CurvePart part, const glm::vec3 &position);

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
