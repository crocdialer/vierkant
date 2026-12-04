#include <algorithm>
#include <vierkant/follow_path.hpp>

namespace vierkant
{

const baked_curve_t &baked_path(const path_component_t &path)
{
    if(!path.baked || path.baked->first != path.curve) { path.baked = {path.curve, bake_curve(path.curve)}; }
    return path.baked->second;
}

float follow_path_progress(const follow_path_component_t &cmp)
{
    const float duration = cmp.duration;
    if(duration <= 0.f) { return 1.f; }

    // ease-phases share the duration, if they do not fit
    float ease_in = std::max(cmp.ease_in, 0.f), ease_out = std::max(cmp.ease_out, 0.f);
    if(ease_in + ease_out > duration)
    {
        const float scale = duration / (ease_in + ease_out);
        ease_in *= scale;
        ease_out *= scale;
    }

    // peak speed, in fractions of the path per second
    const float speed = 1.f / (duration - .5f * (ease_in + ease_out));
    const float t = std::clamp(cmp.current_time, 0.f, duration);

    if(t < ease_in) { return speed * t * t / (2.f * ease_in); }
    if(t <= duration - ease_out) { return speed * (t - .5f * ease_in); }
    const float remaining = duration - t;
    return 1.f - speed * remaining * remaining / (2.f * ease_out);
}

}// namespace vierkant
