//
// Created by crocdialer on 12/20/19.
//

#pragma once

#include <optional>

#include <crocore/define_class_ptr.hpp>
#include <vierkant/Input.hpp>
#include <vierkant/character.hpp>
#include <vierkant/transform.hpp>

namespace vierkant
{

DEFINE_CLASS_PTR(CameraControl)

class CameraControl
{
public:
    virtual ~CameraControl() = default;

    using transform_cb_t = std::function<void(const vierkant::transform_t &)>;

    bool enabled = true;

    glm::vec2 screen_size = {};

    transform_cb_t transform_cb = {};

    glm::vec2 mouse_sensitivity = {1.f, 1.f};
    glm::vec2 mouse_wheel_sensitivity = {1.f, 1.f};
    glm::vec2 joystick_sensitivity = {1.f, 1.f};

    virtual void update(double time_delta) = 0;

    virtual vierkant::mouse_delegate_t mouse_delegate() = 0;

    virtual vierkant::key_delegate_t key_delegate() = 0;

    virtual vierkant::joystick_delegate_t joystick_delegate() = 0;

    [[nodiscard]] virtual vierkant::transform_t transform() const = 0;
};

//! eased transition between spherical coordinates (pitch, yaw)
struct spherical_transition_t
{
    glm::vec2 start = {};

    //! offset towards target, shortest way around in yaw
    glm::vec2 diff = {};

    double elapsed = 0.0;
};

DEFINE_CLASS_PTR(OrbitCamera)

class OrbitCamera : public CameraControl
{
public:
    glm::vec3 look_at = glm::vec3(0.f);

    // (phi, theta)
    glm::vec2 spherical_coords = {0.f, glm::half_pi<float>()};

    float distance = 1.f;

    bool invert_trackpad_scroll = true;

    void update(double time_delta) override;

    vierkant::key_delegate_t key_delegate() override { return {}; };

    vierkant::mouse_delegate_t mouse_delegate() override;

    vierkant::joystick_delegate_t joystick_delegate() override;

    [[nodiscard]] vierkant::transform_t transform() const override;

    static OrbitCameraUPtr create() { return std::make_unique<OrbitCamera>(); }

    //! orbit by 'diff' in degrees (yaw, pitch), ends a running transition
    void orbit(const glm::vec2 &diff);

    //! start a transition towards a view-direction, from pivot towards camera
    void view_from(const glm::vec3 &direction);

private:
    void pan(const glm::vec2 &diff);

    void mouse_press(const MouseEvent &e);

    void mouse_drag(const MouseEvent &e);

    [[nodiscard]] inline glm::quat rotation() const { return {glm::vec3(spherical_coords, 0.f)}; }

    glm::ivec2 m_last_pos{};

    std::optional<spherical_transition_t> m_transition;

    std::vector<Joystick> m_last_joystick_states;
};

DEFINE_CLASS_PTR(FlyCamera)

class FlyCamera : public CameraControl
{
public:
    glm::vec3 position = {0.0f, 0.0f, 0.0f};

    // (phi, theta)
    glm::vec2 spherical_coords = {0.f, glm::half_pi<float>()};

    float move_speed = 1.f;

    void update(double time_delta) override;

    vierkant::mouse_delegate_t mouse_delegate() override;

    vierkant::key_delegate_t key_delegate() override;

    vierkant::joystick_delegate_t joystick_delegate() override;

    vierkant::transform_t transform() const override;

    static FlyCameraUPtr create() { return std::make_unique<FlyCamera>(); }

    //! rotate by 'diff' in degrees (yaw, pitch), ends a running transition
    void orbit(const glm::vec2 &diff);

    //! start a transition towards looking along -direction, the position does not change
    void view_from(const glm::vec3 &direction);

private:
    [[nodiscard]] inline glm::quat rotation() const { return {glm::vec3(spherical_coords, 0.f)}; }

    std::unordered_map<int, bool> m_keys;

    std::vector<Joystick> m_last_joystick_states;
    glm::ivec2 m_last_cursor_pos{};

    std::optional<spherical_transition_t> m_transition;
};

DEFINE_CLASS_PTR(PlayerControl)

//! gathers input for a vierkant::character_t and provides the matching eye-orientation.
class PlayerControl : public CameraControl
{
public:
    // (pitch, yaw)
    glm::vec2 spherical_coords = {0.f, 0.f};

    void update(double time_delta) override;

    //! copy the gathered input-state into a character. consumes a pending jump-press
    void apply(vierkant::character_t &character);

    vierkant::mouse_delegate_t mouse_delegate() override;

    vierkant::key_delegate_t key_delegate() override;

    vierkant::joystick_delegate_t joystick_delegate() override;

    //! eye-orientation only, with no translation: the eye-position comes from the controlled object,
    //! which the camera is expected to be parented to
    [[nodiscard]] vierkant::transform_t transform() const override;

    static PlayerControlUPtr create() { return std::make_unique<PlayerControl>(); }

private:
    void orbit(const glm::vec2 &diff);

    [[nodiscard]] inline glm::quat rotation() const { return {glm::vec3(spherical_coords, 0.f)}; }

    //! gathered per-frame input, see character_t
    glm::vec2 m_move = {};
    bool m_jump = false;

    std::unordered_map<int, bool> m_keys;

    std::vector<Joystick> m_last_joystick_states;
    glm::ivec2 m_last_cursor_pos{};
};

}// namespace vierkant