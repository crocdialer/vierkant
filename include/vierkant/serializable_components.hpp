#pragma once

#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <vierkant/Camera.hpp>
#include <vierkant/Object3D.hpp>
#include <vierkant/Scene.hpp>
#include <vierkant/animation.hpp>
#include <vierkant/physics_context.hpp>
#include <vierkant/punctual_light.hpp>

namespace vierkant
{

//! per-component traits, 'id' is the stable key in scene files
template<typename T>
struct component_traits;

template<>
struct component_traits<animation_component_t>
{
    static constexpr char id[] = "animation";
};

template<>
struct component_traits<physics_component_t>
{
    static constexpr char id[] = "physics";
};

template<>
struct component_traits<constraint_component_t>
{
    static constexpr char id[] = "constraint";
};

template<>
struct component_traits<camera_component_t>
{
    static constexpr char id[] = "camera";
};

template<>
struct component_traits<lightsource_component_t>
{
    static constexpr char id[] = "lightsource";
};

template<>
struct component_traits<emitter_component_t>
{
    static constexpr char id[] = "emitter";
};

template<>
struct component_traits<lifetime_component_t>
{
    static constexpr char id[] = "lifetime";
};

//! all components that are saved with a scene-node
using component_variant_t =
        std::variant<animation_component_t, physics_component_t, constraint_component_t, camera_component_t,
                     lightsource_component_t, emitter_component_t, lifetime_component_t>;

//! the components of one scene-node, at most one per type
struct component_list_t
{ std::vector<component_variant_t> entries; };

//! calls f(std::type_identity<T>{}) for each type in component_variant_t
template<typename F>
constexpr void for_each_component_type(F &&f)
{
    [&f]<size_t... I>(std::index_sequence<I...>) {
        (f(std::type_identity<std::variant_alternative_t<I, component_variant_t>>{}), ...);
    }(std::make_index_sequence<std::variant_size_v<component_variant_t>>{});
}

namespace detail
{
template<typename... Ts>
constexpr bool unique_component_ids(std::type_identity<std::variant<Ts...>>)
{
    constexpr std::string_view ids[] = {component_traits<Ts>::id...};
    for(size_t i = 0; i < sizeof...(Ts); ++i)
    {
        for(size_t j = i + 1; j < sizeof...(Ts); ++j)
        {
            if(ids[i] == ids[j]) { return false; }
        }
    }
    return true;
}
}// namespace detail

static_assert(detail::unique_component_ids(std::type_identity<component_variant_t>{}), "component-ids must be unique");

}// namespace vierkant
