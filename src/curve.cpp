#include <algorithm>
#include <limits>
#include <tuple>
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

//! normalized direction at 't'. a zero derivative (handle of length zero) uses a short step along the curve
glm::vec3 segment_tangent(const std::array<glm::vec3, 4> &segment, float t)
{
    glm::vec3 dir = bezier_derivative(segment, t);
    if(glm::length(dir) < eps)
    {
        constexpr float h = 1.e-3f;
        const glm::vec3 p = bezier(segment, t);
        dir = t < .5f ? bezier(segment, t + h) - p : p - bezier(segment, t - h);
    }
    return glm::length(dir) > eps ? glm::normalize(dir) : glm::vec3(0.f);
}

//! 'v' without its part along 't', normalized. falls back to the x- or z-axis if 'v' is parallel to 't'
glm::vec3 perpendicular(const glm::vec3 &v, const glm::vec3 &t)
{
    for(const auto &w: {v, glm::vec3(1.f, 0.f, 0.f), glm::vec3(0.f, 0.f, 1.f)})
    {
        const glm::vec3 p = w - glm::dot(w, t) * t;
        if(glm::length(p) > 1.e-3f) { return glm::normalize(p); }
    }
    return glm::vec3(0.f, 1.f, 0.f);
}

//! segment and parameter of sample 'k'
std::pair<size_t, float> sample_param(const baked_curve_t &baked, size_t k)
{
    constexpr uint32_t num_samples = baked_curve_t::samples_per_segment;
    const size_t s = std::min<size_t>(k / num_samples, baked.segments.size() - 1);
    return {s, static_cast<float>(k - s * num_samples) / num_samples};
}

//! carries normal 'n' from (p0, t0) to (p1, t1) by double reflection (Wang et al. 2008): no turn around the tangent
glm::vec3 transport_normal(glm::vec3 n, glm::vec3 t0, const glm::vec3 &p0, const glm::vec3 &p1, const glm::vec3 &t1)
{
    const glm::vec3 v1 = p1 - p0;
    if(const float c1 = glm::dot(v1, v1); c1 > eps * eps)
    {
        n -= 2.f / c1 * glm::dot(v1, n) * v1;
        t0 -= 2.f / c1 * glm::dot(v1, t0) * v1;
    }
    const glm::vec3 v2 = t1 - t0;
    if(const float c2 = glm::dot(v2, v2); c2 > eps * eps) { n -= 2.f / c2 * glm::dot(v2, n) * v2; }
    return perpendicular(n, t1);
}

//! position and tangent at sample 'k'
std::pair<glm::vec3, glm::vec3> sample_point(const baked_curve_t &baked, size_t k)
{
    const auto [s, t] = sample_param(baked, k);
    return {bezier(baked.segments[s], t), segment_tangent(baked.segments[s], t)};
}

//! rotation-minimizing normals. a closed curve spreads the twist at its seam
std::vector<glm::vec3> curve_normals(const baked_curve_t &baked)
{
    const size_t num = baked.lengths.size();
    std::vector<glm::vec3> positions(num), tangents(num), normals(num);
    for(size_t k = 0; k < num; ++k) { std::tie(positions[k], tangents[k]) = sample_point(baked, k); }
    normals[0] = perpendicular(glm::vec3(0.f, 1.f, 0.f), tangents[0]);

    for(size_t k = 1; k < num; ++k)
    {
        normals[k] = transport_normal(normals[k - 1], tangents[k - 1], positions[k - 1], positions[k], tangents[k]);
    }

    // turn around the tangent, evenly by length, so the last normal meets the first
    const float length = baked.lengths.back();
    if(baked.closed && length > 0.f)
    {
        const glm::vec3 &t = tangents.back(), &n = normals.back();
        const glm::vec3 target = perpendicular(normals.front(), t);
        const float angle = std::atan2(glm::dot(glm::cross(n, target), t), glm::dot(n, target));
        for(size_t k = 0; k < num; ++k)
        {
            const float a = angle * baked.lengths[k] / length;
            normals[k] = normals[k] * std::cos(a) + glm::cross(tangents[k], normals[k]) * std::sin(a);
        }
    }
    return normals;
}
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
        ret.normals.assign(num_samples + 1, glm::vec3(0.f, 1.f, 0.f));
        return ret;
    }
    const auto handles = curve_handles(curve);

    const int64_t num_segments = curve.closed ? n : n - 1;
    ret.closed = curve.closed;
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
    ret.normals = curve_normals(ret);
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
    ret.tangent = segment_tangent(segment, t);

    // carry the normals at both ends of the interval to the point, then blend
    const auto [p0, tangent0] = sample_point(baked, i);
    const auto [p1, tangent1] = sample_point(baked, i + 1);
    const glm::vec3 n0 = transport_normal(baked.normals[i], tangent0, p0, ret.position, ret.tangent);
    const glm::vec3 n1 = transport_normal(baked.normals[i + 1], tangent1, p1, ret.position, ret.tangent);
    ret.normal = perpendicular(glm::mix(n0, n1, frac), ret.tangent);
    return ret;
}

float closest_distance(const baked_curve_t &baked, const glm::vec3 &point)
{
    const auto &lengths = baked.lengths;
    const float length = lengths.back();
    const size_t last = lengths.size() - 1;

    // nearest sample
    size_t k = 0;
    float best = std::numeric_limits<float>::max();
    for(size_t j = 0; j <= last; ++j)
    {
        const auto [s, t] = sample_param(baked, j);
        if(const float d2 = glm::length2(bezier(baked.segments[s], t) - point); d2 < best)
        {
            best = d2;
            k = j;
        }
    }

    // the intervals next to it. a closed curve wraps around
    auto wrap = [&](float d) { return baked.closed && length > 0.f ? d - length * std::floor(d / length) : d; };
    float lo = lengths[k], hi = lengths[k];
    if(k > 0) { lo = lengths[k - 1]; }
    else if(baked.closed) { lo = lengths[last - 1] - length; }
    if(k < last) { hi = lengths[k + 1]; }
    else if(baked.closed) { hi = length + lengths[1]; }

    // the distance to 'point' has a minimum where the curve turns from moving towards it to moving away
    auto slope = [&](float d) {
        const auto s = sample_curve(baked, wrap(d));
        return glm::dot(s.position - point, s.tangent);
    };
    auto dist2 = [&](float d) { return glm::length2(sample_curve(baked, wrap(d)).position - point); };

    float ret = lengths[k];
    for(auto [a, b]: {std::pair(lo, lengths[k]), std::pair(lengths[k], hi)})
    {
        if(!(slope(a) < 0.f && slope(b) > 0.f)) { continue; }
        for(uint32_t i = 0; i < 24; ++i)
        {
            const float mid = .5f * (a + b);
            (slope(mid) < 0.f ? a : b) = mid;
        }
        if(const float d = .5f * (a + b); dist2(d) < dist2(ret)) { ret = d; }
    }
    return wrap(ret);
}

}// namespace vierkant
