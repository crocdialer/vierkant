#include <algorithm>
#include <gtest/gtest.h>
#include <vierkant/curve.hpp>

using namespace vierkant;
//____________________________________________________________________________//

namespace
{

//! uneven spacing and a tight turn
const std::vector<glm::vec3> test_points = {{0.f, 0.f, 0.f},
                                            {1.f, 0.f, 0.f},
                                            {1.2f, 0.f, .3f},
                                            {6.f, 0.f, -2.f},
                                            {6.f, 1.f, -6.f}};

curve_t create_curve(const std::vector<glm::vec3> &positions, bool closed = false)
{
    curve_t ret = {.closed = closed};
    for(const auto &p: positions) { ret.points.push_back({.position = p}); }
    return ret;
}

glm::vec3 bezier(const std::array<glm::vec3, 4> &p, float t)
{
    const float s = 1.f - t;
    return s * s * s * p[0] + 3.f * s * s * t * p[1] + 3.f * s * t * t * p[2] + t * t * t * p[3];
}

void expect_near(const glm::vec3 &lhs, const glm::vec3 &rhs, float tolerance = 1.e-5f)
{
    EXPECT_LT(glm::length(lhs - rhs), tolerance)
            << lhs.x << ", " << lhs.y << ", " << lhs.z << " vs. " << rhs.x << ", " << rhs.y << ", " << rhs.z;
}

//! distance at the start of a segment
float segment_start(const baked_curve_t &baked, size_t segment)
{ return baked.lengths[segment * baked_curve_t::samples_per_segment]; }

//! (max - min) / mean of a set of values
float spread(const std::vector<float> &values)
{
    const auto [min_it, max_it] = std::minmax_element(values.begin(), values.end());
    float sum = 0.f;
    for(float v: values) { sum += v; }
    return (*max_it - *min_it) / (sum / static_cast<float>(values.size()));
}

//! smallest dot-product of the tangents just before and after each join
float min_join_alignment(const baked_curve_t &baked)
{
    constexpr float delta = 1.e-4f;
    float ret = 1.f;
    for(size_t i = 1; i < baked.segments.size(); ++i)
    {
        const float d = segment_start(baked, i);
        ret = std::min(ret, glm::dot(sample_curve(baked, d - delta).tangent, sample_curve(baked, d + delta).tangent));
    }
    return ret;
}

}// namespace

TEST(Curve, passes_through_points)
{
    for(bool closed: {false, true})
    {
        auto baked = bake_curve(create_curve(test_points, closed));
        ASSERT_EQ(baked.segments.size(), closed ? test_points.size() : test_points.size() - 1);
        for(size_t i = 0; i < baked.segments.size(); ++i)
        {
            expect_near(sample_curve(baked, segment_start(baked, i)).position, test_points[i]);
        }
    }
}

TEST(Curve, endpoints)
{
    auto open = bake_curve(create_curve(test_points));
    const float length = curve_length(open);
    expect_near(sample_curve(open, 0.f).position, test_points.front());
    expect_near(sample_curve(open, length).position, test_points.back());

    // clamped to the curve
    expect_near(sample_curve(open, -1.f).position, test_points.front());
    expect_near(sample_curve(open, length + 1.f).position, test_points.back());

    // a closed curve ends where it starts
    auto closed = bake_curve(create_curve(test_points, true));
    EXPECT_GT(curve_length(closed), length);
    expect_near(sample_curve(closed, curve_length(closed)).position, test_points.front());
}

TEST(Curve, no_kinks_at_joins)
{
    // auto-handles: G1 at every join, also the closing one
    EXPECT_GT(min_join_alignment(bake_curve(create_curve(test_points))), .9999f);
    EXPECT_GT(min_join_alignment(bake_curve(create_curve(test_points, true))), .9999f);

    // control: free handles that do not line up give a kink
    auto curve = create_curve(test_points);
    curve.points[2].auto_handles = false;
    curve.points[2].in_handle = {-.5f, 0.f, 0.f};
    curve.points[2].out_handle = {0.f, 0.f, -.5f};
    EXPECT_LT(min_join_alignment(bake_curve(curve)), .9f);
}

TEST(Curve, constant_speed)
{
    auto baked = bake_curve(create_curve(test_points));
    const float length = curve_length(baked);

    // equal steps in distance give equal chords
    constexpr uint32_t num_steps = 1000;
    std::vector<float> chords;
    for(uint32_t i = 0; i < num_steps; ++i)
    {
        const float d0 = length * static_cast<float>(i) / num_steps;
        const float d1 = length * static_cast<float>(i + 1) / num_steps;
        chords.push_back(glm::length(sample_curve(baked, d1).position - sample_curve(baked, d0).position));
    }
    EXPECT_LT(spread(chords), .01f);

    // control: equal steps in the Bézier parameter do not
    std::vector<float> param_chords;
    constexpr uint32_t steps_per_segment = num_steps / 4;
    for(const auto &segment: baked.segments)
    {
        for(uint32_t i = 0; i < steps_per_segment; ++i)
        {
            const float t0 = static_cast<float>(i) / steps_per_segment;
            const float t1 = static_cast<float>(i + 1) / steps_per_segment;
            param_chords.push_back(glm::length(bezier(segment, t1) - bezier(segment, t0)));
        }
    }
    EXPECT_GT(spread(param_chords), .5f);
}

TEST(Curve, length)
{
    auto baked = bake_curve(create_curve(test_points, true));

    constexpr uint32_t num_steps = 4096;
    float reference = 0.f;
    for(const auto &segment: baked.segments)
    {
        for(uint32_t i = 0; i < num_steps; ++i)
        {
            reference += glm::length(bezier(segment, static_cast<float>(i + 1) / num_steps) -
                                     bezier(segment, static_cast<float>(i) / num_steps));
        }
    }
    EXPECT_NEAR(curve_length(baked), reference, 1.e-3f * reference);
}

TEST(Curve, straight_line)
{
    // two auto-points: a straight line at constant speed
    auto baked = bake_curve(create_curve({{0.f, 0.f, 0.f}, {4.f, 0.f, 0.f}}));
    EXPECT_NEAR(curve_length(baked), 4.f, 1.e-4f);
    for(float d: {0.f, 1.f, 2.f, 3.f, 4.f})
    {
        const auto sample = sample_curve(baked, d);
        expect_near(sample.position, {d, 0.f, 0.f}, 1.e-4f);
        expect_near(sample.tangent, {1.f, 0.f, 0.f});
    }
}

TEST(Curve, degenerate)
{
    auto expect_finite = [](const curve_sample_t &s) {
        for(const auto &v: {s.position, s.tangent})
        {
            EXPECT_FALSE(glm::any(glm::isnan(v)) || glm::any(glm::isinf(v)));
        }
    };

    // no points: the origin
    auto empty = bake_curve({});
    EXPECT_EQ(curve_length(empty), 0.f);
    expect_near(sample_curve(empty, 1.f).position, glm::vec3(0.f));
    expect_near(sample_curve(empty, 1.f).tangent, glm::vec3(0.f));

    // one point
    auto single = bake_curve(create_curve({{1.f, 2.f, 3.f}}));
    EXPECT_EQ(curve_length(single), 0.f);
    expect_near(sample_curve(single, 0.f).position, {1.f, 2.f, 3.f});

    // duplicate points
    auto duplicates = bake_curve(create_curve({{0.f, 0.f, 0.f}, {0.f, 0.f, 0.f}, {1.f, 0.f, 0.f}, {1.f, 0.f, 0.f}}));
    EXPECT_NEAR(curve_length(duplicates), 1.f, 1.e-4f);
    for(uint32_t i = 0; i <= 100; ++i) { expect_finite(sample_curve(duplicates, static_cast<float>(i) / 100.f)); }

    // free handles of length zero: the tangent at the ends comes from a short step
    auto curve = create_curve({{0.f, 0.f, 0.f}, {1.f, 0.f, 0.f}});
    for(auto &p: curve.points) { p.auto_handles = false; }
    auto zero_handles = bake_curve(curve);
    expect_near(sample_curve(zero_handles, 0.f).tangent, {1.f, 0.f, 0.f});
    expect_near(sample_curve(zero_handles, curve_length(zero_handles)).tangent, {1.f, 0.f, 0.f});
}

TEST(Curve, frozen_handles)
{
    for(bool closed: {false, true})
    {
        // turn every auto-handle into a free one, with the handles it had
        auto curve = create_curve(test_points, closed);
        const auto handles = curve_handles(curve);
        ASSERT_EQ(handles.size(), curve.points.size());

        auto frozen = curve;
        for(size_t i = 0; i < frozen.points.size(); ++i)
        {
            std::tie(frozen.points[i].in_handle, frozen.points[i].out_handle) = handles[i];
            frozen.points[i].auto_handles = false;
        }
        EXPECT_EQ(curve_handles(frozen), handles);

        const auto baked = bake_curve(curve), baked_frozen = bake_curve(frozen);
        ASSERT_EQ(baked.segments.size(), baked_frozen.segments.size());
        for(size_t i = 0; i < baked.segments.size(); ++i)
        {
            for(size_t j = 0; j < 4; ++j) { expect_near(baked.segments[i][j], baked_frozen.segments[i][j]); }
        }
    }

    // a single point has no neighbours: auto gives zero, a free handle stays
    auto single = create_curve({{1.f, 2.f, 3.f}});
    EXPECT_EQ(curve_handles(single).front().second, glm::vec3(0.f));
    single.points.front() = {.position = {1.f, 2.f, 3.f}, .out_handle = {1.f, 0.f, 0.f}, .auto_handles = false};
    EXPECT_EQ(curve_handles(single).front().second, glm::vec3(1.f, 0.f, 0.f));
}
