#include <deque>
#include <fstream>
#include <map>

#include <spdlog/spdlog.h>

#include <serialization/optional_nvp_json.hpp>
#include <serialization/scene_cereal.hpp>
#include <vierkant/Visitor.hpp>
#include <vierkant/scene_data.hpp>

namespace vierkant
{

void save_scene_data(std::ostream &os, const scene_data_t &data)
{
    cereal::JSONOutputArchive archive(os);
    archive(data);
}

std::optional<scene_data_t> load_scene_data(std::istream &is)
{
    try
    {
        scene_data_t scene_data;
        cereal::JSONInputArchive archive(is);
        archive(scene_data);
        return scene_data;
    } catch(const std::exception &e)
    {
        spdlog::error("could not parse scene-data: {}", e.what());
        return {};
    }
}

std::optional<scene_data_t> load_scene_data(const std::filesystem::path &path)
{
    std::ifstream file_stream(path);
    if(!file_stream) { return {}; }
    spdlog::debug("loading scene: {}", path.string());
    return load_scene_data(file_stream);
}

scene_data_t create_scene_data(vierkant::Object3D &root, const vierkant::Object3D *active_camera)
{
    scene_data_t data;
    data.name = root.name;

    std::map<const vierkant::Object3D *, size_t> obj_to_node_index;

    // bone-attached objects, paired with the nearest non-bone ancestor they are emitted under
    std::vector<std::pair<vierkant::Object3D *, uint32_t>> bone_attachments;

    vierkant::LambdaVisitor visitor;
    visitor.traverse(root, [&](vierkant::Object3D &obj) -> bool {
        if(&obj == &root) { return true; }

        // editor-layer objects are tool-state, not scene-content. skip them and their subtrees.
        if(obj.layers & vierkant::LAYER_EDITOR) { return false; }

        // bone-objects mirror a mesh's skeleton and are re-created on demand, so they are not
        // emitted. anything attached below them is ordinary content, so keep descending.
        if(obj.has_component<vierkant::bone_component_t>()) { return true; }

        auto node_index = static_cast<uint32_t>(data.nodes.size());
        obj_to_node_index[&obj] = node_index;

        scene_node_t &node = data.nodes.emplace_back();
        node.name = obj.name;
        node.enabled = obj.enabled;
        if(const auto *obj_transform = obj.transform()) { node.transform = *obj_transform; }
        node.transform_space = obj.transform_space();

        // attached to a bone: anchor by bone-id and emit the node under the nearest non-bone ancestor,
        // since the bones in between have no node to be a child of.
        auto *ancestor = obj.parent();
        if(const auto *bone_cmp = ancestor ? ancestor->get_component_ptr<vierkant::bone_component_t>() : nullptr)
        {
            node.bone_anchor = bone_cmp->node_id;
            while(ancestor && ancestor->has_component<vierkant::bone_component_t>()) { ancestor = ancestor->parent(); }
            if(ancestor) { bone_attachments.emplace_back(ancestor, node_index); }
        }

        if(auto *flags_cmp = obj.get_component_ptr<vierkant::subscene_component_t>())
        {
            if(flags_cmp->scene_id)
            {
                node.scene_id = flags_cmp->scene_id;

                // handled as subscene, bail out
                return false;
            }
        }

        vierkant::for_each_component_type([&]<typename T>(std::type_identity<T>) {
            if(const auto *cmp = obj.get_component_ptr<T>())
            {
                node.components.entries.emplace_back(std::in_place_type<T>, *cmp);
            }
        });
        return true;
    });

    // add top-lvl scenegraph-nodes. children skipped above (editor-layer) have no node to point at.
    for(const auto &child: root.children)
    {
        if(auto it = obj_to_node_index.find(child.get()); it != obj_to_node_index.end())
        {
            data.scene_roots.push_back(static_cast<uint32_t>(it->second));
        }
    }

    // the camera we look through, if it is one of this scene's own nodes. the editor-camera has no
    // node (it is skipped above), and neither has a camera inside a sub-scene instance - both leave
    // this absent, which loads as 'view through the editor-camera'.
    if(const auto it = obj_to_node_index.find(active_camera); it != obj_to_node_index.end())
    {
        data.active_camera = static_cast<uint32_t>(it->second);
    }

    visitor.traverse(root, [&](vierkant::Object3D &obj) -> bool {
        if(!obj_to_node_index.contains(&obj)) { return true; }

        // skip object from sub-scenes
        if(auto *flags_cmp = obj.get_component_ptr<vierkant::subscene_component_t>())
        {
            if(flags_cmp->scene_id) { return false; }
        }
        auto &node = data.nodes[obj_to_node_index[&obj]];
        for(const auto &child: obj.children)
        {
            // children that were skipped above (editor-layer, bones) have no node to point at
            if(auto it = obj_to_node_index.find(child.get()); it != obj_to_node_index.end())
            {
                node.children.push_back(it->second);
            }
        }

        if(auto *mesh_component = obj.get_component_ptr<vierkant::mesh_component_t>())
        {
            mesh_state_t mesh_state = {mesh_component->mesh->id, mesh_component->entry_indices,
                                       mesh_component->material_ids, mesh_component->library,
                                       mesh_component->receive_decals};
            node.mesh_state = mesh_state;
        }
        return true;
    });

    // link bone-attachments, the loop above only sees direct children
    for(const auto &[ancestor, node_index]: bone_attachments)
    {
        if(auto it = obj_to_node_index.find(ancestor); it != obj_to_node_index.end())
        {
            data.nodes[it->second].children.push_back(node_index);
        }
    }
    return data;
}

std::vector<sub_scene_t> load_sub_scenes(const scene_data_t &data, const load_scene_fn_t &load)
{
    std::vector<sub_scene_t> ret;
    std::deque<std::pair<vierkant::SceneId, std::string>> sub_scene_paths = {data.scene_paths.begin(),
                                                                             data.scene_paths.end()};

    // iterate subscene-paths bfs
    while(!sub_scene_paths.empty())
    {
        auto [id, p] = std::move(sub_scene_paths.front());
        sub_scene_paths.pop_front();

        if(auto sub_scene_data = load(id, p))
        {
            auto &sub_scene = ret.emplace_back(id, p, std::move(*sub_scene_data));

            for(const auto &[sub_scene_id, sub_scene_path]: sub_scene.scene_data.scene_paths)
            {
                sub_scene_paths.emplace_back(sub_scene_id, sub_scene_path);
            }
        }
        else
        {
            spdlog::error("could not load sub-scene: {}", p);
        }
    }
    return ret;
}

//! objects for all nodes of one scene-file, below a new root
static scene_objects_t create_root_object(const vierkant::Scene &scene, const scene_data_t &scene_data,
                                          const std::unordered_map<vierkant::MeshId, vierkant::MeshPtr> &meshes)
{
    scene_objects_t ret;
    auto &out_objects = ret.objects;
    auto root = scene.create_object();
    root->name = scene_data.name;

    // create objects for all nodes
    for(const auto &node: scene_data.nodes)
    {
        vierkant::Object3DPtr obj;

        if(node.mesh_state && meshes.contains(node.mesh_state->mesh_id))
        {
            const auto &mesh = meshes.at(node.mesh_state->mesh_id);
            obj = scene.create_mesh_object({mesh, node.mesh_state->entry_indices, node.mesh_state->material_ids,
                                            node.mesh_state->mesh_library, node.mesh_state->receive_decals});
        }
        else
        {
            obj = scene.create_object();
        }
        obj->name = node.name;
        obj->enabled = node.enabled;
        if(node.transform) { obj->set_transform(*node.transform); }
        if(node.transform_space) { obj->set_transform_space(node.transform_space); }
        for(const auto &cmp: node.components.entries)
        {
            std::visit([&obj](const auto &c) { obj->add_component(c); }, cmp);
        }

        out_objects.push_back(obj);
    }

    // recreate node-hierarchy
    for(uint32_t i = 0; i < scene_data.nodes.size(); ++i)
    {
        for(const auto child_index: scene_data.nodes[i].children)
        {
            out_objects[i]->add_child(out_objects[child_index]);
        }
    }

    // re-attach bone-anchored objects. the save-rule linked them to the mesh-object,
    // so their current parent is the object owning the skeleton.
    for(uint32_t i = 0; i < scene_data.nodes.size(); ++i)
    {
        const auto &node = scene_data.nodes[i];
        if(!node.bone_anchor) { continue; }

        vierkant::Object3D *bone_object = nullptr;

        if(auto *mesh_object = out_objects[i]->parent())
        {
            scene.ensure_bone_mirror(*mesh_object);
            bone_object = vierkant::bone_object_by_id(*mesh_object, *node.bone_anchor);
        }
        if(bone_object) { bone_object->add_child(out_objects[i]); }
        else
        {
            spdlog::warn("could not resolve bone-anchor for node: {}", node.name);
        }
    }

    // add scene-roots
    for(auto idx: scene_data.scene_roots)
    {
        if(idx < out_objects.size()) { root->add_child(out_objects[idx]); }
        else
        {
            spdlog::error("scene_data corrupted: index {}", idx);
        }
    }
    ret.root = root;
    return ret;
}

std::vector<scene_objects_t> create_scene_objects(const vierkant::Scene &scene,
                                                  const std::vector<scene_source_t> &sources)
{
    // root nodes for all (sub-)scenes
    std::vector<scene_objects_t> ret(sources.size());

    // map scene-ids to their root-objects
    std::unordered_map<vierkant::SceneId, vierkant::Object3DPtr> scene_root_map;

    for(uint32_t i = 0; i < sources.size(); ++i)
    {
        ret[i] = create_root_object(scene, *sources[i].scene_data, *sources[i].meshes);
        scene_root_map[sources[i].scene_id] = ret[i].root;
        auto &cmp = ret[i].root->add_component<vierkant::subscene_component_t>();
        cmp.scene_id = sources[i].scene_id;
    }

    for(uint32_t i = 0; i < sources.size(); ++i)
    {
        const auto &source = sources[i];

        // stable key for the containing scene: the top-scene's SceneId is random per load, so
        // anchor its instances to a fixed sentinel; sub-scenes use their (stable) file SceneId.
        const std::string containing_key = (i == 0) ? std::string("root") : source.scene_id.str();

        // connect sub-scenes to nodes
        for(uint32_t j = 0; j < source.scene_data->nodes.size(); ++j)
        {
            const auto &node = source.scene_data->nodes[j];

            if(node.scene_id)
            {
                // a sub-scene that failed to load leaves the slot empty, but keep the flag below
                // so the reference survives a save-roundtrip instead of being silently dropped.
                if(auto root_it = scene_root_map.find(*node.scene_id); root_it != scene_root_map.end())
                {
                    const auto &children = root_it->second->children;

                    // clone into this instance-slot. deriving new object-ids from a stable per-slot seed
                    // keeps them constant across reloads, so references into this sub-scene
                    // (incl. from the enclosing scene) keep resolving after save/load.
                    const std::string instance_seed = containing_key + "/" + std::to_string(j);
                    for(auto clones = vierkant::clone_objects(*scene.object_store(), {children.begin(), children.end()},
                                                              instance_seed);
                        const auto &child: clones)
                    {
                        ret[i].objects[j]->add_child(child);
                    }
                }
                else
                {
                    spdlog::error("node '{}': missing sub-scene {}", node.name, node.scene_id->str());
                }

                // flag object to contain a sub-scene
                auto &cmp = ret[i].objects[j]->add_component<vierkant::subscene_component_t>();
                cmp.scene_id = *node.scene_id;
            }
        }
    }
    return ret;
}

}// namespace vierkant
