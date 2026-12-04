#include <algorithm>
#include <vierkant/curve.hpp>

namespace vierkant
{

namespace
{
constexpr float eps = 1.e-6f;

glm::vec3 bezier(const std::array<glm::vec3, 4> &p, float t)
{
    const float s = 1.f - t;
    return s * s * s * p[0] + 3.f * s * s * t * p[1] + 3.f * s * t * t * p[2] + t * t * t * p[3];
}

glm::vec3 bezier_derivative(const std::array<glm::vec3, 4> &p, float t)
{
    const float s = 1.f - t;
    return 3.f * s * s * (p[1] - p[0]) + 6.f * s * t * (p[2] - p[1]) + 3.f * t * t * (p[3] - p[2]);
}

//! centripetal knot-interval, clamped so duplicate points do not divide by zero
float knot_interval(const glm::vec3 &a, const glm::vec3 &b) { return std::max(std::sqrt(glm::length(b - a)), eps); }
}// namespace

std::vector<std::pair<glm::vec3, glm::vec3>> curve_handles(const curve_t &curve)
{
    const auto &points = curve.points;
    const auto n = static_cast<int64_t>(points.size());

    // neighbour positions. an open curve gets a mirrored phantom point at each end
    auto position = [&](int64_t i) -> glm::vec3 {
        if(curve.closed) { return points[(i % n + n) % n].position; }
        if(i < 0) { return 2.f * points[0].position - points[1].position; }
        if(i >= n) { return 2.f * points[n - 1].position - points[n - 2].position; }
        return points[i].position;
    };

    std::vector<std::pair<glm::vec3, glm::vec3>> handles(n);
    for(int64_t i = 0; i < n; ++i)
    {
        if(!points[i].auto_handles)
        {
            handles[i] = {points[i].in_handle, points[i].out_handle};
            continue;
        }

        // a single point has no neighbours
        if(n < 2) { continue; }
        const glm::vec3 prev = position(i - 1), p = position(i), next = position(i + 1);
        const float d0 = knot_interval(prev, p), d1 = knot_interval(p, next);
        const glm::vec3 m = (p - prev) / d0 - (next - prev) / (d0 + d1) + (next - p) / d1;
        handles[i] = {-m * d0 / 3.f, m * d1 / 3.f};
    }
    return handles;
}

baked_curve_t bake_curve(const curve_t &curve)
{
    constexpr uint32_t num_samples = baked_curve_t::samples_per_segment;
    const auto &points = curve.points;
    const auto n = static_cast<int64_t>(points.size());
    baked_curve_t ret;

    if(n < 2)
    {
        const glm::vec3 p = n ? points[0].position : glm::vec3(0.f);
        ret.segments = {{p, p, p, p}};
        ret.lengths.assign(num_samples + 1, 0.f);
        return ret;
    }
    const auto handles = curve_handles(curve);

    const int64_t num_segments = curve.closed ? n : n - 1;
    ret.segments.reserve(num_segments);
    ret.lengths.reserve(num_segments * num_samples + 1);
    ret.lengths.push_back(0.f);

    for(int64_t i = 0; i < num_segments; ++i)
    {
        const auto &a = points[i].position, &b = points[(i + 1) % n].position;
        const auto &segment = ret.segments.emplace_back(
                std::array<glm::vec3, 4>{a, a + handles[i].second, b + handles[(i + 1) % n].first, b});

        glm::vec3 last = a;
        for(uint32_t j = 1; j <= num_samples; ++j)
        {
            const glm::vec3 p = bezier(segment, static_cast<float>(j) / num_samples);
            ret.lengths.push_back(ret.lengths.back() + glm::length(p - last));
            last = p;
        }
    }
    return ret;
}

float curve_length(const baked_curve_t &baked) { return baked.lengths.back(); }

curve_sample_t sample_curve(const baked_curve_t &baked, float distance)
{
    constexpr uint32_t num_samples = baked_curve_t::samples_per_segment;
    const auto &lengths = baked.lengths;
    distance = std::clamp(distance, 0.f, lengths.back());

    // sample-interval [i, i + 1] that contains 'distance'
    const auto upper = std::upper_bound(lengths.begin(), lengths.end(), distance) - lengths.begin();
    const size_t i = std::min<size_t>(std::max<ptrdiff_t>(upper, 1) - 1, lengths.size() - 2);
    const float span = lengths[i + 1] - lengths[i];
    const float frac = span > 0.f ? (distance - lengths[i]) / span : 0.f;

    // parameter at 'frac': cubic hermite, with slopes from the exact speed at both ends.
    // shared slopes keep the speed continuous across intervals.
    // slopes are relative to the secant, inside a circle of radius 3 the result is monotonic (Fritsch-Carlson)
    const auto &segment = baked.segments[i / num_samples];
    constexpr float dt = 1.f / num_samples;
    const float t0 = static_cast<float>(i % num_samples) * dt;
    auto slope = [&](float t) {
        const float speed = glm::length(bezier_derivative(segment, t)) * dt;
        return speed > 0.f ? std::min(span / speed, 3.f) : 3.f;
    };
    float m0 = slope(t0), m1 = slope(t0 + dt);
    if(const float r = std::sqrt(m0 * m0 + m1 * m1); r > 3.f)
    {
        m0 *= 3.f / r;
        m1 *= 3.f / r;
    }
    const float f2 = frac * frac, f3 = f2 * frac;
    const float t = t0 + dt * ((-2.f * f3 + 3.f * f2) + (f3 - 2.f * f2 + frac) * m0 + (f3 - f2) * m1);

    curve_sample_t ret;
    ret.position = bezier(segment, t);

    // a zero derivative (handle of length zero): use a short step along the curve
    glm::vec3 dir = bezier_derivative(segment, t);
    if(glm::length(dir) < eps)
    {
        constexpr float h = 1.e-3f;
        dir = t < .5f ? bezier(segment, t + h) - ret.position : ret.position - bezier(segment, t - h);
    }
    ret.tangent = glm::length(dir) > eps ? glm::normalize(dir) : glm::vec3(0.f);
    return ret;
}

}// namespace vierkant
