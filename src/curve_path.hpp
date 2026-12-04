#pragma once

// The Jolt headers don't include Jolt.h. Always include Jolt.h before including any other Jolt header.
#include <Jolt/Jolt.h>

#include <Jolt/Physics/Constraints/PathConstraintPath.h>
#include <vierkant/curve.hpp>

namespace vierkant
{

//! a baked curve as path of a JPH::PathConstraint. a fraction along the path is a distance
class CurvePath : public JPH::PathConstraintPath
{
public:
    explicit CurvePath(baked_curve_t baked) : m_baked(std::move(baked)) { SetIsLooping(m_baked.closed); }

    float GetPathMaxFraction() const override { return curve_length(m_baked); }

    //! global search, the hint is not used
    float GetClosestPoint(JPH::Vec3Arg position, float /*fraction_hint*/) const override
    { return closest_distance(m_baked, {position.GetX(), position.GetY(), position.GetZ()}); }

    void GetPointOnPath(float fraction, JPH::Vec3 &out_position, JPH::Vec3 &out_tangent, JPH::Vec3 &out_normal,
                        JPH::Vec3 &out_binormal) const override
    {
        const auto s = sample_curve(m_baked, fraction);
        const glm::vec3 binormal = glm::cross(s.normal, s.tangent);
        out_position = {s.position.x, s.position.y, s.position.z};
        out_tangent = {s.tangent.x, s.tangent.y, s.tangent.z};
        out_normal = {s.normal.x, s.normal.y, s.normal.z};
        out_binormal = {binormal.x, binormal.y, binormal.z};
    }

private:
    baked_curve_t m_baked;
};

}// namespace vierkant
