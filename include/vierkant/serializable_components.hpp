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

//! per-component traits, 'id' is the stable key in scene files.
//! optional: 'has', 'add' and 'addable', see component_has, component_add and component_addable.
template<typename T>
struct component_traits;

template<>
struct component_traits<animation_component_t>
{
    static constexpr char id[] = "animation";

    //! indexes into the animations of a mesh
    static constexpr bool addable = false;
};

template<>
struct component_traits<physics_component_t>
{
    static constexpr char id[] = "physics";

    //! a pending removal counts as gone
    static bool has(const Object3D &object)
    {
        const auto *cmp = object.get_component_ptr<physics_component_t>();
        return cmp && cmp->mode != physics_component_t::REMOVE;
    }

    //! the PhysicsScene creates a body for mode UPDATE
    static void add(Object3D &object)
    { object.add_component<physics_component_t>().mode = physics_component_t::UPDATE; }
};

template<>
struct component_traits<constraint_component_t>
{
    static constexpr char id[] = "constraint";

    //! added from the physics-component's UI
    static constexpr bool addable = false;
};

template<>
struct component_traits<camera_component_t>
{
    static constexpr char id[] = "camera";

    //! not offered by the inspector so far
    static constexpr bool addable = false;
};

template<>
struct component_traits<lightsource_component_t>
{
    static constexpr char id[] = "lightsource";

    //! marks the light dirty, so renderers pick it up
    static void add(Object3D &object)
    {
        object.add_component<lightsource_component_t>();
        auto *flag_cmp = object.get_component_ptr<flag_component_t>();
        (flag_cmp ? *flag_cmp : object.add_component<flag_component_t>()).flags |= flag_component_t::DIRTY_LIGHT;
    }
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

//! true if the object has a T. component_traits<T>::has overrides it.
template<typename T>
bool component_exists(const Object3D &object)
{
    if constexpr(requires(const Object3D &o) { component_traits<T>::has(o); })
    {
        return component_traits<T>::has(object);
    }
    else
    {
        return object.has_component<T>();
    }
}

//! adds a default T. component_traits<T>::add overrides it.
template<typename T>
void component_add(Object3D &object)
{
    if constexpr(requires(Object3D &o) { component_traits<T>::add(o); }) { component_traits<T>::add(object); }
    else
    {
        object.add_component<T>();
    }
}

//! true if a UI may offer to add a T. component_traits<T>::addable overrides it.
template<typename T>
constexpr bool component_addable = [] {
    if constexpr(requires { component_traits<T>::addable; }) { return component_traits<T>::addable; }
    else
    {
        return true;
    }
}();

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
