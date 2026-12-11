//
// Created by crocdialer on 6/14/20.
//

#pragma once

#include <functional>
#include <unordered_set>

#include "vierkant/Camera.hpp"
#include "vierkant/Rasterizer.hpp"
#include "vierkant/Scene.hpp"
#include "vierkant/decal.hpp"
#include "vierkant/punctual_light.hpp"

namespace vierkant
{

using matrix_cache_t = std::unordered_map<id_entry_t, vierkant::matrix_struct_t>;
using index_cache_t = std::unordered_map<id_entry_t, uint32_t>;

//! a struct grouping drawables and other assets returned from a culling operation.
struct cull_result_t
{
    //! list of drawables
    std::vector<vierkant::drawable_t> drawables;

    std::unordered_set<const vierkant::Mesh*> meshes;

    //! list of light-sources
    std::vector<vierkant::light_t> lights;

    //! lookup: drawable-id -> entity/entry
    std::unordered_map<vierkant::DrawableId, id_entry_t> entity_map;

    //! lookup: object-id -> drawable-indices
    std::unordered_map<uint32_t, std::vector<uint32_t>> object_id_to_drawable_indices;

    //! lookup: (id/entry) -> drawable-index
    index_cache_t index_map;

    //! the camera-object used to perform culling
    Object3DPtr camera;

    vierkant::SceneConstPtr scene;

    //! the layer-mask this result was culled with, for follow-up traversals of the same scene
    uint32_t layer_mask = LAYER_ALL;
};

struct cull_params_t
{
    vierkant::SceneConstPtr scene;
    Object3DPtr camera;
    bool check_intersection = true;
    bool world_space = false;

    //! bitmask of vierkant::layer_t, only matching objects are culled/drawn
    uint32_t layer_mask = LAYER_ALL;
};

/**
 * @brief   Applies view-frustum culling for provided scene and camera.
 *
 * @param   scene       a provided scene.
 * @param   cull_params a struct grouping all parameters*
 *
 * @return  a cull_result_t struct.
 */
cull_result_t cull(const cull_params_t &cull_params);

/**
 * @brief   Collects the punctual lightsources in a scene, in world-space.
 *
 * Split out of the culling-operation so renderers can refresh their lights without a full re-cull.
 *
 * @param   scene       a provided scene.
 * @param   layer_mask  bitmask of vierkant::layer_t, only matching objects contribute.
 *
 * @return  an array of light_t, ready for upload.
 */
std::vector<vierkant::light_t> gather_lights(const vierkant::SceneConstPtr &scene, uint32_t layer_mask = LAYER_ALL);

//! a decal collected from a scene, with the material its textures are resolved from
struct gathered_decal_t
{
    vierkant::decal_t decal;
    vierkant::MaterialId material;

    //! world-space bounds of the decal-box
    vierkant::AABB aabb;
};

/**
 * @brief   Collects the decals in a scene, in world-space.
 *
 * Sorted top first: higher sort_order first, ties broken by the smaller box.
 * Decals without a valid material are skipped.
 *
 * @param   scene       a provided scene.
 * @param   layer_mask  bitmask of vierkant::layer_t, only matching objects contribute.
 *
 * @return  an array of gathered_decal_t, texture-indices still unresolved.
 */
std::vector<gathered_decal_t> gather_decals(const vierkant::SceneConstPtr &scene, uint32_t layer_mask = LAYER_ALL);

/**
 * @brief   Resolves the texture-indices of a gathered decal.
 *
 * @param   gathered        a decal returned by gather_decals.
 * @param   scene           the scene holding the decal's material.
 * @param   texture_index   maps a texture-key to an index into the renderer's texture-array. 0 means 'none'.
 *
 * @return  the decal, with texture-indices set.
 */
vierkant::decal_t resolve_decal_textures(const gathered_decal_t &gathered, const vierkant::SceneConstPtr &scene,
                                         const std::function<uint32_t(const vierkant::texture_key_t &)> &texture_index);

/**
 * @brief   Appends the indices of all decal-boxes overlapping a box. Conservative, shaders test the exact decal-box.
 *
 * @param   box         a world-space box, e.g. of a mesh-entry.
 * @param   decal_boxes world-space decal-boxes, ordered top first.
 * @param   indices     the indices are appended here, in the order of 'decal_boxes'.
 *
 * @return  the number of appended indices.
 */
uint32_t append_overlapping_decals(const vierkant::AABB &box, const std::vector<vierkant::AABB> &decal_boxes,
                                   std::vector<uint32_t> &indices);
}
