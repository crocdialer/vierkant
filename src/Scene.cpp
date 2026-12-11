#include "vierkant/Scene.hpp"
#include "vierkant/Visitor.hpp"
#include "vierkant/decal.hpp"
#include "vierkant/physics_context.hpp"

#include <glm/gtx/quaternion.hpp>

#include <cmath>
#include <deque>
#include <ranges>
#include <stack>

namespace vierkant
{

//! write animated local bone-transforms into a mesh-object's mirrored bone-hierarchy
static void update_bone_mirror(vierkant::Object3D &mirror_root, const vierkant::Mesh &mesh,
                               const vierkant::animation_component_t &animation_state)
{
    std::vector<vierkant::transform_t> local_transforms;
    vierkant::nodes::build_local_transforms_bfs(mesh.root_bone, mesh.node_animations[animation_state.index],
                                                static_cast<float>(animation_state.current_time),
                                                animation_state.interpolation_mode, local_transforms);

    std::stack<vierkant::Object3D *> object_stack;
    object_stack.push(&mirror_root);

    while(!object_stack.empty())
    {
        auto *object = object_stack.top();
        object_stack.pop();

        // stop at attached content, only the mirror itself is driven
        auto *bone_cmp = object->get_component_ptr<vierkant::bone_component_t>();
        if(!bone_cmp) { continue; }

        // the root has no index, it carries the constant skin-transform.
        // a mesh swapped after mirror-creation can leave stale indices -> freeze instead of read out of bounds.
        if(bone_cmp->index && *bone_cmp->index < local_transforms.size())
        {
            object->get_component<vierkant::transform_component_t>().transform = local_transforms[*bone_cmp->index];
        }
        for(const auto &child: object->children) { object_stack.push(child.get()); }
    }

    // the transforms above were written in place, bypassing the cache-invalidation in set_transform.
    // re-setting the root's own transform invalidates the whole sub-tree once, instead of per bone.
    mirror_root.set_transform(*mirror_root.transform());
}

struct range_item_t
{
    Object3D *object = nullptr;
    float distance = 0.f;

    inline bool operator<(const range_item_t &other) const { return distance < other.distance; }
};

vierkant::Object3DPtr Scene::create_mesh_object(const mesh_component_t &mesh_component) const
{
    auto object = create_object();

    // add a transform
    object->set_transform({});

    object->add_component(mesh_component);
    if(!mesh_component.mesh->node_animations.empty())
    {
        auto &anim_cmp = object->add_component<vierkant::animation_component_t>();
        anim_cmp.interpolation_mode = mesh_component.mesh->node_animations[0].interpolation_mode;
        anim_cmp.current_time = mesh_component.mesh->node_animations[0].start_time;
    }

    vierkant::object_component auto &aabb_component = object->add_component<vierkant::aabb_component_t>();

    aabb_component.aabb_fn = [](const vierkant::Object3D &obj) {
        AABB ret;
        if(const auto *mesh_cmp = obj.get_component_ptr<mesh_component_t>())
        {
            std::optional<vierkant::animation_component_t> anim_cmp;
            if(obj.has_component<animation_component_t>()) { anim_cmp = obj.get_component<animation_component_t>(); }
            ret = mesh_aabb(*mesh_cmp, anim_cmp);
        }
        return ret;
    };

    aabb_component.sub_aabb_fn = [](const vierkant::Object3D &obj) -> std::vector<vierkant::AABB> {
        if(const auto *mesh_cmp = obj.get_component_ptr<mesh_component_t>())
        {
            std::optional<vierkant::animation_component_t> anim_cmp;
            if(obj.has_component<animation_component_t>()) { anim_cmp = obj.get_component<animation_component_t>(); }
            return mesh_sub_aabbs(*mesh_cmp, anim_cmp);
        }
        return {};
    };
    return object;
}

vierkant::Object3DPtr Scene::create_primitive_object(vierkant::primitive_type type) const
{
    auto mesh = m_asset_provider->primitive_mesh(type);
    if(!mesh) { return nullptr; }
    return create_mesh_object({mesh});
}

vierkant::Object3DPtr Scene::create_object() const { return m_object_store->create_object(); }

void Scene::ensure_bone_mirror(vierkant::Object3D &mesh_object) const
{
    const auto *mesh_cmp = mesh_object.get_component_ptr<vierkant::mesh_component_t>();
    if(!mesh_cmp || !mesh_cmp->mesh || !mesh_cmp->mesh->root_bone) { return; }
    if(vierkant::bone_mirror_root(mesh_object)) { return; }

    const auto &mesh = mesh_cmp->mesh;

    // the mirror-root carries the bone- to model-space transform, its children mirror the bones
    auto mirror_root = create_object();
    mirror_root->name = "skeleton";
    mirror_root->set_transform(mesh->skin_transform);
    mirror_root->add_component<vierkant::bone_component_t>();

    std::deque<std::pair<vierkant::nodes::NodeConstPtr, vierkant::Object3DPtr>> node_queue = {
            {mesh->root_bone, mirror_root}};

    while(!node_queue.empty())
    {
        auto [node, parent_object] = node_queue.front();
        node_queue.pop_front();

        auto bone_object = create_object();
        bone_object->name = node->name;
        bone_object->set_transform(node->transform);
        bone_object->add_component<vierkant::bone_component_t>({.index = node->index, .node_id = node->id});
        parent_object->add_child(bone_object);

        for(const auto &child_node: node->children) { node_queue.emplace_back(child_node, bone_object); }
    }
    mesh_object.add_child(mirror_root);
}

vierkant::Object3DPtr Scene::create_camera(const vierkant::camera_component_t &params) const
{
    auto cam = create_object();
    cam->add_component<vierkant::camera_component_t>(params);
    return cam;
}

vierkant::Object3DPtr Scene::create_lightsource(const vierkant::lightsource_t &params) const
{
    m_asset_provider->add_light(params);
    auto light = create_object();
    light->add_component<vierkant::lightsource_component_t>({params.id});
    return light;
}


Scene::Scene(const std::shared_ptr<vierkant::ObjectStore> &object_store,
             const vierkant::AssetProviderPtr &asset_provider)
    : m_object_store(object_store ? object_store : create_object_store()),
      m_asset_provider(asset_provider ? asset_provider : vierkant::AssetProvider::create())
{
    m_root = m_object_store->create_object();
    m_root->name = s_scene_root_name;
}

ScenePtr Scene::create(const std::shared_ptr<vierkant::ObjectStore> &object_store,
                       const vierkant::AssetProviderPtr &asset_provider)
{ return ScenePtr(new Scene(object_store, asset_provider)); }

void Scene::add_object(const Object3DPtr &object) { m_root->add_child(object); }

void Scene::remove_object(const Object3DPtr &object) { m_root->remove_child(object, true); }

void Scene::clear()
{
    auto old_root = std::move(m_root);
    m_root = m_object_store->create_object();
    m_root->name = s_scene_root_name;

    // editor-layer objects belong to the tool, not the content, and outlive a scene-swap.
    // only top-level ones: a widget parented to scene-content dies with what it annotates.
    if(old_root)
    {
        for(const auto children = old_root->children; const auto &child: children)
        {
            if(child->layers & LAYER_EDITOR) { m_root->add_child(child); }
        }
    }
}

void Scene::prune_assets(const std::unordered_set<vierkant::MaterialId> &extra_live_materials,
                         const std::unordered_set<vierkant::LightId> &extra_live_lights,
                         const std::unordered_set<vierkant::texture_key_t> &extra_live_textures)
{
    vierkant::asset_live_set_t live;
    live.textures = extra_live_textures;
    for(const auto &key: extra_live_textures)
    {
        if(key.sampler_id) { live.samplers.insert(key.sampler_id); }
    }

    // mark a material live, along with the textures/samplers it references
    auto mark_material = [this, &live](const vierkant::MaterialId &mat_id) {
        if(!live.materials.insert(mat_id).second) { return; }

        if(const auto *mat = m_asset_provider->material(mat_id))
        {
            for(const auto &tex_data: mat->texture_data | std::views::values)
            {
                live.textures.insert({tex_data.texture_id, tex_data.sampler_id});
                if(tex_data.sampler_id) { live.samplers.insert(tex_data.sampler_id); }
            }
        }
    };

    // mark a light live, along with the projector-cookie it references
    auto mark_light = [this, &live](const vierkant::LightId &light_id) {
        if(!live.lights.insert(light_id).second) { return; }

        if(const auto *light = m_asset_provider->light(light_id); light && light->cookie)
        {
            live.textures.insert({light->cookie->texture_id, light->cookie->sampler_id});
            if(light->cookie->sampler_id) { live.samplers.insert(light->cookie->sampler_id); }
        }
    };

    // caller-provided roots (e.g. a user-authored material-library) that outlive scene-graph references
    for(const auto &mat_id: extra_live_materials) { mark_material(mat_id); }
    for(const auto &light_id: extra_live_lights) { mark_light(light_id); }

    LambdaVisitor visitor;
    visitor.traverse(*root(), [&live, &mark_material, &mark_light](auto &obj) {
        if(auto *mesh_cmp = obj.template get_component_ptr<vierkant::mesh_component_t>(); mesh_cmp && mesh_cmp->mesh)
        {
            live.meshes.insert(mesh_cmp->mesh->id);

            const auto &material_ids = mesh_cmp->material_ids ? *mesh_cmp->material_ids : mesh_cmp->mesh->material_ids;
            for(const auto &mat_id: material_ids) { mark_material(mat_id); }
        }
        if(auto *light_cmp = obj.template get_component_ptr<vierkant::lightsource_component_t>())
        {
            mark_light(light_cmp->light_id);
        }
        if(auto *decal_cmp = obj.template get_component_ptr<vierkant::decal_component_t>())
        {
            mark_material(decal_cmp->material);
        }
        return true;
    });

    // keep the {texture_id, nil} base of each sampled permutation, a hand-assigned texture resolves to it
    for(const auto &key: std::vector(live.textures.begin(), live.textures.end()))
    {
        if(key.sampler_id) { live.textures.insert({key.texture_id, vierkant::SamplerId::nil()}); }
    }

    m_asset_provider->prune(live);
}

//! sets an object's rotation in world-space. keeps translation and scale
static void set_global_rotation(Object3D &obj, const glm::quat &rotation)
{
    auto t = obj.transform() ? *obj.transform() : vierkant::transform_t{};
    const bool absolute = obj.transform_space() & transform_component_t::ABSOLUTE_ROTATION;
    t.rotation =
            absolute || !obj.parent() ? rotation : glm::inverse(obj.parent()->global_transform().rotation) * rotation;
    obj.set_transform(t);
}

void Scene::look_at(Object3D &obj) const
{
    const auto &cmp = obj.get_component<look_at_component_t>();
    glm::vec3 point = cmp.point;
    if(cmp.target)
    {
        const auto *target = object_by_id(cmp.target);
        if(!target) { return; }
        point = target->global_transform() * cmp.point;
    }

    // keep the last rotation, if there is no direction or it is parallel to 'up'
    const glm::vec3 dir = point - obj.global_transform().translation;
    const float distance = glm::length(dir);
    constexpr float eps = 1.e-6f;
    if(distance < eps || glm::length(glm::cross(dir / distance, cmp.up)) < eps) { return; }

    // -z points at the target
    set_global_rotation(obj, glm::quatLookAt(dir / distance, cmp.up));

    if(auto *cam_cmp = obj.get_component_ptr<camera_component_t>(); cam_cmp && cmp.auto_focus)
    {
        cam_cmp->physical.focal_distance = distance;
    }
}

void Scene::follow_path(Object3D &obj, double animation_delta) const
{
    auto &cmp = obj.get_component<follow_path_component_t>();
    if(cmp.playing)
    {
        cmp.current_time += static_cast<float>(animation_delta);
        if(cmp.loop && cmp.duration > 0.f)
        {
            cmp.current_time = std::fmod(cmp.current_time, cmp.duration);
            cmp.current_time += cmp.current_time < 0.f ? cmp.duration : 0.f;
        }
        else if(cmp.current_time >= cmp.duration || cmp.current_time < 0.f)
        {
            // stop at either end, a negative animation-speed plays backwards
            cmp.current_time = std::clamp(cmp.current_time, 0.f, cmp.duration);
            cmp.playing = false;
        }
    }

    const auto *path_obj = object_by_id(cmp.path);
    const auto *path_cmp = path_obj ? path_obj->get_component_ptr<path_component_t>() : nullptr;
    if(!path_cmp) { return; }

    const auto &baked = baked_path(*path_cmp);
    const auto sample = sample_curve(baked, follow_path_progress(cmp) * curve_length(baked));

    // the curve is in the path-object's space
    const auto path_transform = path_obj->global_transform();
    const glm::vec3 position = path_transform * sample.position;

    auto t = obj.transform() ? *obj.transform() : vierkant::transform_t{};
    const bool absolute = obj.transform_space() & transform_component_t::ABSOLUTE_TRANSLATION;
    t.translation =
            absolute || !obj.parent() ? position : vierkant::inverse(obj.parent()->global_transform()) * position;
    obj.set_transform(t);

    // keep the last rotation, if there is no direction or it is vertical
    if(cmp.orient)
    {
        constexpr glm::vec3 up = {0.f, 1.f, 0.f};
        const glm::vec3 dir = path_transform * (sample.position + sample.tangent) - position;
        const float length = glm::length(dir);
        if(length > 1.e-6f && glm::length(glm::cross(dir / length, up)) > 1.e-6f)
        {
            set_global_rotation(obj, glm::quatLookAt(dir / length, up));
        }
    }
}

void Scene::update(double time_delta)
{
    // removal and spawning change the graph, so both happen after the traversal
    std::vector<Object3DPtr> expired;
    std::vector<Object3D *> emitters;

    // follow-path and look-at run last, once the other objects have moved
    std::vector<Object3D *> followers, look_ats;

    LambdaVisitor visitor;
    visitor.traverse(*m_root,
                     [time_delta, animation_delta = time_delta * animation_speed, frame = m_current_frame, &expired,
                      &emitters, &followers, &look_ats](Object3D &obj) -> bool {
                         if(obj.enabled)
                         {
                             if(auto *lifetime_cmp = obj.get_component_ptr<lifetime_component_t>())
                             {
                                 lifetime_cmp->remaining -= animation_delta;
                                 if(lifetime_cmp->remaining <= 0.0)
                                 {
                                     expired.push_back(obj.shared_from_this());
                                     return false;
                                 }
                             }
                             if(obj.has_component<emitter_component_t>()) { emitters.push_back(&obj); }
                             if(obj.has_component<follow_path_component_t>()) { followers.push_back(&obj); }
                             if(obj.has_component<look_at_component_t>()) { look_ats.push_back(&obj); }

                             auto animation_cmp = obj.get_component_ptr<animation_component_t>();
                             auto mesh_cmp = obj.get_component_ptr<mesh_component_t>();

                             if(auto *flag_cmp = obj.get_component_ptr<flag_component_t>())
                             {
                                 for(uint32_t i = 0; i <= msb(flag_component_t::MAX_ENUM); ++i)
                                 {
                                     if(flag_cmp->flags & (1U << i)) { flag_cmp->timestamps[i] = frame; }
                                 }

                                 // clear previous dirt flags
                                 flag_cmp->flags = 0;
                             }
                             if(animation_cmp && mesh_cmp)
                             {
                                 vierkant::update_animation(mesh_cmp->mesh->node_animations[animation_cmp->index],
                                                            animation_delta, *animation_cmp);

                                 if(auto *mirror_root = vierkant::bone_mirror_root(obj))
                                 {
                                     update_bone_mirror(*mirror_root, *mesh_cmp->mesh, *animation_cmp);
                                 }
                             }
                             if(auto *update_cmp = obj.get_component_ptr<update_component_t>())
                             {
                                 if(update_cmp->update_fn) { update_cmp->update_fn(obj, time_delta); }
                             }
                             if(auto *timer_cmp = obj.get_component_ptr<timer_component_t>())
                             {
                                 timer_cmp->duration -= timer_component_t::duration_t(time_delta);
                                 if(timer_cmp->duration <= timer_component_t::duration_t(0) && timer_cmp->timer_fn)
                                 {
                                     timer_cmp->timer_fn(obj);

                                     if(timer_cmp->repeat) { timer_cmp->duration += timer_cmp->total; }
                                     else
                                     {
                                         timer_cmp->timer_fn = {};
                                     }
                                 }
                             }
                             return true;
                         }
                         return false;
                     });

    for(const auto &obj: expired) { remove_object(obj); }
    for(auto *emitter: emitters) { spawn(*emitter, time_delta * animation_speed); }
    for(auto *obj: followers) { follow_path(*obj, time_delta * animation_speed); }
    for(auto *obj: look_ats) { look_at(*obj); }

    // increase framenumbrs after update
    m_current_frame++;
}

//! uniform in [range.x, range.y], range.x for an empty range
static float random_in_range(const glm::vec2 &range, std::mt19937 &rng)
{ return range.x <= range.y ? std::uniform_real_distribution<float>(range.x, range.y)(rng) : range.x; }

//! unit-vector, uniform on the cap of a cone around a normalized 'axis'
static glm::vec3 random_cone_direction(const glm::vec3 &axis, float half_angle, std::mt19937 &rng)
{
    // uniform z, not uniform angle, else directions bunch up at the axis
    const float z = std::uniform_real_distribution<float>(std::cos(half_angle), 1.f)(rng);
    const float phi = std::uniform_real_distribution<float>(0.f, glm::two_pi<float>())(rng);
    const float r = std::sqrt(std::max(1.f - z * z, 0.f));
    return glm::rotation(glm::vec3(0.f, 0.f, 1.f), axis) * glm::vec3(r * std::cos(phi), r * std::sin(phi), z);
}

void Scene::spawn(Object3D &emitter, double animation_delta)
{
    auto &cmp = emitter.get_component<emitter_component_t>();
    cmp.accumulator += std::max(animation_delta * cmp.rate, 0.0);
    const double num_continuous = std::floor(cmp.accumulator);
    cmp.accumulator -= num_continuous;
    const uint32_t num_spawns = cmp.pending + static_cast<uint32_t>(num_continuous);
    cmp.pending = 0;

    std::vector<Object3DPtr> templates;
    for(const auto &child: emitter.children)
    {
        if(!child->enabled) { templates.push_back(child); }
    }
    auto *parent = emitter.parent();
    if(!num_spawns || templates.empty() || !parent) { return; }

    if(!cmp.rng) { cmp.rng = std::mt19937(cmp.seed); }
    std::uniform_int_distribution<size_t> template_dist(0, templates.size() - 1);
    std::uniform_real_distribution<float> offset_dist(-1.f, 1.f);
    const auto emitter_transform = emitter.global_transform();
    const bool has_direction = glm::length2(cmp.direction) > 0.f;
    const glm::vec3 direction = has_direction ? glm::normalize(cmp.direction) : glm::vec3(0.f);

    for(uint32_t i = 0; i < num_spawns; ++i)
    {
        const auto &tmpl = templates[template_dist(*cmp.rng)];
        // sequenced draws, argument evaluation-order is unspecified
        glm::vec3 offset;
        for(uint32_t c = 0; c < 3; ++c) { offset[c] = cmp.extents[c] * offset_dist(*cmp.rng); }
        const vierkant::transform_t template_transform =
                tmpl->transform() ? *tmpl->transform() : vierkant::transform_t{};

        auto clone = vierkant::clone_objects(*m_object_store, {tmpl}).front();
        clone->enabled = true;
        if(cmp.lifetime)
        {
            clone->add_component<lifetime_component_t>({.remaining = random_in_range(*cmp.lifetime, *cmp.rng)});
        }

        // start velocity, added to every body in the clone's subtree
        glm::vec3 linear_velocity(0.f), angular_velocity(0.f);
        if(cmp.speed && has_direction)
        {
            const glm::vec3 dir = random_cone_direction(direction, cmp.cone_angle, *cmp.rng);
            linear_velocity = emitter_transform.rotation * dir * random_in_range(*cmp.speed, *cmp.rng);
        }
        if(cmp.angular_speed)
        {
            const glm::vec3 axis = random_cone_direction({0.f, 0.f, 1.f}, glm::pi<float>(), *cmp.rng);
            angular_velocity = axis * random_in_range(*cmp.angular_speed, *cmp.rng);
        }
        if(linear_velocity != glm::vec3(0.f) || angular_velocity != glm::vec3(0.f))
        {
            vierkant::LambdaVisitor visitor;
            visitor.traverse(*clone, [&](auto &obj) -> bool {
                if(auto *phys_cmp = obj.template get_component_ptr<vierkant::physics_component_t>())
                {
                    phys_cmp->linear_velocity += linear_velocity;
                    phys_cmp->angular_velocity += angular_velocity;
                }
                return true;
            });
        }
        parent->add_child(clone);
        clone->set_global_transform(emitter_transform * vierkant::transform_t{.translation = offset} *
                                    template_transform);
    }
}

Object3D *Scene::object_by_id(uint32_t object_id) const
{
    auto object_ptr = registry()->try_get<vierkant::Object3D *>(entt::entity(object_id));
    return object_ptr ? *object_ptr : nullptr;
}

Object3D *Scene::object_by_id(const vierkant::ObjectId &object_id) const
{
    for(const auto &[entity, id_cmp, object]: registry()->view<id_component_t, Object3D *>().each())
    {
        if(id_cmp.id == object_id) { return object; }
    }
    return nullptr;
}

std::vector<Object3D *> Scene::objects_by_name(const std::string_view &name) const
{
    std::vector<Object3D *> ret;
    auto view = registry()->view<Object3D *>();
    for(const auto &[entity, object]: view.each())
    {
        if(object->name == name) { ret.push_back(object); }
    }
    return ret;
}

Object3D *Scene::any_object_by_name(const std::string_view &name) const
{
    auto view = registry()->view<Object3D *>();
    for(const auto &[entity, object]: view.each())
    {
        if(object->name.find(name) != std::string::npos) { return object; }
    }
    return nullptr;
}

Object3DPtr Scene::pick(const Ray &ray) const
{
    Object3DPtr ret;
    auto objects_view = registry()->view<vierkant::Object3D *>();
    std::list<range_item_t> clicked_items;

    for(const auto &[entity, object]: objects_view.each())
    {
        if(object == m_root.get()) { continue; }

        auto obb = object->obb().transform(vierkant::mat4_cast(object->global_transform()));
        if(auto ray_hit = vierkant::intersect(obb, ray)) { clicked_items.push_back({object, ray_hit.distance}); }
    }
    if(!clicked_items.empty())
    {
        clicked_items.sort();
        ret = clicked_items.front().object->shared_from_this();
        spdlog::trace("ray hit id {} ({} total)", ret->id(), clicked_items.size());
    }
    return ret;
}

void Scene::set_environment(const vierkant::ImagePtr &img)
{
    if(!img) { return; }
    m_skybox = img;
}

}// namespace vierkant

size_t std::hash<vierkant::id_entry_t>::operator()(vierkant::id_entry_t const &key) const noexcept
{
    size_t h = 0;
    vierkant::hash_combine(h, key.id);
    vierkant::hash_combine(h, key.entry);
    return h;
}
