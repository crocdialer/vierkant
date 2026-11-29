#pragma once

#include <cereal/cereal.hpp>
#include <vierkant/serializable_components.hpp>

namespace test_app
{
template<class Archive>
void serialize(Archive &archive, health_component_t &health)
{ archive(cereal::make_nvp("value", health.value)); }

template<class Archive>
void serialize(Archive &archive, tag_component_t &tag)
{ archive(cereal::make_nvp("value", tag.value)); }
}// namespace test_app
