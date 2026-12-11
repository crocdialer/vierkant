//
// Created by crocdialer on 6/14/20.
//

#include <algorithm>
#include <utility>

#include "vierkant/Visitor.hpp"
#include "vierkant/culling.hpp"
#include "vierkant/hash.hpp"

namespace vierkant
{

class CullVisitor : public vierkant::Visitor
{
public:
    CullVisitor(vierkant::SceneConstPtr scene, vierkant::Object3DPtr cam, bool check_intersection, bool world_space,
                uint32_t layer_mask)
        : m_layer_mask(layer_mask), m_frustum(camera::frustum(cam.get())), m_camera(std::move(cam)),
          m_scene(std::move(scene)), m_check_intersection(check_intersection)
    {
        if(!world_space) { m_base_transform = camera::view_transform(m_camera.get()); }
    };

    void visit(vierkant::Object3D &object) override
    {
        if(object.enabled && (object.layers & m_layer_mask))
        {
            // cached global, no accumulation during traversal required
            const auto model_view = m_base_transform * object.global_transform();

            if(m_check_intersection)
            {
                // check intersection of aabb in eye-coords with view-frustum
                auto aabb = object.aabb().transform(model_view);
                if(!vierkant::intersect(m_frustum, aabb)) { return; }
            }

            // keep track of meshes
            if(const auto *mesh_component = object.get_component_ptr<vierkant::mesh_component_t>())
            {
                m_cull_result.meshes.insert(mesh_component->mesh.get());

                // create drawables
                vierkant::create_mesh_drawables_params_t drawable_params = {};
                drawable_params.assets = m_scene->asset_provider().get();
                drawable_params.transform = model_view;

                if(object.has_component<animation_component_t>())
                {
                    const auto &animation_state = object.get_component<animation_component_t>();
                    drawable_params.animation_index = animation_state.index;
                    drawable_params.interpolation_mode = animation_state.interpolation_mode;
                    drawable_params.animation_time = static_cast<float>(animation_state.current_time);
                }
                auto mesh_drawables = vierkant::create_mesh_drawables(*mesh_component, drawable_params);

                for(uint32_t i = 0; i < mesh_drawables.size(); ++i)
                {
                    auto &drawable = mesh_drawables[i];
                    m_cull_result.entity_map[drawable.id] = {.id = object.id(), .entry = i};
                    drawable.matrices.projection = camera::projection_matrix(m_camera.get());

                    id_entry_t key = {object.id(), drawable.entry_index};
                    m_cull_result.index_map[key] = m_cull_result.drawables.size();

                    m_cull_result.object_id_to_drawable_indices[object.id()].push_back(m_cull_result.drawables.size());

                    // move drawable into cull_result
                    m_cull_result.drawables.push_back(std::move(drawable));
                }
            }

            for(const Object3DPtr &child: object.children) { child->accept(*this); }
        }
    }

    uint32_t m_layer_mask = LAYER_ALL;

    vierkant::Frustum m_frustum;

    vierkant::Object3DPtr m_camera;

    vierkant::SceneConstPtr m_scene;

    bool m_check_intersection;

    //! view-transform for eye-space culling, identity when culling in world-space
    vierkant::transform_t m_base_transform = {};

    cull_result_t m_cull_result;
};

cull_result_t cull(const cull_params_t &cull_params)
{
    CullVisitor cull_visitor(cull_params.scene, cull_params.camera, cull_params.check_intersection,
                             cull_params.world_space, cull_params.layer_mask);
    cull_params.scene->root()->accept(cull_visitor);
    cull_visitor.m_cull_result.scene = cull_params.scene;
    cull_visitor.m_cull_result.camera = cull_params.camera;
    cull_visitor.m_cull_result.layer_mask = cull_params.layer_mask;
    cull_visitor.m_cull_result.lights = gather_lights(cull_params.scene, cull_params.layer_mask);
    return std::move(cull_visitor.m_cull_result);
}

std::vector<vierkant::light_t> gather_lights(const vierkant::SceneConstPtr &scene, uint32_t layer_mask)
{
    std::vector<vierkant::light_t> ret;

    vierkant::LambdaVisitor visitor;
    visitor.traverse(*scene->root(), [&ret, &scene, layer_mask](const Object3D &object) -> bool {
        if(!object.enabled || !(object.layers & layer_mask)) { return false; }

        if(const auto *light_cmp = object.get_component_ptr<vierkant::lightsource_component_t>())
        {
            const auto *light_src = scene->asset_provider()->light(light_cmp->light_id);

            // rasterizers shade punctual lights only, area-lights remain path-tracer exclusive
            if(light_src && light_src->intensity > 0.f && is_punctual(light_src->type))
            {
                ret.push_back(vierkant::convert_light(*light_src, object.global_transform()));
            }
        }
        return true;
    });
    return ret;
}

std::vector<gathered_decal_t> gather_decals(const vierkant::SceneConstPtr &scene, uint32_t layer_mask)
{
    struct sort_item_t
    {
        gathered_decal_t gathered;
        int32_t sort_order;
        float volume;
    };
    std::vector<sort_item_t> items;

    vierkant::LambdaVisitor visitor;
    visitor.traverse(*scene->root(), [&items, &scene, layer_mask](const Object3D &object) -> bool {
        if(!object.enabled || !(object.layers & layer_mask)) { return false; }

        if(const auto *decal_cmp = object.get_component_ptr<vierkant::decal_component_t>())
        {
            if(const auto *material = scene->asset_provider()->material(decal_cmp->material))
            {
                const auto t = object.global_transform();
                const auto aabb = vierkant::AABB(glm::vec3(-1.f), glm::vec3(1.f)).transform(t);
                items.push_back({{vierkant::convert_decal(*decal_cmp, *material, t), decal_cmp->material, aabb},
                                 decal_cmp->sort_order,
                                 std::abs(t.scale.x * t.scale.y * t.scale.z)});
            }
        }
        return true;
    });

    std::ranges::stable_sort(items, [](const sort_item_t &lhs, const sort_item_t &rhs) {
        if(lhs.sort_order != rhs.sort_order) { return lhs.sort_order > rhs.sort_order; }
        return lhs.volume < rhs.volume;
    });

    std::vector<gathered_decal_t> ret;
    ret.reserve(items.size());
    for(const auto &item: items) { ret.push_back(item.gathered); }
    return ret;
}

vierkant::decal_t resolve_decal_textures(const gathered_decal_t &gathered, const vierkant::SceneConstPtr &scene,
                                         const std::function<uint32_t(const vierkant::texture_key_t &)> &texture_index)
{
    auto ret = gathered.decal;
    if(const auto *material = scene->asset_provider()->material(gathered.material))
    {
        auto index_of = [&](vierkant::TextureType type) -> uint32_t {
            auto it = material->texture_data.find(type);
            if(it == material->texture_data.end()) { return 0; }
            return texture_index({it->second.texture_id, it->second.sampler_id});
        };
        ret.base_color_index = index_of(vierkant::TextureType::Color);
        ret.normal_index = index_of(vierkant::TextureType::Normal);
        ret.ao_rough_metal_index = index_of(vierkant::TextureType::Ao_rough_metal);
        ret.emission_index = index_of(vierkant::TextureType::Emission);
    }
    return ret;
}

uint32_t append_overlapping_decals(const vierkant::AABB &box, const std::vector<vierkant::AABB> &decal_boxes,
                                   std::vector<uint32_t> &indices)
{
    const size_t num_before = indices.size();
    for(uint32_t d = 0; d < decal_boxes.size(); ++d)
    {
        const auto &decal_box = decal_boxes[d];
        if(glm::all(glm::lessThanEqual(decal_box.min, box.max)) && glm::all(glm::lessThanEqual(box.min, decal_box.max)))
        {
            indices.push_back(d);
        }
    }
    return static_cast<uint32_t>(indices.size() - num_before);
}

}// namespace vierkant