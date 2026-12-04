#pragma once

#include <optional>
#include <random>

#include <entt/entity/registry.hpp>

#include <crocore/ThreadPool.hpp>

#include <vierkant/AssetProvider.hpp>
#include <vierkant/Camera.hpp>
#include <vierkant/Image.hpp>
#include <vierkant/Mesh.hpp>
#include <vierkant/Object3D.hpp>
#include <vierkant/follow_path.hpp>
#include <vierkant/mesh_component.hpp>
#include <vierkant/model/model_loading.hpp>
#include <vierkant/punctual_light.hpp>

namespace vierkant
{

DEFINE_NAMED_UUID(SceneId)
DEFINE_CLASS_PTR(Scene)

//! define an object-component, used to identify sub-scenes
struct subscene_component_t
{
    VIERKANT_ENABLE_AS_COMPONENT();
    vierkant::SceneId scene_id = vierkant::SceneId::nil();
};

/**
 * @brief   emitter_component_t spawns clones of its object's disabled children (templates).
 *
 * clones are regular objects, added to the emitter's parent. spawning happens in Scene::update,
 * driven by the animation-scaled delta.
 */
struct emitter_component_t
{
    VIERKANT_ENABLE_AS_COMPONENT();

    //! spawns per second, 0 disables continuous spawning
    double rate = 0.0;

    //! number of spawns per emit()
    uint32_t burst = 0;

    //! half-extents of the spawn-volume, emitter-local, centered on a template's position
    glm::vec3 extents = glm::vec3(0.f);

    //! seed for spawn-positions and template-selection
    uint32_t seed = 0;

    //! optional lifetime-span in seconds, added to each clone
    std::optional<glm::vec2> lifetime = {};

    //! optional start speed (min, max) in m/s, drawn per clone
    std::optional<glm::vec2> speed = {};

    //! emitter-local axis of the velocity cone
    glm::vec3 direction = {0.f, 1.f, 0.f};

    //! half-angle of the velocity cone in radians, 0 is a jet, pi is a sphere
    float cone_angle = 0.f;

    //! optional angular speed (min, max) in rad/s, around a random axis per clone
    std::optional<glm::vec2> angular_speed = {};

    //! request 'burst' spawns, handled in the next Scene::update
    void emit() { pending += burst; }

    // runtime-state
    double accumulator = 0.0;
    uint32_t pending = 0;
    std::optional<std::mt19937> rng = {};
};

class Scene
{
public:
    virtual ~Scene() = default;

    static ScenePtr create(const std::shared_ptr<vierkant::ObjectStore> &object_store = {},
                           const vierkant::AssetProviderPtr &asset_provider = {});

    virtual void add_object(const Object3DPtr &object);

    virtual void remove_object(const Object3DPtr &object);

    virtual void clear();

    virtual void update(double time_delta);

    //! scaling factor for animation-playback. 0 pauses animations, everything else keeps running
    double animation_speed = 1.0;

    //! factor multiplied with environment-light
    float environment_factor = 1.f;

    [[nodiscard]] uint64_t current_frame() const { return m_current_frame; }

    /**
     * @brief   object_by_id finds and returns an object based on its object/entity-id
     *
     * @param   object_id   a provided object-id
     * @return  an object or nullptr, if nothing was found
     */
    [[nodiscard]] Object3D *object_by_id(uint32_t object_id) const;

    //! finds an object by its persistent id, see id_component_t. nullptr if nothing was found
    [[nodiscard]] Object3D *object_by_id(const vierkant::ObjectId &object_id) const;

    [[nodiscard]] std::vector<Object3D *> objects_by_name(const std::string_view &name) const;

    [[nodiscard]] Object3D *any_object_by_name(const std::string_view &name) const;

    [[nodiscard]] Object3DPtr pick(const Ray &ray) const;

    [[nodiscard]] inline const Object3DPtr &root() const { return m_root; };

    [[nodiscard]] const vierkant::ImagePtr &environment() const { return m_skybox; }

    void set_environment(const vierkant::ImagePtr &img);

    [[nodiscard]] inline const std::shared_ptr<entt::registry> &registry() const { return m_object_store->registry(); }

    [[nodiscard]] const std::shared_ptr<vierkant::ObjectStore> &object_store() const { return m_object_store; }

    /**
    * @brief   'create_mesh_object' is a factory to create an Object3D containing a mesh.
    *
    * in addition the created object offers support for animations and dynamically updated aabbs for submeshes.
    *
    * @param    mesh_component  a provided mesh-component
    * @return   a newly created Object3D with attached components.
    */
    [[nodiscard]] vierkant::Object3DPtr create_mesh_object(const vierkant::mesh_component_t &mesh_component) const;

    /**
     * @brief   'create_primitive_object' is a factory to create an Object3D containing a built-in
     *          primitive-mesh, provided by the asset-provider.
     *
     * @param   type    a provided primitive-type
     * @return  a newly created Object3D or nullptr, if the asset-provider has no mesh-factory
     */
    [[nodiscard]] vierkant::Object3DPtr create_primitive_object(vierkant::primitive_type type) const;

    [[nodiscard]] vierkant::Object3DPtr create_object() const;

    /**
     * @brief   'ensure_bone_mirror' mirrors a skinned mesh's bone-hierarchy as child-objects,
     *          so that objects can be attached to individual bones.
     *
     * the mirror is derived data, driven by the animation in Scene::update and not serialized.
     * it is created on demand and this call is idempotent: an existing mirror is kept as-is.
     * does nothing, if the mesh has no skeleton.
     *
     * @param   mesh_object an object, expected to carry a mesh-component
     */
    void ensure_bone_mirror(vierkant::Object3D &mesh_object) const;

    [[nodiscard]] vierkant::Object3DPtr
    create_camera(const vierkant::camera_component_t &params = {}) const;

    /**
     * @brief   'create_lightsource' registers a lightsource-asset with the asset-provider
     *          and creates an Object3D referencing it.
     *
     * @param   params  lightsource-parameters, registered as asset under params.id
     * @return  a newly created Object3D with attached lightsource-component
     */
    [[nodiscard]] vierkant::Object3DPtr create_lightsource(const vierkant::lightsource_t &params = {}) const;

    [[nodiscard]] const vierkant::AssetProviderPtr &asset_provider() const { return m_asset_provider; }

    /**
     * @brief   prune_assets walks the scene-graph, collects the live material/texture/sampler/mesh/light ids
     *          and hands them to the AssetProvider, which reaps everything else.
     *
     * @param   extra_live_materials    additional material-ids to keep alive regardless of scene-graph
     *                                  references (e.g. a user-authored material-library) - their
     *                                  textures/samplers are kept as well.
     * @param   extra_live_lights       additional light-ids to keep alive regardless of scene-graph references.
     * @param   extra_live_textures     additional texture-keys to keep alive regardless of scene-graph
     *                                  references (e.g. imported images not yet bound to a material).
     */
    void prune_assets(const std::unordered_set<vierkant::MaterialId> &extra_live_materials = {},
                      const std::unordered_set<vierkant::LightId> &extra_live_lights = {},
                      const std::unordered_set<vierkant::texture_key_t> &extra_live_textures = {});

protected:
    explicit Scene(const std::shared_ptr<vierkant::ObjectStore> &object_store,
                   const vierkant::AssetProviderPtr &asset_provider);

private:
    //! spawn clones for an emitter-object, see emitter_component_t
    void spawn(vierkant::Object3D &emitter, double animation_delta);

    //! turn an object towards its target, see look_at_component_t
    void look_at(vierkant::Object3D &obj) const;

    //! advance an object along its path, see follow_path_component_t
    void follow_path(vierkant::Object3D &obj, double animation_delta) const;

    static constexpr char s_scene_root_name[] = "scene root";

    std::shared_ptr<vierkant::ObjectStore> m_object_store;

    vierkant::AssetProviderPtr m_asset_provider;

    vierkant::ImagePtr m_skybox = nullptr;

    Object3DPtr m_root;

    uint64_t m_current_frame = 0;

    std::chrono::steady_clock::time_point m_start_time = std::chrono::steady_clock::now();
};

//! helper struct to group an entity/id with a sub-entry-index
struct id_entry_t
{
    uint32_t id;
    uint32_t entry;

    bool operator==(const id_entry_t &other) const { return id == other.id && entry == other.entry; }
};

}// namespace vierkant

namespace std
{
template<>
struct hash<vierkant::id_entry_t>
{
    size_t operator()(vierkant::id_entry_t const &key) const noexcept;
};

}// namespace std
