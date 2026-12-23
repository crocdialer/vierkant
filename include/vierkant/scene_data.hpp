#pragma once

#include <filesystem>
#include <functional>
#include <iosfwd>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <vierkant/Scene.hpp>
#include <vierkant/serializable_components.hpp>

namespace vierkant
{

// TODO: this should simply be vierkant::mesh_component, once that uses IDs
struct mesh_state_t
{
    vierkant::MeshId mesh_id = vierkant::MeshId::nil();
    std::optional<std::unordered_set<uint32_t>> entry_indices = {};
    std::optional<std::vector<vierkant::MaterialId>> material_ids = {};
    bool mesh_library = false;
    bool receive_decals = true;
};

struct scene_node_t
{
    //! a descriptive name
    std::string name;

    //! indicating if node is enabled
    bool enabled = true;

    //! optional rigid transformation. absent means identity, and stays absent through a round-trip.
    std::optional<vierkant::transform_t> transform = {};

    //! bitmask of vierkant::transform_component_t::space_flags_t, marking world-space channels
    uint8_t transform_space = 0;

    //! list of child-nodes (indices into scene_data_t::nodes)
    std::vector<uint32_t> children = {};

    //! optional sub-scene-id.
    std::optional<vierkant::SceneId> scene_id;

    //! optional mesh-state
    std::optional<mesh_state_t> mesh_state;

    //! components, keyed by component-id on disk
    vierkant::component_list_t components;

    //! optional id of a bone this node is attached to. its parent-node carries the skinned mesh.
    std::optional<vierkant::nodes::NodeId> bone_anchor = {};
};

struct scene_data_t
{
    //! descriptive name for the scene
    std::string name;

    //! map of sub-scenes (.json)
    std::unordered_map<vierkant::SceneId, std::string> scene_paths;

    //! array of file-paths, containing model-files (.gltf, .glb, .obj)
    std::unordered_map<vierkant::MeshId, std::string> model_paths;

    //! array of file-paths, containing image-files (.png, .jpg, ...)
    std::unordered_map<vierkant::TextureId, std::string> texture_paths;

    //! optional filepath for a material-bundle (.4km)
    std::string material_bundle_path;

    //! lightsource-assets, referenced by scene_node_t::light_state
    std::unordered_map<vierkant::LightId, vierkant::lightsource_t> lights;

    //! material-assets, referenced by mesh material_ids
    std::unordered_map<vierkant::MaterialId, vierkant::material_t> materials;

    //! sampler-descriptions, referenced by material_t::texture_data
    std::unordered_map<vierkant::SamplerId, vierkant::texture_sampler_t> texture_samplers;

    //! optional filepath for an equirectangular HDR environment
    std::string environment_path;

    //! factor multiplied with environment-light
    float environment_factor = 1.f;

    std::vector<scene_node_t> nodes;

    //! indices into scene_data_t::nodes
    std::vector<uint32_t> scene_roots;

    //! optional index into nodes: the camera the scene is viewed through.
    //! absent means the application's own viewport-camera, which is not part of the scene.
    std::optional<uint32_t> active_camera;
};

//! writes scene-data as JSON
void save_scene_data(std::ostream &os, const scene_data_t &data);

//! reads scene-data from JSON. logs an error and returns nothing on failure.
std::optional<scene_data_t> load_scene_data(std::istream &is);

//! reads scene-data from a JSON-file. returns nothing if the file is missing or can not be parsed.
std::optional<scene_data_t> load_scene_data(const std::filesystem::path &path);

/**
 * @brief   create_scene_data creates one node per object below 'root'. it fills name, nodes, scene_roots
 *          and active_camera. paths and assets are the caller's.
 *
 * skipped: editor-layer objects with their subtree, and bone-objects (their children are kept).
 * a sub-scene object keeps its scene_id, its subtree is not written.
 *
 * @param   root            the scene's root, not written itself
 * @param   active_camera   optional object the scene is viewed through
 * @return  the new scene-data
 */
scene_data_t create_scene_data(vierkant::Object3D &root, const vierkant::Object3D *active_camera = nullptr);

//! a sub-scene, loaded by load_sub_scenes
struct sub_scene_t
{
    vierkant::SceneId scene_id;
    std::string path;
    scene_data_t scene_data;
};

//! loads one scene-file, given its id and path
using load_scene_fn_t = std::function<std::optional<scene_data_t>(vierkant::SceneId, const std::string &)>;

/**
 * @brief   load_sub_scenes loads the sub-scenes of 'data', and theirs, breadth-first.
 *          a failed load is logged and skipped.
 */
std::vector<sub_scene_t> load_sub_scenes(const scene_data_t &data, const load_scene_fn_t &load);

//! one scene-file to build, see create_scene_objects
struct scene_source_t
{
    vierkant::SceneId scene_id;
    const scene_data_t *scene_data = nullptr;
    const std::unordered_map<vierkant::MeshId, vierkant::MeshPtr> *meshes = nullptr;
};

//! objects created for one scene-file. objects[i] belongs to scene_data_t::nodes[i].
struct scene_objects_t
{
    vierkant::Object3DPtr root;
    std::vector<vierkant::Object3DPtr> objects;
};

/**
 * @brief   create_scene_objects creates objects for a scene and its sub-scenes.
 *
 * each root gets a subscene_component_t with its scene_id. a node with a scene_id gets clones of that
 * sub-scene's objects. their object-ids come from the seed "root/<node index>" in sources[0], and
 * "<scene id>/<node index>" in a sub-scene, so references keep resolving after a reload.
 * a node with a mesh-id that is not in 'meshes' becomes a plain object.
 *
 * @param   scene   used to create the objects
 * @param   sources the top scene first, then its sub-scenes, e.g. from load_sub_scenes
 * @return  one entry per source, in order
 */
std::vector<scene_objects_t> create_scene_objects(const vierkant::Scene &scene,
                                                  const std::vector<scene_source_t> &sources);

}// namespace vierkant
