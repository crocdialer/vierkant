//
// Created by crocdialer on 12/20/19.
//

#include "vierkant/CameraControl.hpp"
#include <algorithm>

namespace vierkant
{

namespace
{

//! duration of a spherical_transition_t in seconds
constexpr double transition_duration = 0.2;

float wrap_yaw(float yaw) { return std::fmod(yaw + glm::two_pi<float>(), glm::two_pi<float>()); }

std::optional<spherical_transition_t> create_transition(const glm::vec2 &spherical_coords, const glm::vec3 &direction)
{
    const glm::vec3 d = glm::normalize(direction);
    glm::vec2 target = {-std::asin(std::clamp(d.y, -1.f, 1.f)), 0.f};

    // yaw is undefined at the poles, keep zero there
    if(d.x * d.x + d.z * d.z > 1.e-6f) { target.y = std::atan2(d.x, d.z); }

    glm::vec2 diff = target - spherical_coords;
    diff.y = std::remainder(diff.y, glm::two_pi<float>());
    if(glm::length2(diff) < 1.e-12f) { return {}; }
    return spherical_transition_t{spherical_coords, diff};
}

//! advance a transition, return true if 'spherical_coords' changed
bool update_transition(std::optional<spherical_transition_t> &transition, double time_delta,
                       glm::vec2 &spherical_coords)
{
    if(!transition) { return false; }
    transition->elapsed += time_delta;

    const auto t = static_cast<float>(std::min(transition->elapsed / transition_duration, 1.0));
    spherical_coords = transition->start + glm::smoothstep(0.f, 1.f, t) * transition->diff;
    spherical_coords.y = wrap_yaw(spherical_coords.y);
    if(t >= 1.f) { transition.reset(); }
    return true;
}

}// namespace

void OrbitCamera::update(double time_delta)
{
    if(!enabled) { return; }

    bool needs_update = update_transition(m_transition, time_delta, spherical_coords);

    // joystick-controls
    auto joystick_states = std::move(m_last_joystick_states);

    if(!joystick_states.empty())
    {
        constexpr float js_sensitivity = 250.f;
        constexpr float zoom_sensitivity = 0.1f;
        glm::vec2 pan_sensitivity = js_sensitivity * distance / screen_size;

        const auto &state = joystick_states[0];
        auto trigger = state.trigger();

        constexpr float deadzone_thresh = 0.008f;
        bool above_thresh = glm::length2(state.analog_right()) > deadzone_thresh ||
                            glm::length2(state.analog_left()) > deadzone_thresh ||
                            glm::length2(trigger) > deadzone_thresh;

        glm::vec2 pan_diff = pan_sensitivity * glm::vec2(-1, 1) * state.analog_left() * static_cast<float>(time_delta);

        glm::vec2 orbit_diff = js_sensitivity * -state.analog_right() * static_cast<float>(time_delta);

        trigger *= js_sensitivity * static_cast<float>(time_delta);
        float zoom = trigger.y - trigger.x;
        zoom *= zoom_sensitivity;

        if(above_thresh)
        {
            distance = std::max(.1f, distance - zoom);
            pan(pan_diff);
            orbit(orbit_diff);

            needs_update = true;
        }
    }
    if(needs_update && transform_cb) { transform_cb(transform()); }
}

void OrbitCamera::pan(const glm::vec2 &diff)
{
    auto rot = rotation();

    look_at -= glm::normalize(rot * glm::vec3(1, 0, 0)) * diff.x + glm::normalize(rot * glm::vec3(0, 1, 0)) * diff.y;
}

void OrbitCamera::view_from(const glm::vec3 &direction)
{ m_transition = create_transition(spherical_coords, direction); }

void OrbitCamera::orbit(const glm::vec2 &diff)
{
    if(diff != glm::vec2(0.f)) { m_transition.reset(); }
    spherical_coords += glm::vec2(glm::radians(diff.y), glm::radians(diff.x));
    spherical_coords.x = std::clamp(spherical_coords.x, -glm::half_pi<float>(), glm::half_pi<float>());
    spherical_coords.y = std::fmod(spherical_coords.y + glm::two_pi<float>(), glm::two_pi<float>());
}

void OrbitCamera::mouse_press(const MouseEvent &e)
{
    if(!enabled) { return; }
    m_last_pos = e.position();
}

void OrbitCamera::mouse_drag(const MouseEvent &e)
{
    if(!enabled) { return; }
    glm::vec2 diff = m_last_pos - e.position();
    m_last_pos = e.position();

    if(e.is_middle())
    {
        if(e.is_shift_down())
        {
            diff *= glm::vec2(-1, 1) * distance / screen_size;
            pan(diff);
        }
        else
        {
            orbit(diff);
        }
        if(transform_cb) { transform_cb(transform()); }
    }
}

vierkant::mouse_delegate_t OrbitCamera::mouse_delegate()
{
    vierkant::mouse_delegate_t ret = {};
    ret.mouse_press = [this](const MouseEvent &e) { mouse_press(e); };
    ret.mouse_drag = [this](const MouseEvent &e) { mouse_drag(e); };
    ret.mouse_wheel = [this](const vierkant::MouseEvent &e) {
        if(enabled)
        {
            if(e.is_trackpad_scroll())
            {
                float trackpad_sign = invert_trackpad_scroll ? -1.f : 1.f;
                if(e.is_control_down())
                {
                    float scroll_gain = e.is_shift_down() ? .1f : 1.f;
                    distance = std::max(.1f, distance - scroll_gain * trackpad_sign * e.wheel_increment().y);
                }
                else if(e.is_shift_down())
                {
                    glm::vec2 scroll_gain = mouse_wheel_sensitivity * distance / screen_size;
                    pan(scroll_gain * glm::vec2(-1, 1) * trackpad_sign * e.wheel_increment());
                }
                else
                {
                    orbit(mouse_wheel_sensitivity * trackpad_sign * e.wheel_increment());
                }
            }
            else
            {
                float scroll_gain = e.is_control_down() ? .1f : 1.f;
                distance = std::max(.1f, distance - scroll_gain * e.wheel_increment().y);
            }
            if(transform_cb) { transform_cb(transform()); }
        }
    };
    return ret;
}

vierkant::transform_t OrbitCamera::transform() const
{
    auto rot = rotation();
    return {look_at + rot * glm::vec3(0, 0, distance), rot};
}

vierkant::joystick_delegate_t OrbitCamera::joystick_delegate()
{
    joystick_delegate_t ret = {};
    ret.joystick_cb = [&](auto states) { m_last_joystick_states = std::move(states); };
    return ret;
}

void FlyCamera::update(double time_delta)
{
    if(enabled)
    {
        glm::vec3 move_mask(0.f);
        bool needs_update = update_transition(m_transition, time_delta, spherical_coords);

        for(const auto &[key, state]: m_keys)
        {
            if(state)
            {
                needs_update = true;

                switch(key)
                {
                    case vierkant::Key::_E:
                    case vierkant::Key::_PAGE_UP: move_mask.y += 1.f; break;

                    case vierkant::Key::_Q:
                    case vierkant::Key::_PAGE_DOWN: move_mask.y -= 1.f; break;

                    case vierkant::Key::_D:
                    case vierkant::Key::_RIGHT: move_mask.x += 1.f; break;

                    case vierkant::Key::_A:
                    case vierkant::Key::_LEFT: move_mask.x -= 1.f; break;

                    case vierkant::Key::_W:
                    case vierkant::Key::_UP: move_mask.z -= 1.f; break;

                    case vierkant::Key::_S:
                    case vierkant::Key::_DOWN: move_mask.z += 1.f; break;
                    default: break;
                }
            }
        }

        // joystick-controls
        if(const auto joystick_states = std::move(m_last_joystick_states); !joystick_states.empty())
        {
            const auto &state = joystick_states[0];
            move_mask.x += state.analog_left().x;
            move_mask.z += state.analog_left().y;
            move_mask.y += (state.is_down(Joystick::Input::BUTTON_BUMPER_RIGHT) ? 1.f : 0.f) -
                           (state.is_down(Joystick::Input::BUTTON_BUMPER_LEFT) ? 1.f : 0.f);

            // raw diff
            glm::vec2 diff = -state.analog_right() * static_cast<float>(time_delta);

            if(glm::length2(move_mask) > 0.f || glm::length2(state.analog_right()) > 0.01)
            {
                constexpr float controller_sensitivity = 250.f;
                diff *= controller_sensitivity * joystick_sensitivity;
                orbit(diff);
                needs_update = true;
            }
        }

        if(needs_update)
        {
            position += static_cast<float>(time_delta) * move_speed *
                        (rotation() * glm::vec3(move_mask.x, 0.f, move_mask.z) + glm::vec3(0.f, move_mask.y, 0.f));
            if(transform_cb) { transform_cb(transform()); }
        }
    }
}

vierkant::mouse_delegate_t FlyCamera::mouse_delegate()
{
    vierkant::mouse_delegate_t ret = {};
    ret.mouse_press = [this](const MouseEvent &e) {
        if(!enabled) { return; }
        m_last_cursor_pos = e.position();
    };
    ret.mouse_drag = [this](const MouseEvent &e) {
        if(enabled && e.is_middle())
        {
            glm::vec2 diff = m_last_cursor_pos - e.position();
            diff *= mouse_sensitivity;
            orbit(diff);
            m_last_cursor_pos = e.position();
            if(transform_cb) { transform_cb(transform()); }
        }
    };
    return ret;
}

vierkant::key_delegate_t FlyCamera::key_delegate()
{
    vierkant::key_delegate_t ret = {};
    ret.key_press = [this](const vierkant::KeyEvent &e) {
        switch(e.code())
        {
            case vierkant::Key::_A:
            case vierkant::Key::_S:
            case vierkant::Key::_D:
            case vierkant::Key::_W:
            case vierkant::Key::_Q:
            case vierkant::Key::_E:
            case vierkant::Key::_PAGE_UP:
            case vierkant::Key::_PAGE_DOWN:
            case vierkant::Key::_RIGHT:
            case vierkant::Key::_LEFT:
            case vierkant::Key::_UP:
            case vierkant::Key::_DOWN:
                m_keys[e.code()] = true;
                if(enabled && transform_cb) { transform_cb(transform()); }
            default: break;
        }
    };
    ret.key_release = [this](const vierkant::KeyEvent &e) {
        switch(e.code())
        {
            case vierkant::Key::_A:
            case vierkant::Key::_S:
            case vierkant::Key::_D:
            case vierkant::Key::_W:
            case vierkant::Key::_Q:
            case vierkant::Key::_E:
            case vierkant::Key::_PAGE_UP:
            case vierkant::Key::_PAGE_DOWN:
            case vierkant::Key::_RIGHT:
            case vierkant::Key::_LEFT:
            case vierkant::Key::_UP:
            case vierkant::Key::_DOWN:
                m_keys[e.code()] = false;
                if(enabled && transform_cb) { transform_cb(transform()); }
            default: break;
        }
    };
    return ret;
}

vierkant::joystick_delegate_t FlyCamera::joystick_delegate()
{
    joystick_delegate_t ret = {};
    ret.joystick_cb = [&](auto states) { m_last_joystick_states = std::move(states); };
    return ret;
}

vierkant::transform_t FlyCamera::transform() const { return {position, rotation()}; }

void FlyCamera::view_from(const glm::vec3 &direction) { m_transition = create_transition(spherical_coords, direction); }

void FlyCamera::orbit(const glm::vec2 &diff)
{
    if(diff != glm::vec2(0.f)) { m_transition.reset(); }
    spherical_coords += glm::vec2(glm::radians(diff.y), glm::radians(diff.x));
    spherical_coords.x = std::clamp(spherical_coords.x, -glm::half_pi<float>(), glm::half_pi<float>());
    spherical_coords.y = std::fmod(spherical_coords.y + glm::two_pi<float>(), glm::two_pi<float>());
}

void PlayerControl::update(double time_delta)
{
    m_move = {};
    if(!enabled) { return; }

    for(const auto &[key, state]: m_keys)
    {
        if(!state) { continue; }

        switch(key)
        {
            case vierkant::Key::_D:
            case vierkant::Key::_RIGHT: m_move.x += 1.f; break;

            case vierkant::Key::_A:
            case vierkant::Key::_LEFT: m_move.x -= 1.f; break;

            case vierkant::Key::_W:
            case vierkant::Key::_UP: m_move.y += 1.f; break;

            case vierkant::Key::_S:
            case vierkant::Key::_DOWN: m_move.y -= 1.f; break;
            default: break;
        }
    }

    // joystick-controls
    auto joystick_states = std::move(m_last_joystick_states);

    if(!joystick_states.empty())
    {
        const auto &state = joystick_states[0];
        m_move.x += state.analog_left().x;
        m_move.y -= state.analog_left().y;

        auto it = state.input_events().find(Joystick::Input::BUTTON_A);
        if(it != state.input_events().end() && it->second == Joystick::Event::BUTTON_PRESS) { m_jump = true; }

        if(glm::length2(state.analog_right()) > 0.01f)
        {
            constexpr float controller_sensitivity = 250.f;
            orbit(-state.analog_right() * static_cast<float>(time_delta) * controller_sensitivity *
                  joystick_sensitivity);
        }
    }
}

void PlayerControl::apply(vierkant::character_t &character)
{
    character.move = m_move;
    character.pitch = spherical_coords.x;
    character.yaw = spherical_coords.y;

    // a press is latched until it is handed over, otherwise it can fall between two frames
    character.jump = m_jump;
    m_jump = false;
}

vierkant::mouse_delegate_t PlayerControl::mouse_delegate()
{
    vierkant::mouse_delegate_t ret = {};
    ret.mouse_press = [this](const MouseEvent &e) {
        if(enabled) { m_last_cursor_pos = e.position(); }
    };
    ret.mouse_move = [this](const MouseEvent &e) {
        if(!enabled) { return; }
        orbit(glm::vec2(m_last_cursor_pos - e.position()) * mouse_sensitivity);
        m_last_cursor_pos = e.position();
    };
    return ret;
}

vierkant::key_delegate_t PlayerControl::key_delegate()
{
    vierkant::key_delegate_t ret = {};
    ret.key_press = [this](const vierkant::KeyEvent &e) {
        switch(e.code())
        {
            case vierkant::Key::_SPACEBAR: m_jump = true; break;

            case vierkant::Key::_A:
            case vierkant::Key::_S:
            case vierkant::Key::_D:
            case vierkant::Key::_W:
            case vierkant::Key::_RIGHT:
            case vierkant::Key::_LEFT:
            case vierkant::Key::_UP:
            case vierkant::Key::_DOWN: m_keys[e.code()] = true; break;
            default: break;
        }
    };
    ret.key_release = [this](const vierkant::KeyEvent &e) {
        switch(e.code())
        {
            case vierkant::Key::_A:
            case vierkant::Key::_S:
            case vierkant::Key::_D:
            case vierkant::Key::_W:
            case vierkant::Key::_RIGHT:
            case vierkant::Key::_LEFT:
            case vierkant::Key::_UP:
            case vierkant::Key::_DOWN: m_keys[e.code()] = false; break;
            default: break;
        }
    };
    return ret;
}

vierkant::joystick_delegate_t PlayerControl::joystick_delegate()
{
    joystick_delegate_t ret = {};
    ret.joystick_cb = [this](auto states) { m_last_joystick_states = std::move(states); };
    return ret;
}

vierkant::transform_t PlayerControl::transform() const { return {.rotation = rotation()}; }

void PlayerControl::orbit(const glm::vec2 &diff)
{
    spherical_coords += glm::vec2(glm::radians(diff.y), glm::radians(diff.x));
    spherical_coords.x = std::clamp(spherical_coords.x, -glm::half_pi<float>(), glm::half_pi<float>());
    spherical_coords.y = std::fmod(spherical_coords.y + glm::two_pi<float>(), glm::two_pi<float>());
}

}// namespace vierkant