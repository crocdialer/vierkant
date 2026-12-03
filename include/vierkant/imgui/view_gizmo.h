#pragma once

#include <optional>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace vierkant::gui
{

struct view_gizmo_result_t
{
    //! mouse-movement in pixels during a drag
    glm::vec2 drag = {};

    //! clicked view-direction, from pivot towards camera
    std::optional<glm::vec3> clicked_axis;
};

/**
 * @brief   draw a view-orientation gizmo and report user-input.
 *
 * Reports only, applying drags/clicks to a camera is up to the caller.
 *
 * @param   id              unique id, used as window-name
 * @param   camera_rotation camera-to-world rotation, looking along -z
 * @param   center          center in screen-coordinates
 * @param   radius          radius in pixels
 * @param   interactive     if false, the gizmo is drawn but ignores any input
 */
view_gizmo_result_t view_gizmo(const char *id, const glm::quat &camera_rotation, const glm::vec2 &center, float radius,
                               bool interactive = true);

}// namespace vierkant::gui
