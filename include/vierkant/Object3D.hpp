//
// Created by crocdialer on 30/4/19.
//

#pragma once

#include <crocore/NamedUUID.hpp>
#include <crocore/crocore.hpp>
#include <crocore/fixed_size_free_list.h>
#include <entt/entity/registry.hpp>
#include <optional>
#include <vierkant/intersection.hpp>
#include <vierkant/object_component.hpp>
#include <vierkant/transform.hpp>

namespace vierkant
{

DEFINE_CLASS_PTR(Object3D)

//! ObjectStore is responsible to create objects and connect to the entity-component-system
class ObjectStore
{
public:
    virtual ~ObjectStore() = default;

    [[nodiscard]] virtual const std::shared_ptr<entt::registry> &registry() const = 0;

    /**
     * @return  a newly created Object3D via shared_ptr
     */
    virtual Object3DPtr create_object() = 0;

    /**
     * @brief   clone will perform a recursive deep-copy, including all components.
     *
     * @return  a newly created Object3DPtr, containing a deep-copy of entire sub-tree
     */
    virtual Object3DPtr clone(const vierkant::Object3D *object) = 0;
};

/**
 * @brief   create_object_store creates a new ObjectStore instance.
 *
 * @param   max_num_objects maximum number of objects that can be allocated from the store.
 * @param   page_size       number of objects per allocation-page
 * @return  a new ObjectStore instance
 */
std::unique_ptr<ObjectStore> create_object_store(uint32_t max_num_objects = 1 << 16, uint32_t page_size = 1 << 10);

struct aabb_component_t
{
    VIERKANT_ENABLE_AS_COMPONENT();

    //! signature for a function to retrieve a combined AABB
    using aabb_fn_t = std::function<vierkant::AABB(const vierkant::Object3D &)>;

    //! signature for a function to retrieve all sub-AABBs
    using sub_aabb_fn_t = std::function<std::vector<vierkant::AABB>(const vierkant::Object3D &)>;

    aabb_fn_t aabb_fn;
    sub_aabb_fn_t sub_aabb_fn;
};

struct update_component_t
{
    VIERKANT_ENABLE_AS_COMPONENT();

    //! signature for a function to update an object
    using update_fn_t = std::function<void(const vierkant::Object3D &obj, double delta)>;

    update_fn_t update_fn;
};

struct timer_component_t
{
    VIERKANT_ENABLE_AS_COMPONENT();
    using duration_t = std::chrono::duration<double, std::chrono::seconds::period>;

    //! signature for a function to update an object
    using timer_fn_t = std::function<void(const vierkant::Object3D &obj)>;

    duration_t duration, total;
    timer_fn_t timer_fn;
    bool repeat = false;
};

DEFINE_NAMED_UUID(ObjectId)

//! persistent object-id, added once another object references this one
struct id_component_t
{
    VIERKANT_ENABLE_AS_COMPONENT();

    vierkant::ObjectId id;
};

//! turns its object, so that -z points at a target. runs at the end of Scene::update
struct look_at_component_t
{
    VIERKANT_ENABLE_AS_COMPONENT();

    //! object to look at, see id_component_t. nil: look at 'point'
    vierkant::ObjectId target = vierkant::ObjectId::nil();

    //! point in the target's space, or in world-space without a target
    glm::vec3 point = {};

    //! world-space up-direction
    glm::vec3 up = {0.f, 1.f, 0.f};

    //! cameras only: set the focal distance to the distance of the point
    bool auto_focus = false;
};

//! removes its object from the scene, once 'remaining' reaches zero. only counts down while enabled.
struct lifetime_component_t
{
    VIERKANT_ENABLE_AS_COMPONENT();

    //! remaining lifetime in seconds
    double remaining = 1.0;
};

constexpr inline uint32_t msb(uint32_t v)
{
    uint32_t ret = 0;
    while(v >>= 1U) { ret++; }
    return ret;
}

/**
 * @brief   transform_component_t groups an object's transformation with a cached global one.
 *
 * presence of this component means "this object has a transformation", absence means identity.
 * 'transform' is relative to the parent, except for the channels marked absolute in 'space'.
 * 'global' is a memoized composition with all ancestors, valid only while 'dirty' is false.
 * it is deliberately a transform_t and not a glm::mat4, that is the GPU wire-format.
 */
struct transform_component_t
{
    VIERKANT_ENABLE_AS_COMPONENT();

    /**
     * @brief   space_flags_t marks individual channels of 'transform' as already being world-space.
     *
     * an absolute channel ignores the parent-chain entirely, a relative one composes with it.
     * mirrors Unreal's bAbsoluteLocation/-Rotation/-Scale.
     */
    enum space_flags_t : uint8_t
    {
        RELATIVE = 0x00,
        ABSOLUTE_TRANSLATION = 0x01,
        ABSOLUTE_ROTATION = 0x02,
        ABSOLUTE_SCALE = 0x04,
        ABSOLUTE = ABSOLUTE_TRANSLATION | ABSOLUTE_ROTATION | ABSOLUTE_SCALE
    };

    //! transformation, relative to the parent except where 'space' says otherwise
    vierkant::transform_t transform = {};

    //! cached global transformation, only valid while !dirty
    mutable vierkant::transform_t global = {};

    //! marks 'global' as stale. set for this object and all descendants on any change affecting them.
    mutable bool dirty = true;

    //! bitmask of space_flags_t, marking which channels of 'transform' are world-space.
    //! kept next to 'dirty' so it fits the existing tail-padding, sizeof stays 84.
    uint8_t space = RELATIVE;
};

struct flag_component_t
{
    VIERKANT_ENABLE_AS_COMPONENT();
    enum FlagEnum : uint32_t
    {
        DIRTY_TRANSFORM = 0x01,
        DIRTY_MATERIAL = 0x02,
        DIRTY_MESH = 0x04,
        DIRTY_LIGHT = 0x08,
        MAX_ENUM
    };
    uint32_t flags = 0;
    uint64_t timestamps[msb(MAX_ENUM) + 1] = {};

    [[nodiscard]] uint64_t timestamp(FlagEnum flag) const { return timestamps[msb(flag)]; }
};

uint64_t last_inherited_flag_update(const vierkant::Object3D *object, flag_component_t::FlagEnum flag);
bool has_inherited_flag(const vierkant::Object3D *object, uint32_t flag_bits);

/**
 * @brief   layer_t groups objects for the consumers that walk the scene-graph.
 *
 * every graph-walking operation (culling, light-gathering, physics, serialization, ui) carries a
 * layer-mask and skips objects it does not match. unscoped, so masks compose with plain bit-ops.
 */
enum layer_t : uint32_t
{
    //! ordinary scene-content
    LAYER_DEFAULT = 0x01,

    //! editor-only: viewport-camera, gizmos, widgets. not rendered, simulated or serialized as content.
    LAYER_EDITOR = 0x02,

    LAYER_ALL = 0xffffffff
};

class alignas(8) Object3D : public std::enable_shared_from_this<Object3D>
{
public:
    virtual ~Object3D() noexcept;

    inline uint32_t id() const { return static_cast<uint32_t>(m_entity); };

    inline Object3D *parent() const { return m_parent; }

    void add_child(const Object3DPtr &child);

    void remove_child(const Object3DPtr &child, bool recursive = false);

    void set_parent(const Object3DPtr &parent);

    /**
     * @return  a pointer to this object's stored transformation, nullptr if it has none.
     *          relative to the parent, except for the channels marked absolute by transform_space().
     *          only valid until the next add/remove of a transform_component_t, do not store it.
     */
    const vierkant::transform_t *transform() const;

    /**
     * @brief   set this object's transformation. interpreted per transform_space().
     *          invalidates the cached global transformation of this object and all descendants.
     *
     * @param   t   a transformation
     */
    void set_transform(const vierkant::transform_t &t);

    /**
     * @brief   remove this object's transformation, it will inherit its parent's.
     *          invalidates the cached global transformation of this object and all descendants.
     */
    void remove_transform();

    /**
     * @return  a bitmask of transform_component_t::space_flags_t, marking which channels of
     *          transform() are already world-space. RELATIVE if this object has no transformation.
     */
    uint8_t transform_space() const;

    /**
     * @brief   mark individual channels of this object's transformation as world-space.
     *          the stored values are re-interpreted, not converted, so the object generally moves.
     *          invalidates the cached global transformation of this object and all descendants.
     *
     * @param   space   a bitmask of transform_component_t::space_flags_t
     */
    void set_transform_space(uint8_t space);

    /**
     * @return  this object's transformation, expressed relative to its parent regardless of
     *          transform_space(). identical to transform() for a purely relative object.
     */
    vierkant::transform_t relative_transform() const;

    vierkant::transform_t global_transform() const;

    void set_global_transform(const vierkant::transform_t &t);

    bool global_enable() const;

    /**
     * @return the axis-aligned boundingbox (AABB) in object coords.
     */
    AABB aabb() const;

    OBB obb() const;

    std::vector<AABB> sub_aabbs() const;

    virtual void accept(class Visitor &theVisitor);

    /**
     * @brief   'add_component' can be used to attach an arbitrary component to this object's entity.
     *
     * @tparam  T           type of the component
     * @param   component   optional arbitrary component. will be copied if provided, otherwise default-constructed
     * @return  a reference for the newly created component.
     */
    template<object_component T>
    inline T &add_component(const T &component = {})
    {
        // https://gcc.gnu.org/bugzilla/show_bug.cgi?id=109561 -> hitting a GCC 12 bug
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
        return m_registry->template emplace_or_replace<T>(m_entity, component);
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
    }

    /**
     * @brief   'has_component' can be used to determine if a given type exists among an object's components.
     *
     * @tparam  T   type of the component
     * @return  true, if a component of the provided type exists.
     */
    template<object_component T>
    inline bool has_component() const
    {
        return get_component_ptr<T>();
    }

    /**
     * @brief   'remove_component' removes existing components.
     *
     * @tparam  T   type of the component
     * @return  true, if a component of the provided type existed.
     */
    template<object_component T>
    inline bool remove_component()
    {
        if(m_registry->try_get<T>(m_entity))
        {
            m_registry->remove<T>(m_entity);
            return true;
        }
        return false;
    }

    /**
     * @brief   'get_component_ptr' can be used to retrieve a pointer to an object's component, if existing.
     *
     * @tparam  T   type of the component
     * @return  a pointer to a component of the provided type, if available. nullptr otherwise.
     */
    template<object_component T>
    inline T *get_component_ptr()
    {
        return m_registry->try_get<T>(m_entity);
    }

    /**
     * @brief   'get_component_ptr' can be used to retrieve a pointer to an object's component, if existing.
     *
     * @tparam  T   type of the component
     * @return  a pointer to a component of the provided type, if available. nullptr otherwise.
     */
    template<object_component T>
    inline const T *get_component_ptr() const
    {
        return m_registry->try_get<T>(m_entity);
    }

    /**
     * @brief   'get_component' can be used to retrieve a reference to an object's component, if existing.
     *          will throw if no object of the requested type could be found.
     *
     * @tparam  T   type of the component
     * @return  a reference to an associated component of the provided type.
     */
    template<object_component T>
    inline T &get_component()
    {
        auto ptr = get_component_ptr<T>();
        if(ptr) { return *ptr; }
        throw std::runtime_error("component does not exist");
    }

    /**
     * @brief   get_component can be used to retrieve a reference to an object's component, if existing.
     *          will throw if no object of the requested type could be found.
     *
     * @tparam  T   type of the component
     * @return  a reference to an associated component of the provided type.
     */
    template<object_component T>
    inline const T &get_component() const
    {
        auto ptr = get_component_ptr<T>();
        if(ptr) { return *ptr; }
        throw std::runtime_error("component does not exist");
    }

    //! user definable name
    std::string name;

    //! enabled hint, can be used by Visitors
    bool enabled = true;

    //! bitmask of layer_t, filters the consumers walking the scene-graph
    uint32_t layers = LAYER_DEFAULT;

    //! a list of child-objects
    std::vector<Object3DPtr> children;

    VIERKANT_ENABLE_AS_COMPONENT();

protected:
    explicit Object3D(entt::registry *registry, std::string name = "");

private:
    friend class ObjectStoreImpl;
    friend class crocore::fixed_size_free_list<vierkant::Object3D>;

    //! mark this object's and all descendants' cached global transformation as stale
    void invalidate_global_transform();

    //! compose a transformation with the parent-chain, honouring the absolute channels in 'space'
    vierkant::transform_t combine_with_parent(const vierkant::transform_t &t, uint8_t space) const;

    Object3D *m_parent = nullptr;

    entt::registry *m_registry = nullptr;

    entt::entity m_entity;
};

}// namespace vierkant
