#pragma once

#include <optional>
#include <unordered_set>
#include <vector>
#include <vierkant/Mesh.hpp>
#include <vierkant/Object3D.hpp>
#include <vierkant/object_component.hpp>

namespace vierkant
{

struct mesh_component_t
{
    VIERKANT_ENABLE_AS_COMPONENT();

    //! handle to a mesh, containing buffers and a list of entries
    vierkant::MeshConstPtr mesh;

    //! optional set of used entry-indices.
    std::optional<std::unordered_set<uint32_t>> entry_indices = {};

    //! optional array of material-ids, overriding mesh->material_ids
    std::optional<std::vector<MaterialId>> material_ids = {};

    //! flag indicating that the mesh is used as mesh-library and entry-transforms should be skipped
    bool library = false;

    //! decals project onto this mesh
    bool receive_decals = true;
};

/**
 * @brief   bone_component_t marks an object as part of a mesh's mirrored bone-hierarchy.
 *
 * those objects are derived from a mesh's bone-hierarchy, not authored scene-content: they are
 * driven by the animation each frame and are not serialized. objects attached to them are ordinary
 * scene-content and do persist, anchored by the bone's id.
 */
struct bone_component_t
{
    VIERKANT_ENABLE_AS_COMPONENT();

    //! index of the mirrored bone. absent for the hierarchy's root, which carries the skin-transform.
    std::optional<uint32_t> index = {};

    //! id of the mirrored bone, used to anchor attachments. nil for the hierarchy's root.
    vierkant::nodes::NodeId node_id = vierkant::nodes::NodeId::nil();
};

/**
 * @brief   bone_mirror_root returns a mesh-object's mirrored bone-hierarchy, if one was created.
 *
 * @param   mesh_object an object, expected to carry a mesh-component
 * @return  the mirror's root-object or nullptr, if no mirror exists
 */
Object3D *bone_mirror_root(const vierkant::Object3D &mesh_object);

/**
 * @brief   bone_object_by_id searches a mesh-object's bone-mirror for a bone.
 *
 * @param   mesh_object an object, expected to carry a mesh-component
 * @param   node_id     id of the searched bone
 * @return  the bone's object or nullptr, if there is no mirror or no such bone
 */
Object3D *bone_object_by_id(const vierkant::Object3D &mesh_object, vierkant::nodes::NodeId node_id);

//! struct grouping host/gpu versions of a mesh
struct mesh_asset_t
{
    //! handle for a gpu-mesh, containing buffers and a list of entries
    vierkant::MeshPtr mesh;

    //! optional, persist-able bundle-version
    std::optional<vierkant::mesh_buffer_bundle_t> bundle = {};
};
using mesh_map_t = std::unordered_map<vierkant::MeshId, mesh_asset_t>;

/**
 * @brief   mesh_aabb can be used to generate a combined AABB for all activated mesh-entries,
 *          optionally applying animation-transforms.
 *
 * @param   cmp         a provided vierkant::mesh_component_t
 * @param   anim_state  optional animation-state
 * @return  a combined AABB
 */
AABB mesh_aabb(const vierkant::mesh_component_t &cmp, const std::optional<vierkant::animation_component_t> &anim_state);

/**
 * @brief   mesh_sub_aabbs can be used to generate a sequence of sub-AABBs for all activated mesh-entries,
 *          optionally applying animation-transforms.
 *
 * @param   cmp         a provided vierkant::mesh_component_t
 * @param   anim_state  optional animation-state
 * @return  a sequence containing sub-AABBs for active mesh-entries
 */
std::vector<vierkant::AABB> mesh_sub_aabbs(const vierkant::mesh_component_t &cmp,
                                           const std::optional<vierkant::animation_component_t> &anim_state);

}// namespace vierkant
