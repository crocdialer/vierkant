#pragma once

#include <cereal/cereal.hpp>
#include <vierkant/serializable_components.hpp>

namespace test_app
{
template<class Archive>
void serialize(Archive &archive, health_component_t &health)
{ archive(cereal::make_nvp("value", health.value)); }
}// namespace test_app
