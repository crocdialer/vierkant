#pragma once

#include <array>
#include <vector>
#include <vierkant/math.hpp>

namespace vierkant
{

//! one point of a cubic Bézier spline
struct curve_point_t
{
    glm::vec3 position = {};

    //! handles, relative to 'position'. ignored with 'auto_handles'
    glm::vec3 in_handle = {};
    glm::vec3 out_handle = {};

    //! compute both handles from the neighbouring points (centripetal Catmull-Rom)
    bool auto_handles = true;

    bool operator==(const curve_point_t &other) const = default;
};

//! a cubic Bézier spline through its points
struct curve_t
{
    std::vector<curve_point_t> points;

    //! the last point connects back to the first
    bool closed = false;

    bool operator==(const curve_t &other) const = default;
};

//! a curve, prepared for sampling by distance
struct baked_curve_t
{
    //! number of length-samples per segment
    static constexpr uint32_t samples_per_segment = 64;

    //! Bézier control-points, 4 per segment
    std::vector<std::array<glm::vec3, 4>> segments;

    //! cumulative length at each sample, samples_per_segment per segment, plus one
    std::vector<float> lengths;

    //! rotation-minimizing normal at each sample, starts at world-up
    std::vector<glm::vec3> normals;

    //! the last segment ends at the start of the first
    bool closed = false;
};

//! position and direction on a curve
struct curve_sample_t
{
    glm::vec3 position = {};

    //! normalized, zero if undefined
    glm::vec3 tangent = {};

    //! normalized, perpendicular to 'tangent'
    glm::vec3 normal = {};
};

//! in- and out-handle of each point, relative to it. auto-handles are resolved
std::vector<std::pair<glm::vec3, glm::vec3>> curve_handles(const curve_t &curve);

/**
 * @brief   bake_curve resolves auto-handles, builds the Bézier segments and a table of arc-lengths.
 *          a curve with less than 2 points becomes one segment of length 0, at its point or the origin.
 *
 * @param   curve   a provided curve
 * @return  the baked curve
 */
baked_curve_t bake_curve(const curve_t &curve);

//! total length of a baked curve
float curve_length(const baked_curve_t &baked);

//! position and direction at 'distance' along the curve, clamped to [0, length]
curve_sample_t sample_curve(const baked_curve_t &baked, float distance);

//! distance along the curve of the curve-point closest to 'point'
float closest_distance(const baked_curve_t &baked, const glm::vec3 &point);

}// namespace vierkant
