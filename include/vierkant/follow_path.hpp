#pragma once

#include <optional>
#include <utility>
#include <vierkant/Object3D.hpp>
#include <vierkant/curve.hpp>

namespace vierkant
{

//! a curve in its object's local space, see follow_path_component_t
struct path_component_t
{
    VIERKANT_ENABLE_AS_COMPONENT();

    curve_t curve;

    //! runtime cache: the curve it was baked from, and the result. see baked_path
    mutable std::optional<std::pair<curve_t, baked_curve_t>> baked;
};

//! the baked curve of a path. bakes again, if the curve has changed
const baked_curve_t &baked_path(const path_component_t &path);

//! moves its object along a path. runs at the end of Scene::update, before look-at
struct follow_path_component_t
{
    VIERKANT_ENABLE_AS_COMPONENT();

    //! object with a path_component_t, see id_component_t
    vierkant::ObjectId path = vierkant::ObjectId::nil();

    //! seconds for the full path
    float duration = 10.f;

    //! seconds to speed up at the start, and to slow down at the end
    float ease_in = 0.f;
    float ease_out = 0.f;

    //! current time in seconds, advanced by Scene::update while playing
    float current_time = 0.f;

    //! stops at the end, unless 'loop' is set
    bool playing = true;

    //! start again at the end
    bool loop = false;

    //! turn the object along the path, -z points forward
    bool orient = false;
};

/**
 * @brief   follow_path_progress maps time to the fraction of the path, in [0, 1].
 *          the speed rises linearly during 'ease_in', stays constant, and falls during 'ease_out'.
 *
 * @param   cmp a provided follow_path_component_t
 * @return  the fraction of the path at cmp.current_time
 */
float follow_path_progress(const follow_path_component_t &cmp);

}// namespace vierkant
