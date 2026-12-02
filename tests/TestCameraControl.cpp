#include <gtest/gtest.h>

#include <vierkant/CameraControl.hpp>

namespace
{

constexpr double dt = 1.0 / 60.0;

const std::vector<glm::vec3> axes = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};

//! direction from pivot towards camera
template<typename T>
glm::vec3 view_direction(const T &camera)
{ return camera.transform().rotation * glm::vec3(0, 0, 1); }

template<typename T>
void finish(T &camera)
{
    for(uint32_t i = 0; i < 60; ++i) { camera.update(dt); }
}

}// namespace

template<typename T>
class CameraControlTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        camera.screen_size = {800.f, 600.f};
        camera.transform_cb = [this](const vierkant::transform_t &) { num_updates++; };
    }

    T camera;
    uint32_t num_updates = 0;
};

using CameraTypes = ::testing::Types<vierkant::OrbitCamera, vierkant::FlyCamera>;
TYPED_TEST_SUITE(CameraControlTest, CameraTypes);

TYPED_TEST(CameraControlTest, view_from_reaches_direction)
{
    auto directions = axes;
    directions.emplace_back(1, 2, 3);
    directions.emplace_back(-3, -1, -2);

    for(const auto &direction: directions)
    {
        this->camera.spherical_coords = {-0.5f, 1.1f};
        this->camera.view_from(direction);
        finish(this->camera);
        const glm::vec3 d = view_direction(this->camera);
        EXPECT_NEAR(glm::distance(d, glm::normalize(direction)), 0.f, 1.e-6f);
        EXPECT_GE(this->camera.spherical_coords.y, 0.f);
        EXPECT_LT(this->camera.spherical_coords.y, glm::two_pi<float>());
    }
}

TYPED_TEST(CameraControlTest, view_from_pole_has_zero_yaw)
{
    // signed zeros would turn into a yaw of pi
    for(const auto &direction:
        {glm::vec3(0.f, 1.f, 0.f), glm::vec3(0.f, -1.f, 0.f), glm::vec3(-0.f, 1.f, -0.f), glm::vec3(-0.f, -1.f, -0.f)})
    {
        this->camera.spherical_coords = {0.f, 1.1f};
        this->camera.view_from(direction);
        finish(this->camera);
        EXPECT_NEAR(std::remainder(this->camera.spherical_coords.y, glm::two_pi<float>()), 0.f, 1.e-6f);
    }
}

TYPED_TEST(CameraControlTest, view_from_takes_shortest_yaw)
{
    // 350° -> +z, crosses the wrap-around
    this->camera.spherical_coords = {0.f, glm::radians(350.f)};
    this->camera.view_from({0, 0, 1});

    for(uint32_t i = 0; i < 60; ++i)
    {
        this->camera.update(dt);
        EXPECT_LE(std::abs(std::remainder(this->camera.spherical_coords.y, glm::two_pi<float>())), glm::radians(10.1f));
    }
}

TYPED_TEST(CameraControlTest, view_from_is_animated)
{
    this->camera.spherical_coords = {0.f, 0.f};
    this->camera.view_from({1, 0, 0});

    // nothing happens before the first update
    EXPECT_EQ(this->camera.spherical_coords.y, 0.f);

    this->camera.update(0.1);
    EXPECT_NEAR(this->camera.spherical_coords.y, glm::quarter_pi<float>(), 1.e-4f);

    this->camera.update(10.0);
    EXPECT_NEAR(this->camera.spherical_coords.y, glm::half_pi<float>(), 1.e-6f);
    EXPECT_EQ(this->num_updates, 2);

    // done, no more updates
    finish(this->camera);
    EXPECT_EQ(this->num_updates, 2);

    // already there
    this->camera.view_from({1, 0, 0});
    finish(this->camera);
    EXPECT_EQ(this->num_updates, 2);
}

TYPED_TEST(CameraControlTest, orbit_ends_transition)
{
    this->camera.spherical_coords = {0.f, 0.f};
    this->camera.view_from({1, 0, 0});
    this->camera.update(0.1);

    // no input, no effect
    this->camera.orbit({0.f, 0.f});
    this->camera.update(0.01);
    EXPECT_GT(this->camera.spherical_coords.y, glm::quarter_pi<float>() + 0.01f);

    this->camera.orbit({-1.f, 0.f});
    const auto coords = this->camera.spherical_coords;
    finish(this->camera);
    EXPECT_EQ(this->camera.spherical_coords, coords);
}

TYPED_TEST(CameraControlTest, disabled_does_not_animate)
{
    this->camera.enabled = false;
    this->camera.spherical_coords = {0.f, 0.f};
    this->camera.view_from({1, 0, 0});
    finish(this->camera);
    EXPECT_EQ(this->camera.spherical_coords, glm::vec2(0.f));
    EXPECT_EQ(this->num_updates, 0);
}

TEST(OrbitCamera, view_from_keeps_pivot_and_distance)
{
    vierkant::OrbitCamera camera;
    camera.look_at = {1.f, 2.f, 3.f};
    camera.distance = 5.f;
    camera.view_from({1, 0, 0});
    finish(camera);
    EXPECT_NEAR(glm::distance(camera.transform().translation, glm::vec3(6.f, 2.f, 3.f)), 0.f, 1.e-5f);
}

TEST(FlyCamera, view_from_keeps_position)
{
    vierkant::FlyCamera camera;
    camera.position = {1.f, 2.f, 3.f};
    camera.view_from({1, 0, 0});
    finish(camera);
    EXPECT_EQ(camera.transform().translation, glm::vec3(1.f, 2.f, 3.f));
}
