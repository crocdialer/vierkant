#pragma once

//! JSON-archive support for vierkant::component_list_t: one object, keyed by component-id.
//! unknown ids are skipped with a warning. their payload must be a JSON object or array.

#include <string_view>

#include <cereal/archives/json.hpp>
#include <cereal/types/unordered_set.hpp>// collision::mesh_t::entry_indices
#include <spdlog/spdlog.h>
#include <vierkant/serializable_components.hpp>

#include "animation_cereal.hpp"
#include "collision_cereal.hpp"
#include "components.hpp"

// serialize() for the app components, see VIERKANT_EXTRA_COMPONENTS_HEADER
#ifdef VIERKANT_EXTRA_COMPONENTS_SERIALIZATION_HEADER
#include VIERKANT_EXTRA_COMPONENTS_SERIALIZATION_HEADER
#endif

namespace vierkant
{

inline void save(cereal::JSONOutputArchive &ar, const component_list_t &list)
{
    for(const auto &entry: list.entries)
    {
        std::visit([&ar]<typename T>(const T &cmp) { ar(cereal::make_nvp(component_traits<T>::id, cmp)); }, entry);
    }
}

inline void load(cereal::JSONInputArchive &ar, component_list_t &list)
{
    list.entries.clear();

    while(const char *name = ar.getNodeName())
    {
        const std::string_view id = name;
        bool known = false;

        for_each_component_type([&]<typename T>(std::type_identity<T>) {
            if(known || id != component_traits<T>::id) { return; }
            known = true;
            ar(std::get<T>(list.entries.emplace_back(std::in_place_type<T>)));
        });

        if(!known)
        {
            spdlog::warn("skipping unknown component: '{}'", id);
            ar.startNode();
            ar.finishNode();
        }
    }
}

}// namespace vierkant
