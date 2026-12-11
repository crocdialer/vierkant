#include <unordered_set>
#include <vierkant/RayBuilder.hpp>
#include <vierkant/Visitor.hpp>
#include <vierkant/gpu_timestamp_util.hpp>
#include <vierkant/mesh_compute.hpp>
#include <vierkant/micromap_compute.hpp>

namespace vierkant
{

struct RayBuilder::scene_acceleration_context_t
{
    //! internal timeline
    vierkant::Semaphore semaphore;
    UpdateSemaphoreValue query_start = UpdateSemaphoreValue::INVALID;

    //! queries timings for meshcompute and bs/as building
    vierkant::QueryPoolPtr query_pool;

    //! command- pool and buffers
    vierkant::CommandPoolPtr command_pool;
    vierkant::CommandBuffer cmd_build_bottom_start, cmd_build_bottom_end, cmd_build_toplvl;

    //! scratch buffer used during build of top-level acceleration structure
    vierkant::BufferPtr scratch_buffer_top;

    //! context for computing vertex-buffers for animated meshes
    vierkant::mesh_compute_context_handle mesh_compute_context = nullptr;

    //! context for computing micro-triangle opacity/displacement maps
    vierkant::micromap_compute_context_handle micromap_context = nullptr;

    //! map meshes to optional micromaps per entry
    std::unordered_map<vierkant::MeshConstPtr, std::vector<std::optional<micromap_asset_t>>> mesh_micromap_assets;

    //! map object-id/entity to bottom-lvl structures
    RayBuilder::entity_asset_map_t entity_assets;

    //! map a vierkant::Mesh to bottom-lvl structures
    std::map<vierkant::MeshConstPtr, std::vector<RayBuilder::acceleration_asset_ptr>> mesh_assets;

    //! bottom-lvl over the analytic light-bodies. owned here, so it is never touched by another frame
    RayBuilder::light_acceleration_asset_t light_acceleration;

    //! pending builds for this frame (initial build or compaction)
    std::unordered_map<vierkant::animated_mesh_t, RayBuilder::build_result_t> build_results;

    struct
    {
        //! buffer containing all vertex-buffer addresses
        vierkant::BufferPtr vertex_buffer_addresses = nullptr;

        //! buffer containing all index-buffer addresses
        vierkant::BufferPtr index_buffer_addresses = nullptr;

        //! buffer containing entry-information
        vierkant::BufferPtr entry_buffer = nullptr;

        //! buffer containing material-information
        vierkant::BufferPtr material_buffer = nullptr;
    } scene_buffers;


    //! result top-level acceleration-structure
    vierkant::AccelerationStructurePtr top_lvl;
};

inline VkTransformMatrixKHR vk_transform_matrix(const glm::mat4 &m)
{
    VkTransformMatrixKHR ret;
    auto transpose = glm::transpose(m);
    memcpy(&ret, glm::value_ptr(transpose), sizeof(VkTransformMatrixKHR));
    return ret;
}

std::vector<const char *> RayBuilder::required_extensions()
{ return {VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME}; }

RayBuilder::RayBuilder(const vierkant::DevicePtr &device, VkQueue queue, vierkant::VmaPoolPtr pool,
                       vierkant::PipelineCachePtr pipeline_cache)
    : m_device(device), m_queue(queue), m_memory_pool(std::move(pool)), m_pipeline_cache(std::move(pipeline_cache))
{
    if(!m_pipeline_cache) { m_pipeline_cache = vierkant::PipelineCache::create(device); }

    // fallback to first device queue
    m_queue = queue ? queue : m_device->queue();

    m_command_pool = vierkant::create_command_pool(device, vierkant::Device::Queue::GRAPHICS,
                                                   VK_COMMAND_POOL_CREATE_TRANSIENT_BIT |
                                                           VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT);

    // solid white color
    uint32_t v = 0xFFFFFFFF;
    vierkant::Image::Format fmt;
    fmt.extent = {1, 1, 1};
    fmt.format = VK_FORMAT_R8G8B8A8_UNORM;
    m_placeholder_solid_white = vierkant::Image::create(m_device, &v, fmt);

    m_placeholder_buffer = vierkant::Buffer::create(
            m_device, nullptr, 1, VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            VMA_MEMORY_USAGE_GPU_ONLY);
}

RayBuilder::build_result_t RayBuilder::create_mesh_structures(const SceneConstPtr &scene,
                                                              const create_mesh_structures_params_t &params) const
{
    if(!params.mesh)
    {
        assert(false);
        return {};
    }
    // raytracing flags
    VkBuildAccelerationStructureFlagsKHR flags = 0;
    if(params.compaction) { flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR; }

    // vertex-skinned meshes need to update their AABBs
    if(params.mesh->root_bone || params.mesh->morph_buffer)
    {
        flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR |
                 VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    }
    else
    {
        flags |= VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    }

    // optionally override mesh-vertexbuffer
    auto vertex_attrib_it = params.mesh->vertex_attribs.find(vierkant::Mesh::AttribLocation::ATTRIB_POSITION);
    if(vertex_attrib_it == params.mesh->vertex_attribs.end())
    {
        spdlog::warn("RayBuilder::create_mesh_structures: no position-attribute found");
        return {};
    }
    const auto &vertex_attrib = vertex_attrib_it->second;

    const auto &vertex_buffer = params.vertex_buffer ? params.vertex_buffer : vertex_attrib.buffer;
    size_t vertex_buffer_offset = params.vertex_buffer ? params.vertex_buffer_offset : 0;

    VkDeviceAddress vertex_base_address = vertex_buffer->device_address() + vertex_buffer_offset + vertex_attrib.offset;
    VkDeviceAddress index_base_address = params.mesh->index_buffer->device_address();

    size_t num_entries = params.mesh->entries.size();
    std::vector<VkAccelerationStructureGeometryKHR> geometries(num_entries);
    std::vector<VkAccelerationStructureBuildRangeInfoKHR> offsets(num_entries);
    std::vector<VkAccelerationStructureBuildGeometryInfoKHR> build_infos(num_entries);

    // timelinesemaphore to track builds
    build_result_t ret = {};
    ret.semaphore = vierkant::Semaphore(m_device);
    ret.compact = params.compaction;

    ret.build_command = vierkant::CommandBuffer(m_device, m_command_pool.get());
    ret.build_command.begin();

    // used to query compaction sizes after building
    ret.query_pool = create_query_pool(m_device, num_entries, VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR);

    // those will be stored
    std::vector<acceleration_asset_ptr> entry_assets(num_entries);
    bool update = params.update_assets.size() == num_entries;

    for(uint32_t i = 0; i < num_entries; ++i)
    {
        update = update && params.update_assets[i] && params.update_assets[i]->structure;

        const auto &entry = params.mesh->entries[i];
        const auto &lod_0 = entry.lods.front();

        const material_t *material = nullptr;

        if(entry.material_index < params.mesh->material_ids.size())
        {
            const auto &mesh_material_id = params.mesh->material_ids[entry.material_index];
            material = scene->asset_provider()->material(mesh_material_id);
        }

        // throw on non-triangle entries
        if(entry.primitive_type != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
        {
            throw std::runtime_error("RaytracingPipeline::add_mesh: provided non-triangle entry");
        }

        VkAccelerationStructureGeometryTrianglesDataKHR triangles = {};
        triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        triangles.indexType = params.mesh->index_type;
        triangles.indexData.deviceAddress = index_base_address + lod_0.base_index * sizeof(index_t);
        triangles.vertexFormat = vertex_attrib.format;
        triangles.vertexData.deviceAddress = vertex_base_address + entry.vertex_offset * vertex_attrib.stride;
        triangles.vertexStride = vertex_attrib.stride;
        triangles.maxVertex = entry.num_vertices;
        triangles.transformData = {};

        VkAccelerationStructureTrianglesOpacityMicromapEXT triangles_micromap = {};

        // attach an existing opacity-micromap for this geometry
        if(params.micromap_assets.size() > i)
        {
            if(const auto &optional_micromap_asset = params.micromap_assets[i])
            {
                const auto &asset = *optional_micromap_asset;
                triangles_micromap.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_TRIANGLES_OPACITY_MICROMAP_EXT;
                triangles_micromap.micromap = asset.micromap.get();
                triangles_micromap.indexBuffer.deviceAddress = asset.index_buffer_address;
                triangles_micromap.indexStride = sizeof(int32_t);
                triangles_micromap.indexType = VK_INDEX_TYPE_UINT32;
                triangles_micromap.pUsageCounts = asset.micromap_usages.data();
                triangles_micromap.usageCountsCount = static_cast<uint32_t>(asset.micromap_usages.size());

                // chain extension-structure
                triangles.pNext = &triangles_micromap;
            }
        }

        auto &geometry = geometries[i];
        geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        // only fully-blocking geometry is fixed-function opaque; transmissive/null-surface materials must remain
        // non-opaque so transmittance shadow rays can pass through them (see transmittance_test())
        const bool opaque = params.allow_opaque && material && material->blend_mode == vierkant::BlendMode::Opaque &&
                            material->transmission == 0.f && !material->null_surface;
        geometry.flags = opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;
        geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        geometry.geometry.triangles = triangles;

        // offsets
        auto &offset = offsets[i];
        offset.firstVertex = 0;
        offset.primitiveOffset = 0;
        offset.primitiveCount = lod_0.num_indices / 3;

        auto &build_info = build_infos[i];
        build_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
        build_info.flags = flags;
        build_info.mode = update ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR
                                 : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        build_info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        build_info.geometryCount = 1;
        build_info.pGeometries = &geometry;

        // optionally use existing structure for update
        build_info.srcAccelerationStructure = update ? params.update_assets[i]->structure.get() : VK_NULL_HANDLE;

        // query memory requirements
        VkAccelerationStructureBuildSizesInfoKHR size_info = {};
        size_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;

        vkGetAccelerationStructureBuildSizesKHR(m_device->handle(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                                &build_infos[i], &offsets[i].primitiveCount, &size_info);

        // create new asset
        entry_assets[i] = std::make_shared<acceleration_asset_t>();
        VkAccelerationStructureCreateInfoKHR create_info = {};
        create_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
        create_info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        create_info.size = size_info.accelerationStructureSize;
        *entry_assets[i] = create_acceleration_asset(create_info);

        auto &acceleration_asset = *entry_assets[i];

        // track vertex-buffer + offset used
        acceleration_asset.vertex_buffer = vertex_buffer;
        acceleration_asset.vertex_buffer_offset = vertex_buffer_offset;

        // allocate a scratch buffer for temporary data during acceleration-structure building
        vierkant::Buffer::create_info_t scratch_buffer_info = {};
        scratch_buffer_info.device = m_device;
        scratch_buffer_info.pool = m_memory_pool;
        scratch_buffer_info.num_bytes = std::max<uint64_t>(size_info.buildScratchSize, 1 << 12U);
        scratch_buffer_info.alignment =
                m_device->properties().acceleration_structure.minAccelerationStructureScratchOffsetAlignment;
        scratch_buffer_info.usage = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        scratch_buffer_info.mem_usage = VMA_MEMORY_USAGE_GPU_ONLY;
        acceleration_asset.scratch_buffer = vierkant::Buffer::create(scratch_buffer_info);

        // assign acceleration structure and scratch_buffer
        build_info.dstAccelerationStructure = acceleration_asset.structure.get();
        build_info.scratchData.deviceAddress = acceleration_asset.scratch_buffer->device_address();

        // build the AS
        const VkAccelerationStructureBuildRangeInfoKHR *offset_ptr = &offset;
        vkCmdBuildAccelerationStructuresKHR(ret.build_command.handle(), 1, &build_info, &offset_ptr);

        // Write compacted size to query number idx.
        if(params.compaction)
        {
            // barrier before reading back size
            VkMemoryBarrier barrier = {};
            barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
            barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
            vkCmdPipelineBarrier(ret.build_command.handle(), VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                                 VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &barrier, 0, nullptr, 0,
                                 nullptr);

            VkAccelerationStructureKHR accel_structure = acceleration_asset.structure.get();
            vkCmdWriteAccelerationStructuresPropertiesKHR(ret.build_command.handle(), 1, &accel_structure,
                                                          VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR,
                                                          ret.query_pool.get(), i);
        }
    }

    vierkant::semaphore_submit_info_t semaphore_build_info = {};
    semaphore_build_info.semaphore = ret.semaphore.handle();
    semaphore_build_info.signal_value = SemaphoreValueBuild::BUILD;
    ret.build_command.submit(m_queue, false, VK_NULL_HANDLE, {params.semaphore_info, semaphore_build_info});

    ret.acceleration_assets = std::move(entry_assets);
    ret.update_assets = params.update_assets;
    return ret;
}

void RayBuilder::compact(build_result_t &build_result) const
{
    if(!build_result.semaphore) { return; }
    // memory-compaction for bottom-lvl-structures
    std::vector<acceleration_asset_ptr> entry_assets_compact(build_result.acceleration_assets.size());

    build_result.semaphore.wait(SemaphoreValueBuild::BUILD);

    // Get the size result back
    std::vector<VkDeviceSize> compact_sizes(build_result.acceleration_assets.size());
    vkCheck(vkGetQueryPoolResults(m_device->handle(), build_result.query_pool.get(), 0, (uint32_t) compact_sizes.size(),
                                  compact_sizes.size() * sizeof(VkDeviceSize), compact_sizes.data(),
                                  sizeof(VkDeviceSize), VK_QUERY_RESULT_WAIT_BIT),
            "RayBuilder::add_mesh: could not query compacted acceleration-structure sizes");

    build_result.compact_command = vierkant::CommandBuffer(m_device, m_command_pool.get());
    build_result.compact_command.begin();

    // compacting
    for(uint32_t i = 0; i < entry_assets_compact.size(); i++)
    {
        spdlog::trace("reducing bottom-lvl-size ({}), from {}kB to {}kB", i,
                      (uint32_t) build_result.acceleration_assets[i]->buffer->num_bytes() / 1024,
                      compact_sizes[i] / 1024);

        // Creating a compact version of the AS
        VkAccelerationStructureCreateInfoKHR create_info = {};
        create_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
        create_info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        create_info.size = compact_sizes[i];

        entry_assets_compact[i] = std::make_shared<acceleration_asset_t>();
        auto &acceleration_asset = *entry_assets_compact[i];
        acceleration_asset = create_acceleration_asset(create_info);

        // the compacted structure describes the same geometry, keep tracking its vertex-buffer
        acceleration_asset.vertex_buffer = build_result.acceleration_assets[i]->vertex_buffer;
        acceleration_asset.vertex_buffer_offset = build_result.acceleration_assets[i]->vertex_buffer_offset;
        acceleration_asset.compacted = true;

        // copy the original BLAS to a compact version
        VkCopyAccelerationStructureInfoKHR copy_info = {};
        copy_info.sType = VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR;
        copy_info.src = build_result.acceleration_assets[i]->structure.get();
        copy_info.dst = acceleration_asset.structure.get();
        copy_info.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
        vkCmdCopyAccelerationStructureKHR(build_result.compact_command.handle(), &copy_info);
    }

    vierkant::semaphore_submit_info_t semaphore_compact_info = {};
    semaphore_compact_info.semaphore = build_result.semaphore.handle();
    semaphore_compact_info.signal_value = SemaphoreValueBuild::COMPACTED;
    build_result.compact_command.submit(m_queue, false, VK_NULL_HANDLE, {semaphore_compact_info});

    build_result.compacted_assets = std::move(entry_assets_compact);
}

RayBuilder::acceleration_asset_t
RayBuilder::create_acceleration_asset(VkAccelerationStructureCreateInfoKHR create_info) const
{
    RayBuilder::acceleration_asset_t acceleration_asset = {};
    acceleration_asset.buffer = vierkant::Buffer::create(m_device, nullptr, create_info.size,
                                                         VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                                                                 VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                                         VMA_MEMORY_USAGE_GPU_ONLY, m_memory_pool);

    create_info.buffer = acceleration_asset.buffer->handle();

    VkAccelerationStructureKHR handle = VK_NULL_HANDLE;

    // create acceleration structure
    vkCheck(vkCreateAccelerationStructureKHR(m_device->handle(), &create_info, nullptr, &handle),
            "could not create acceleration structure");

    // get device address
    VkAccelerationStructureDeviceAddressInfoKHR address_info = {};
    address_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    address_info.accelerationStructure = handle;
    acceleration_asset.device_address = vkGetAccelerationStructureDeviceAddressKHR(m_device->handle(), &address_info);

    acceleration_asset.structure = AccelerationStructurePtr(
            handle, [device = m_device, buffer = acceleration_asset.buffer, pFn = vkDestroyAccelerationStructureKHR](
                            VkAccelerationStructureKHR s) { pFn(device->handle(), s, nullptr); });
    return acceleration_asset;
}

RayBuilder::scene_acceleration_data_t RayBuilder::create_toplevel(const scene_acceleration_context_ptr &context,
                                                                  const build_scene_acceleration_params_t &params,
                                                                  const vierkant::AccelerationStructurePtr &last) const
{
    RayBuilder::scene_acceleration_data_t ret;
    ret.scene = params.scene;

    std::vector<VkAccelerationStructureInstanceKHR> instances;

    std::vector<entry_t> entries;
    std::vector<material_struct_t> materials;
    uint32_t material_features = 0;
    std::vector<vierkant::ImagePtr> textures = {m_placeholder_solid_white};
    std::unordered_map<const vierkant::Image *, uint32_t> texture_indices;

    //! vertex- and index-buffers for the entire scene
    std::vector<vierkant::BufferPtr> vertex_buffers;
    std::vector<vierkant::BufferPtr> index_buffers;
    std::vector<VkDeviceSize> vertex_buffer_offsets;
    std::vector<VkDeviceSize> index_buffer_offsets;

    std::vector<VkDeviceAddress> vertex_buffer_addresses;
    std::vector<VkDeviceAddress> index_buffer_addresses;

    // build flags
    VkBuildAccelerationStructureFlagsKHR build_flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR |
                                                       VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;

    // vertex-buffer address -> index
    std::unordered_map<VkDeviceAddress, size_t> mesh_buffer_indices;

    std::unordered_map<MaterialId, size_t> material_indices;

    vierkant::SelectVisitor<Object3D> visitor(params.layer_mask);
    params.scene->root()->accept(visitor);

    //  cache-lookup / non-blocking build of acceleration structures
    for(auto object: visitor.objects)
    {
        if(!object->has_component<vierkant::mesh_component_t>()) { continue; }

        const auto &mesh_component = object->get_component<vierkant::mesh_component_t>();
        const auto &mesh = mesh_component.mesh;
        assert(mesh);

        if(!context->entity_assets.contains(object->id()))
        {
            spdlog::warn("could not find required bottom-lvl structure, skipping ...");
            continue;
        }

        const auto &acceleration_assets = context->entity_assets.at(object->id());
        if(mesh->entries.size() != acceleration_assets.size())
        {
            spdlog::warn("bottom-lvl structure is missing data, skipping ...");
            continue;
        }

        auto vertex_attrib_it = mesh->vertex_attribs.find(vierkant::Mesh::AttribLocation::ATTRIB_POSITION);
        if(vertex_attrib_it == mesh->vertex_attribs.end())
        {
            spdlog::warn("RayBuilder::create_toplevel: no position-attribute found");
            continue;
        }
        const auto &vertex_attrib = vertex_attrib_it->second;
        const auto &vertex_buffer =
                acceleration_assets[0]->vertex_buffer ? acceleration_assets[0]->vertex_buffer : vertex_attrib.buffer;
        size_t vertex_buffer_offset = acceleration_assets[0]->vertex_buffer
                                              ? acceleration_assets[0]->vertex_buffer_offset
                                              : vertex_attrib.buffer_offset;

        VkDeviceAddress vertex_buffer_address = vertex_buffer->device_address() + vertex_buffer_offset;

        if(!mesh_buffer_indices.contains(vertex_buffer_address))
        {
            mesh_buffer_indices[vertex_buffer_address] = vertex_buffers.size();

            vertex_buffers.push_back(vertex_buffer);
            vertex_buffer_offsets.push_back(vertex_buffer_offset);
            index_buffers.push_back(mesh->index_buffer);
            index_buffer_offsets.push_back(mesh->index_buffer_offset);

            vertex_buffer_addresses.push_back(vertex_buffer_address);
            index_buffer_addresses.push_back(mesh->index_buffer->device_address() + mesh->index_buffer_offset);
        }

        // entry animation transforms
        // NOTE: vertex-skin/morph animations use baked vertex-buffers and new bottom-level assets per frame instead
        std::vector<vierkant::transform_t> node_transforms;

        if(!(mesh->root_bone || mesh->morph_buffer) && object->has_component<animation_component_t>())
        {
            vierkant::object_component auto &animation_cmp = object->get_component<animation_component_t>();

            if(animation_cmp.index < mesh->node_animations.size())
            {
                const auto &animation = mesh->node_animations[animation_cmp.index];
                vierkant::nodes::build_node_matrices_bfs(mesh->root_node, animation,
                                                         static_cast<float>(animation_cmp.current_time),
                                                         animation_cmp.interpolation_mode, node_transforms);
            }
        }
        auto obj_global_transform = object->global_transform();

        for(uint32_t i = 0; i < mesh->entries.size(); ++i)
        {
            // skip disabled entries
            if(mesh_component.entry_indices && !mesh_component.entry_indices->contains(i)) { continue; }

            const auto &mesh_entry = mesh->entries[i];
            const auto &lod = mesh_entry.lods.front();
            const auto &material_ids = mesh_component.material_ids ? *mesh_component.material_ids : mesh->material_ids;

            auto mesh_material_id = MaterialId::nil();
            const material_t *mat = nullptr;

            if(mesh_entry.material_index < material_ids.size())
            {
                mesh_material_id = material_ids[mesh_entry.material_index];
                mat = params.scene->asset_provider()->material(mesh_material_id);
            }

            const auto &asset = acceleration_assets[i];

            // apply node-animation transform, if any
            auto transform = obj_global_transform;
            if(!mesh_component.library)
            {
                transform = transform *
                            (node_transforms.empty() ? mesh_entry.transform : node_transforms[mesh_entry.node_index]);
            }

            // per bottom-lvl instance
            VkAccelerationStructureInstanceKHR instance{};
            instance.transform = vk_transform_matrix(mat4_cast(transform));

            // instance flags
            VkGeometryInstanceFlagsKHR instance_flags =
                    mat && mat->twosided ? VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR : 0;

            // store next entry-index
            size_t entry_idx = entries.size();
            ret.entry_idx_to_object_id[entry_idx] = {object->id(), i};
            ret.object_id_to_entry_indices[object->id()].push_back(entry_idx);

            // NOTE: we don't need a custom index (gl_InstanceCustomIndexEXT), just use gl_InstanceID
            // instance.instanceCustomIndex = entry_idx;

            instance.mask = 0xFF;
            instance.instanceShaderBindingTableRecordOffset = 0;
            instance.flags = instance_flags;
            instance.accelerationStructureReference = asset->device_address;
            instances.push_back(instance);

            std::optional<glm::mat4> texture_transform;

            if(!material_indices.contains(mesh_material_id))
            {
                material_indices[mesh_material_id] = materials.size();
                RayBuilder::material_struct_t material = {};

                if(mat)
                {
                    material.color = mat->base_color;
                    material.emission = {mat->emission, mat->emissive_strength};
                    material.roughness = mat->roughness;
                    material.metalness = mat->metalness;
                    material.transmission = mat->transmission;

                    material.media = to_media({.attenuation_color = mat->attenuation_color,
                                               .attenuation_distance = mat->attenuation_distance,
                                               .scatter_factor = mat->scatter_factor,
                                               .scatter_color = mat->scatter_color,
                                               .phase_asymmetry_g = mat->phase_asymmetry_g,
                                               .ior = mat->ior,
                                               .emission_color = mat->emission,
                                               .emission_intensity = mat->emissive_strength});
                    material.dispersion = mat->dispersion;
                    material.clearcoat = mat->clearcoat_factor;
                    material.clearcoat_roughness = mat->clearcoat_roughness_factor;
                    material.sheen_color = mat->sheen_color;
                    material.sheen_roughness = mat->sheen_roughness;

                    material.blend_mode = static_cast<uint32_t>(mat->blend_mode);
                    material.alpha_cutoff = mat->alpha_cutoff;
                    material.two_sided = mat->twosided;
                    material.null_surface = mat->null_surface;
                    material.diffuse_transmission = mat->diffuse_transmission;
                    material.diffuse_transmission_color = mat->diffuse_transmission_color;

                    material.iridescence_strength = mat->iridescence_factor;
                    material.iridescence_ior = mat->iridescence_ior;
                    material.iridescence_thickness_range = mat->iridescence_thickness_range;

                    for(const auto &[type_flag, tex_data]: mat->texture_data)
                    {
                        const auto &tex =
                                params.scene->asset_provider()->texture({tex_data.texture_id, tex_data.sampler_id});

                        material.texture_type_flags |= static_cast<uint32_t>(type_flag);

                        uint32_t texture_index;
                        if(auto idx_it = texture_indices.find(tex.get()); idx_it != texture_indices.end())
                        {
                            texture_index = idx_it->second;
                        }
                        else
                        {
                            texture_index = textures.size();
                            texture_indices[tex.get()] = texture_index;
                            textures.push_back(tex);
                        }

                        switch(type_flag)
                        {
                            case vierkant::TextureType::Color:
                                material.albedo_index = texture_index;
                                if(tex_data.texture_transform) { texture_transform = *tex_data.texture_transform; }
                                break;

                            case vierkant::TextureType::Normal: material.normalmap_index = texture_index; break;

                            case vierkant::TextureType::Emission: material.emission_index = texture_index; break;

                            case vierkant::TextureType::Ao_rough_metal:
                                material.ao_rough_metal_index = texture_index;
                                break;

                            case vierkant::TextureType::Transmission:
                                material.transmission_index = texture_index;
                                break;

                            // factor texture (glTF diffuseTransmissionTexture): only alpha is used.
                            case vierkant::TextureType::DiffuseTransmission:
                                material.diffuse_transmission_index = texture_index;
                                break;

                            // color texture (glTF diffuseTransmissionColorTexture): rgb tints the color.
                            case vierkant::TextureType::DiffuseTransmissionColor:
                                material.diffuse_transmission_color_index = texture_index;
                                break;
                            default: break;
                        }
                    }
                }

                // textures only scale the factor, so a zero factor stays zero
                if(material.diffuse_transmission > 0.f)
                {
                    material_features |= static_cast<uint32_t>(MaterialFeature::DiffuseTransmission);
                }
                if(glm::any(glm::greaterThan(material.sheen_color, glm::vec3(0.f))))
                {
                    material_features |= static_cast<uint32_t>(MaterialFeature::Sheen);
                }
                if(material.iridescence_strength > 0.f)
                {
                    material_features |= static_cast<uint32_t>(MaterialFeature::Iridescence);
                }
                if(material.clearcoat > 0.f) { material_features |= static_cast<uint32_t>(MaterialFeature::Clearcoat); }
                if(material.dispersion > 0.f)
                {
                    material_features |= static_cast<uint32_t>(MaterialFeature::Dispersion);
                }
                if(material.transmission > 0.f)
                {
                    material_features |= static_cast<uint32_t>(MaterialFeature::Transmission);
                }
                // null-surfaces included: they exist to carry a medium, even a currently empty one
                if(material.null_surface ||
                   glm::any(glm::greaterThan(material.media.sigma_s + material.media.sigma_a, glm::vec3(0.f))))
                {
                    material_features |= static_cast<uint32_t>(MaterialFeature::Media);
                }
                materials.push_back(material);
            }

            RayBuilder::entry_t top_level_entry = {};
            top_level_entry.transform = transform;
            top_level_entry.inv_transform = vierkant::inverse(transform);
            top_level_entry.aabb = mesh_entry.bounding_box;
            if(texture_transform) { top_level_entry.texture_matrix = *texture_transform; }
            top_level_entry.buffer_index = mesh_buffer_indices[vertex_buffer_address];
            top_level_entry.material_index = material_indices[mesh_material_id];
            top_level_entry.vertex_offset = mesh_entry.vertex_offset;
            top_level_entry.base_index = lod.base_index;

            // decals overlapping the entry's world-box. conservative, the shader tests the exact box
            if(params.decal_boxes && mesh_component.receive_decals)
            {
                const auto entry_box = mesh_entry.bounding_box.transform(transform);
                top_level_entry.decal_offset = static_cast<uint32_t>(ret.decal_indices.size());

                for(uint32_t d = 0; d < params.decal_boxes->size(); ++d)
                {
                    const auto &box = (*params.decal_boxes)[d];
                    if(glm::all(glm::lessThanEqual(box.min, entry_box.max)) &&
                       glm::all(glm::lessThanEqual(entry_box.min, box.max)))
                    {
                        ret.decal_indices.push_back(d);
                    }
                }
                top_level_entry.decal_count =
                        static_cast<uint32_t>(ret.decal_indices.size()) - top_level_entry.decal_offset;
                if(top_level_entry.decal_count) { material_features |= static_cast<uint32_t>(MaterialFeature::Decals); }
            }
            entries.push_back(top_level_entry);
        }
    }

    // avoid passing zero-length buffer-arrays
    if(entries.empty())
    {
        entries.resize(1);
        materials.resize(1);
        vertex_buffers.push_back(m_placeholder_buffer);
        index_buffers.push_back(m_placeholder_buffer);
        instances.push_back({});
        vertex_buffer_addresses.push_back(0);
        index_buffer_addresses.push_back(0);
    }

    // analytic light-bodies as one extra instance. it has no scene-entry, so it stays last and must never
    // reach an InstanceIndex() lookup. its cull-mask keeps it out of every geometry-only ray
    if(params.lights)
    {
        VkAccelerationStructureInstanceKHR light_instance = {};
        light_instance.transform.matrix[0][0] = light_instance.transform.matrix[1][1] =
                light_instance.transform.matrix[2][2] = 1.f;
        light_instance.mask = light_instance_mask;

        // record-offset 1: the procedural hit-group, behind the scene-geometry's triangle hit-group
        light_instance.instanceShaderBindingTableRecordOffset = 1;
        light_instance.accelerationStructureReference = context->light_acceleration.bottom_lvl.device_address;
        instances.push_back(light_instance);
    }

    // put instances into host-visible gpu-buffer
    vierkant::Buffer::create_info_t instance_buffer_info = {};
    instance_buffer_info.device = m_device;
    instance_buffer_info.alignment = 16;
    instance_buffer_info.usage = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                 VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    instance_buffer_info.mem_usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
    instance_buffer_info.data = instances.data();
    instance_buffer_info.num_bytes = instances.size() * sizeof(VkAccelerationStructureInstanceKHR);

    auto instance_buffer = vierkant::Buffer::create(instance_buffer_info);

    VkDeviceOrHostAddressConstKHR instance_data_device_address{};
    instance_data_device_address.deviceAddress = instance_buffer->device_address();

    VkAccelerationStructureGeometryKHR acceleration_structure_geometry = {};
    acceleration_structure_geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    acceleration_structure_geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    acceleration_structure_geometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    acceleration_structure_geometry.geometry.instances.sType =
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    acceleration_structure_geometry.geometry.instances.arrayOfPointers = VK_FALSE;
    acceleration_structure_geometry.geometry.instances.data = instance_data_device_address;

    uint32_t num_primitives = instances.size();

    // The pSrcAccelerationStructure, dstAccelerationStructure, and mode members of pBuildInfo are ignored.
    // Any VkDeviceOrHostAddressKHR members of pBuildInfo are ignored by this command,
    // except that the hostAddress member of VkAccelerationStructureGeometryTrianglesDataKHR::transformData
    // will be examined to check if it is NULL.*
    VkAccelerationStructureBuildGeometryInfoKHR acceleration_structure_build_geometry_info{};
    acceleration_structure_build_geometry_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    acceleration_structure_build_geometry_info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    acceleration_structure_build_geometry_info.flags = build_flags;
    acceleration_structure_build_geometry_info.geometryCount = 1;
    acceleration_structure_build_geometry_info.pGeometries = &acceleration_structure_geometry;

    VkAccelerationStructureBuildSizesInfoKHR acceleration_structure_build_sizes_info{};
    acceleration_structure_build_sizes_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    vkGetAccelerationStructureBuildSizesKHR(m_device->handle(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                            &acceleration_structure_build_geometry_info, &num_primitives,
                                            &acceleration_structure_build_sizes_info);

    // create the top-level structure
    VkAccelerationStructureCreateInfoKHR create_info = {};
    create_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    create_info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    create_info.size = acceleration_structure_build_sizes_info.accelerationStructureSize;

    // create/collect our stuff
    ret.top_lvl = create_acceleration_asset(create_info);
    m_device->set_object_name(reinterpret_cast<uint64_t>(ret.top_lvl.structure.get()),
                              VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR, "RayBuilder::toplevel");

    ret.material_features = material_features;

    // needed to access buffer/vertex/index/material in closest-hit shader
    if(params.use_scene_assets)
    {
        context->scene_buffers.entry_buffer->set_data(entries);
        ret.entry_buffer = context->scene_buffers.entry_buffer;

        context->scene_buffers.material_buffer->set_data(materials);
        ret.material_buffer = context->scene_buffers.material_buffer;

        context->scene_buffers.vertex_buffer_addresses->set_data(vertex_buffer_addresses);
        ret.vertex_buffer_addresses = context->scene_buffers.vertex_buffer_addresses;

        context->scene_buffers.index_buffer_addresses->set_data(index_buffer_addresses);
        ret.index_buffer_addresses = context->scene_buffers.index_buffer_addresses;

        // move texture-assets
        ret.textures = std::move(textures);
    }

    // resize scratch buffer, if necessary
    context->scratch_buffer_top->set_data(nullptr, acceleration_structure_build_sizes_info.buildScratchSize);

    VkAccelerationStructureBuildGeometryInfoKHR acceleration_build_geometry_info{};
    acceleration_build_geometry_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    acceleration_build_geometry_info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    acceleration_build_geometry_info.flags = build_flags;
    acceleration_build_geometry_info.mode =
            last ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    acceleration_build_geometry_info.srcAccelerationStructure = last.get();
    acceleration_build_geometry_info.dstAccelerationStructure = ret.top_lvl.structure.get();
    acceleration_build_geometry_info.geometryCount = 1;
    acceleration_build_geometry_info.pGeometries = &acceleration_structure_geometry;
    acceleration_build_geometry_info.scratchData.deviceAddress = context->scratch_buffer_top->device_address();

    VkAccelerationStructureBuildRangeInfoKHR acceleration_structure_build_range_info{};
    acceleration_structure_build_range_info.primitiveCount = instances.size();
    acceleration_structure_build_range_info.primitiveOffset = 0;
    acceleration_structure_build_range_info.firstVertex = 0;
    acceleration_structure_build_range_info.transformOffset = 0;

    // keep-alives
    ret.top_lvl.update_structure = last;
    ret.top_lvl.instance_buffer = instance_buffer;
    ret.top_lvl.scratch_buffer = context->scratch_buffer_top;

    context->cmd_build_toplvl.begin(0);
    vkCmdWriteTimestamp2(context->cmd_build_toplvl.handle(), VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
                         context->query_pool.get(), 2 * UpdateSemaphoreValue::UPDATE_TOP);

    // build the AS
    const VkAccelerationStructureBuildRangeInfoKHR *offset_ptr = &acceleration_structure_build_range_info;
    vkCmdBuildAccelerationStructuresKHR(context->cmd_build_toplvl.handle(), 1, &acceleration_build_geometry_info,
                                        &offset_ptr);

    // NOTE: updating toplevel still having issues but doesn't seem too important performance-wise
    // update top-level structure
    vkCmdWriteTimestamp2(context->cmd_build_toplvl.handle(), VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
                         context->query_pool.get(), 2 * UpdateSemaphoreValue::UPDATE_TOP + 1);
    context->cmd_build_toplvl.end();

    vierkant::semaphore_submit_info_t semaphore_info = {};
    semaphore_info.semaphore = context->semaphore.handle();
    semaphore_info.wait_stage = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
    semaphore_info.wait_value = RayBuilder::UpdateSemaphoreValue::UPDATE_BOTTOM;
    semaphore_info.signal_value = UpdateSemaphoreValue::UPDATE_TOP;

    // the light-bodies' bottom-lvl is built in the same pass as the mesh structures, so waiting on
    // UPDATE_BOTTOM covers it too
    context->cmd_build_toplvl.submit(m_queue, false, VK_NULL_HANDLE, {semaphore_info});

    // provide semaphore wait-info
    ret.semaphore_info.semaphore = context->semaphore.handle();
    ret.semaphore_info.wait_stage =
            VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR;
    ret.semaphore_info.wait_value = RayBuilder::UpdateSemaphoreValue::UPDATE_TOP;
    return ret;
}

RayBuilder::scene_acceleration_data_t
RayBuilder::build_scene_acceleration(const scene_acceleration_context_ptr &context,
                                     const build_scene_acceleration_params_t &params)
{
    assert(context);
    context->semaphore.wait(UpdateSemaphoreValue::UPDATE_TOP);
    context->semaphore = vierkant::Semaphore(m_device);

    // reset query-pool
    constexpr size_t query_count = 2 * UpdateSemaphoreValue::MAX_VALUE;
    vkResetQueryPool(m_device->handle(), context->query_pool.get(), 0, query_count);

    uint64_t semaphore_wait_value = UpdateSemaphoreValue::INVALID;

    // queries start with mesh-compute, if any, or bottom-lvl builds
    context->query_start = UpdateSemaphoreValue::UPDATE_BOTTOM;

    std::vector<vierkant::semaphore_submit_info_t> semaphore_infos;

    // clear left-overs
    auto previous_entity_assets = std::move(context->entity_assets);
    auto previous_mesh_assets = std::move(context->mesh_assets);
    auto previous_builds = std::move(context->build_results);

    // run compaction on structures from previous frame
    for(auto &[anim_mesh, result]: previous_builds)
    {
        if(!params.use_compaction || !result.compact) { continue; }

        if(result.compacted_assets.empty())
        {
            // run compaction
            compact(result);

            vierkant::semaphore_submit_info_t wait_info = {};
            wait_info.semaphore = result.semaphore.handle();
            wait_info.wait_stage = VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
            wait_info.wait_value = RayBuilder::SemaphoreValueBuild::COMPACTED;
            semaphore_infos.push_back(wait_info);

            context->build_results[anim_mesh] = std::move(result);
        }
        else
        {
            // compaction completed a frame ago: keep the compacted structures, drop the originals
            previous_mesh_assets[anim_mesh.mesh] = std::move(result.compacted_assets);
        }
    }

    vierkant::SelectVisitor<Object3D> visitor(params.layer_mask);
    params.scene->root()->accept(visitor);

    std::unordered_map<uint32_t, vierkant::animated_mesh_t> mesh_compute_entities;
    vierkant::mesh_compute_result_t mesh_compute_result = {};

    if(context->mesh_compute_context && params.use_mesh_compute)
    {
        vierkant::mesh_compute_params_t mesh_compute_params = {};
        mesh_compute_params.queue = m_queue;
        mesh_compute_params.semaphore_submit_info.semaphore = context->semaphore.handle();
        mesh_compute_params.semaphore_submit_info.signal_value = UpdateSemaphoreValue::MESH_COMPUTE;
        mesh_compute_params.query_pool = context->query_pool;
        mesh_compute_params.query_index_start = 2 * UpdateSemaphoreValue::MESH_COMPUTE;
        mesh_compute_params.query_index_end = 2 * UpdateSemaphoreValue::MESH_COMPUTE + 1;

        //  check for skin/morph meshes and schedule a mesh-compute operation
        for(const auto &object: visitor.objects)
        {
            if(!object->has_component<vierkant::mesh_component_t>()) { continue; }

            const auto &mesh_component = object->get_component<vierkant::mesh_component_t>();
            const auto &mesh = mesh_component.mesh;
            vierkant::animated_mesh_t key = {mesh};

            if(object->has_component<vierkant::animation_component_t>() && (mesh->root_bone || mesh->morph_buffer))
            {
                key.animation_state = object->get_component<vierkant::animation_component_t>();
                mesh_compute_entities[object->id()] = key;
                mesh_compute_params.mesh_compute_items[object->id()] = key;
            }
        }

        // updates of animated (skin/morph) assets
        if(!mesh_compute_params.mesh_compute_items.empty())
        {
            mesh_compute_result = vierkant::mesh_compute(context->mesh_compute_context, mesh_compute_params);
            semaphore_wait_value = UpdateSemaphoreValue::MESH_COMPUTE;
            context->query_start = UpdateSemaphoreValue::MESH_COMPUTE;
        }
    }

    context->cmd_build_bottom_start.begin(0);
    vkCmdWriteTimestamp2(context->cmd_build_bottom_start.handle(), VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
                         context->query_pool.get(), 2 * UpdateSemaphoreValue::UPDATE_BOTTOM);
    vierkant::semaphore_submit_info_t build_bottom_semaphore_info = {};
    build_bottom_semaphore_info.semaphore = context->semaphore.handle();
    build_bottom_semaphore_info.wait_value = semaphore_wait_value;

    if(context->micromap_context && params.omm_cache && !params.omm_cache->empty())
    {
        vierkant::micromap_compute_params_t micromap_params = {};
        micromap_params.command_buffer = context->cmd_build_bottom_start.handle();
        micromap_params.omm_cache = params.omm_cache;

        // resolve the Color-texture id per mesh-entry (mirrors material-resolution in create_mesh_structures);
        // a re-textured material yields a different id and correctly misses the cache instead of reusing stale data
        micromap_params.color_texture_lookup = [scene = params.scene](const vierkant::MeshConstPtr &mesh,
                                                                      uint32_t entry_index) -> vierkant::TextureId {
            if(!scene || !mesh || entry_index >= mesh->entries.size()) { return vierkant::TextureId::nil(); }
            const auto &entry = mesh->entries[entry_index];
            if(entry.material_index >= mesh->material_ids.size()) { return vierkant::TextureId::nil(); }
            const auto *material = scene->asset_provider()->material(mesh->material_ids[entry.material_index]);
            if(!material) { return vierkant::TextureId::nil(); }
            auto it = material->texture_data.find(vierkant::TextureType::Color);
            return it != material->texture_data.end() ? it->second.texture_id : vierkant::TextureId::nil();
        };

        for(const auto &object: visitor.objects)
        {
            if(object->has_component<vierkant::mesh_component_t>())
            {
                const auto &mesh = object->get_component<vierkant::mesh_component_t>().mesh;
                if(!context->mesh_micromap_assets.contains(mesh)) { micromap_params.meshes.insert(mesh); }
            }
        }
        auto micromap_result = vierkant::micromap_compute(context->micromap_context, micromap_params);

        // move newly created micromaps into context
        for(auto &pair: micromap_result.mesh_micromap_assets) { context->mesh_micromap_assets.insert(std::move(pair)); }
    }

    // analytic light-bodies. shares the bottom-lvl pass with the mesh structures, so it needs no
    // command-buffer, semaphore or submit of its own, and its cost lands inside update_bottom_ms
    if(params.lights)
    {
        build_light_acceleration(context->light_acceleration, *params.lights, context->cmd_build_bottom_start.handle());
    }

    context->cmd_build_bottom_start.submit(m_queue, false, VK_NULL_HANDLE, {build_bottom_semaphore_info});

    // an overridden mesh shares its bottom-lvl with every instance, so its opacity-flag stays conservative
    std::unordered_set<vierkant::MeshConstPtr> material_override_meshes;
    for(const auto &object: visitor.objects)
    {
        if(!object->has_component<vierkant::mesh_component_t>()) { continue; }
        const auto &mesh_component = object->get_component<vierkant::mesh_component_t>();
        if(mesh_component.material_ids) { material_override_meshes.insert(mesh_component.mesh); }
    }

    //  cache-lookup / non-blocking build of acceleration structures
    for(const auto &object: visitor.objects)
    {
        if(!object->has_component<vierkant::mesh_component_t>()) { continue; }
        const auto &mesh_component = object->get_component<vierkant::mesh_component_t>();
        const auto &mesh = mesh_component.mesh;
        vierkant::BufferPtr vertex_buffer = mesh->vertex_buffer;
        size_t vertex_buffer_offset = 0;

        vierkant::animated_mesh_t build_key = {mesh};
        bool use_mesh_compute = mesh_compute_entities.contains(object->id());

        // check if we need to override the default vertex-buffer
        if(use_mesh_compute)
        {
            vertex_buffer = mesh_compute_result.result_buffer;
            vertex_buffer_offset = mesh_compute_result.vertex_buffer_offsets.at(object->id());
            build_key = mesh_compute_entities.at(object->id());

            if(auto prev_it = previous_builds.find(build_key); prev_it != previous_builds.end())
            {
                context->entity_assets[object->id()] = prev_it->second.acceleration_assets;
            }
        }
        else
        {
            auto prev_it = previous_mesh_assets.find(mesh);

            if(prev_it != previous_mesh_assets.end())
            {
                auto &prev_accleration_assets = prev_it->second;

                // adopt compacted assets, if a previous context has them and we do not
                if(params.previous_context && !prev_accleration_assets.empty() &&
                   !prev_accleration_assets.front()->compacted)
                {
                    auto prev_context_it = params.previous_context->mesh_assets.find(mesh);

                    if(prev_context_it != params.previous_context->mesh_assets.end() &&
                       !prev_context_it->second.empty() && prev_context_it->second.front()->compacted)
                    {
                        prev_accleration_assets = prev_context_it->second;
                    }
                }

                // reset scratch-buffers for acceleration-assets we keep
                for(auto &acceleration_asset: prev_accleration_assets) { acceleration_asset->scratch_buffer.reset(); }
                context->mesh_assets[mesh] = prev_accleration_assets;
            }
            else if(params.previous_context)
            {
                // optionally try re-using existing assets from a previous context
                auto prev_context_it = params.previous_context->mesh_assets.find(mesh);

                if(prev_context_it != params.previous_context->mesh_assets.end())
                {
                    context->mesh_assets[mesh] = prev_context_it->second;
                }
            }
        }

        bool needs_rebuild = !context->mesh_assets.contains(mesh);
        if(use_mesh_compute)
        {
            needs_rebuild = !context->build_results.contains(build_key) && !previous_builds.contains(build_key);
        }

        if(needs_rebuild)
        {
            // create bottom-lvl
            vierkant::RayBuilder::create_mesh_structures_params_t create_mesh_structures_params = {};
            create_mesh_structures_params.mesh = mesh;
            create_mesh_structures_params.vertex_buffer = vertex_buffer;
            create_mesh_structures_params.vertex_buffer_offset = vertex_buffer_offset;

            // move over optional micromaps
            create_mesh_structures_params.micromap_assets = context->mesh_micromap_assets[mesh];
            create_mesh_structures_params.compaction = !use_mesh_compute;
            create_mesh_structures_params.allow_opaque = !material_override_meshes.contains(mesh);
            create_mesh_structures_params.update_assets = std::move(previous_entity_assets[object->id()]);
            create_mesh_structures_params.semaphore_info.semaphore = context->semaphore.handle();
            create_mesh_structures_params.semaphore_info.wait_value = semaphore_wait_value;
            create_mesh_structures_params.semaphore_info.wait_stage =
                    VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;

            auto result = create_mesh_structures(params.scene, create_mesh_structures_params);
            context->entity_assets[object->id()] = result.acceleration_assets;
            if(!use_mesh_compute) { context->mesh_assets[mesh] = result.acceleration_assets; }
            context->build_results[build_key] = std::move(result);
        }
    }

    for(auto &[mesh, result]: context->build_results)
    {
        vierkant::semaphore_submit_info_t wait_info = {};
        wait_info.semaphore = result.semaphore.handle();
        wait_info.wait_stage = VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR |
                               VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        wait_info.wait_value = RayBuilder::SemaphoreValueBuild::BUILD;
        semaphore_infos.push_back(wait_info);
    }

    // this should make sure top-lvl building can find all required bottom-lvls
    for(const auto &object: visitor.objects)
    {
        if(!object->has_component<vierkant::mesh_component_t>()) { continue; }
        const auto &mesh_component = object->get_component<vierkant::mesh_component_t>();
        const auto &mesh = mesh_component.mesh;

        if(!context->entity_assets.contains(object->id()))
        {
            vierkant::animated_mesh_t build_key = {mesh};
            if(mesh_compute_entities.contains(object->id())) { build_key = mesh_compute_entities.at(object->id()); }

            if(auto it = context->build_results.find(build_key); it != context->build_results.end())
            {
                context->entity_assets[object->id()] = it->second.compacted_assets.empty()
                                                               ? it->second.acceleration_assets
                                                               : it->second.compacted_assets;
            }
            else if(context->mesh_assets.contains(mesh))
            {
                // static mesh case
                context->entity_assets[object->id()] = context->mesh_assets[mesh];
            }
        }
    }

    vierkant::semaphore_submit_info_t signal_info = {};
    signal_info.semaphore = context->semaphore.handle();
    signal_info.signal_value = UpdateSemaphoreValue::UPDATE_BOTTOM;
    semaphore_infos.push_back(signal_info);

    context->cmd_build_bottom_end.begin(0);
    vkCmdWriteTimestamp2(context->cmd_build_bottom_end.handle(), VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
                         context->query_pool.get(), 2 * UpdateSemaphoreValue::UPDATE_BOTTOM + 1);
    context->cmd_build_bottom_end.submit(m_queue, false, VK_NULL_HANDLE, semaphore_infos);

    // top-lvl build
    return create_toplevel(context, params, context->top_lvl);
}

static VkAabbPositionsKHR light_aabb(const vierkant::light_t &l)
{
    const glm::vec3 &n = l.direction;
    glm::vec3 half_extents(0.f), pad(0.f);

    switch(static_cast<vierkant::LightType>(l.type))
    {
        case vierkant::LightType::Sphere: half_extents = glm::vec3(l.size_x); break;
        case vierkant::LightType::Disk:
            half_extents = l.size_x * glm::sqrt(glm::max(glm::vec3(0.f), 1.f - n * n));
            pad = glm::vec3(1e-3f * l.size_x);
            break;
        case vierkant::LightType::Rect:
            half_extents = l.size_x * glm::abs(l.tangent) + l.size_y * glm::abs(glm::cross(n, l.tangent));
            pad = glm::vec3(1e-3f * std::max(l.size_x, l.size_y));
            break;
        case vierkant::LightType::Tube:
            half_extents = l.size_y * glm::abs(n) + l.size_x * glm::sqrt(glm::max(glm::vec3(0.f), 1.f - n * n));
            break;
        default:
        {
            const float nan = std::numeric_limits<float>::quiet_NaN();
            return {nan, nan, nan, nan, nan, nan};
        }
    }

    // flat bodies are padded, so an axis-aligned one does not give a zero-thickness box
    const glm::vec3 lo = l.position - half_extents - pad, hi = l.position + half_extents + pad;
    const float inf = std::numeric_limits<float>::infinity();
    return {std::nextafter(lo.x, -inf), std::nextafter(lo.y, -inf), std::nextafter(lo.z, -inf),
            std::nextafter(hi.x, inf),  std::nextafter(hi.y, inf),  std::nextafter(hi.z, inf)};
}

void RayBuilder::build_light_acceleration(light_acceleration_asset_t &asset,
                                          const std::vector<vierkant::light_t> &lights, VkCommandBuffer cmd)
{
    // one box per light keeps primitive-indices equal to light-indices. no lights: one inactive box
    std::vector<VkAabbPositionsKHR> aabbs;
    aabbs.reserve(std::max<size_t>(lights.size(), 1));
    for(const auto &l: lights) { aabbs.push_back(light_aabb(l)); }
    if(aabbs.empty()) { aabbs.push_back(light_aabb({})); }

    // same boxes, same structure. inactive boxes are NaN -> compare bytes
    if(asset.bottom_lvl.structure && asset.aabbs.size() == aabbs.size() &&
       !std::memcmp(asset.aabbs.data(), aabbs.data(), aabbs.size() * sizeof(VkAabbPositionsKHR)))
    {
        return;
    }

    // only the light-count forces new allocations. a light that merely moved reuses everything below
    const bool resize = !asset.bottom_lvl.structure || asset.aabbs.size() != aabbs.size();
    asset.aabbs = std::move(aabbs);
    const auto num_aabbs = static_cast<uint32_t>(asset.aabbs.size());

    if(resize)
    {
        // host-visible build-input
        vierkant::Buffer::create_info_t input_info = {};
        input_info.device = m_device;
        input_info.alignment = 16;
        input_info.usage = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                           VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
        input_info.mem_usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
        input_info.num_bytes = asset.aabbs.size() * sizeof(VkAabbPositionsKHR);
        asset.aabb_buffer = vierkant::Buffer::create(input_info);
    }
    asset.aabb_buffer->set_data(asset.aabbs);

    VkAccelerationStructureGeometryKHR aabb_geometry = {};
    aabb_geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    aabb_geometry.geometryType = VK_GEOMETRY_TYPE_AABBS_KHR;
    aabb_geometry.geometry.aabbs.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_AABBS_DATA_KHR;
    aabb_geometry.geometry.aabbs.data.deviceAddress = asset.aabb_buffer->device_address();
    aabb_geometry.geometry.aabbs.stride = sizeof(VkAabbPositionsKHR);

    VkAccelerationStructureBuildGeometryInfoKHR bottom_info = {};
    bottom_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    bottom_info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    bottom_info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    bottom_info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    bottom_info.geometryCount = 1;
    bottom_info.pGeometries = &aabb_geometry;

    if(resize)
    {
        VkAccelerationStructureBuildSizesInfoKHR bottom_sizes = {};
        bottom_sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
        vkGetAccelerationStructureBuildSizesKHR(m_device->handle(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                                &bottom_info, &num_aabbs, &bottom_sizes);

        VkAccelerationStructureCreateInfoKHR create_info = {};
        create_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
        create_info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        create_info.size = bottom_sizes.accelerationStructureSize;
        asset.bottom_lvl = create_acceleration_asset(create_info);

        vierkant::Buffer::create_info_t scratch_info = {};
        scratch_info.device = m_device;
        scratch_info.pool = m_memory_pool;
        scratch_info.num_bytes = bottom_sizes.buildScratchSize;
        scratch_info.alignment =
                m_device->properties().acceleration_structure.minAccelerationStructureScratchOffsetAlignment;
        scratch_info.usage = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        scratch_info.mem_usage = VMA_MEMORY_USAGE_GPU_ONLY;
        asset.scratch_buffer = vierkant::Buffer::create(scratch_info);
    }

    bottom_info.dstAccelerationStructure = asset.bottom_lvl.structure.get();
    bottom_info.scratchData.deviceAddress = asset.scratch_buffer->device_address();

    VkAccelerationStructureBuildRangeInfoKHR range = {};
    range.primitiveCount = num_aabbs;
    const VkAccelerationStructureBuildRangeInfoKHR *range_ptr = &range;
    vkCmdBuildAccelerationStructuresKHR(cmd, 1, &bottom_info, &range_ptr);
}

RayBuilder::scene_acceleration_context_ptr RayBuilder::create_scene_acceleration_context()
{
    auto ret = scene_acceleration_context_ptr(new scene_acceleration_context_t,
                                              std::default_delete<scene_acceleration_context_t>());
    ret->command_pool = m_command_pool;
    ret->cmd_build_bottom_start = vierkant::CommandBuffer(m_device, m_command_pool.get());
    ret->cmd_build_bottom_end = vierkant::CommandBuffer(m_device, m_command_pool.get());
    ret->cmd_build_toplvl = vierkant::CommandBuffer(m_device, m_command_pool.get());
    ret->mesh_compute_context = vierkant::create_mesh_compute_context(m_device, nullptr, m_pipeline_cache);
    ret->micromap_context = vierkant::create_micromap_compute_context(m_device, m_memory_pool);
    ret->query_pool =
            vierkant::create_query_pool(m_device, 2 * UpdateSemaphoreValue::MAX_VALUE, VK_QUERY_TYPE_TIMESTAMP);

    // Create a small scratch buffer used during build of the top level acceleration structure
    vierkant::Buffer::create_info_t scratch_buffer_info = {};
    scratch_buffer_info.device = m_device;
    scratch_buffer_info.pool = m_memory_pool;
    scratch_buffer_info.num_bytes = 1U << 12U;
    scratch_buffer_info.alignment =
            m_device->properties().acceleration_structure.minAccelerationStructureScratchOffsetAlignment;
    scratch_buffer_info.usage = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    scratch_buffer_info.mem_usage = VMA_MEMORY_USAGE_GPU_ONLY;
    ret->scratch_buffer_top = vierkant::Buffer::create(scratch_buffer_info);

    vierkant::Buffer::create_info_t buffer_info = {};
    buffer_info.device = m_device;
    buffer_info.usage = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    buffer_info.mem_usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
    buffer_info.alignment = sizeof(VkDeviceAddress);
    buffer_info.num_bytes = 1U << 14U;

    // needed to access buffer/vertex/index/material in closest-hit shader
    ret->scene_buffers.entry_buffer = vierkant::Buffer::create(buffer_info);
    ret->scene_buffers.material_buffer = vierkant::Buffer::create(buffer_info);

    // put vertex-/index-buffer addresses into host-visible gpu-buffer
    ret->scene_buffers.vertex_buffer_addresses = vierkant::Buffer::create(buffer_info);
    ret->scene_buffers.index_buffer_addresses = vierkant::Buffer::create(buffer_info);

    return ret;
}

RayBuilder::timings_t RayBuilder::timings(const scene_acceleration_context_ptr &context)
{
    timings_t ret;
    constexpr size_t query_count = 2 * UpdateSemaphoreValue::MAX_VALUE;
    uint64_t timestamps[query_count] = {};
    auto query_result = vkGetQueryPoolResults(m_device->handle(), context->query_pool.get(), 0, query_count,
                                              sizeof(timestamps), timestamps, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
    // reset query-pool
    vkResetQueryPool(m_device->handle(), context->query_pool.get(), 0, query_count);

    double timing_millis[UpdateSemaphoreValue::MAX_VALUE] = {};

    const auto timestamp_period = m_device->properties().core.limits.timestampPeriod;

    if(query_result == VK_SUCCESS || query_result == VK_NOT_READY)
    {
        for(uint32_t i = context->query_start; i < UpdateSemaphoreValue::MAX_VALUE; ++i)
        {
            auto val = static_cast<UpdateSemaphoreValue>(i);
            auto measurement = vierkant::timestamp_millis(timestamps, val, timestamp_period);
            timing_millis[val] = measurement;
        }
    }
    ret.mesh_compute_ms = timing_millis[UpdateSemaphoreValue::MESH_COMPUTE];
    ret.update_bottom_ms = timing_millis[UpdateSemaphoreValue::UPDATE_BOTTOM];
    ret.update_top_ms = timing_millis[UpdateSemaphoreValue::UPDATE_TOP];
    ret.total_ms =
            timestamp_diff(timestamps[2 * context->query_start], timestamps[2 * UPDATE_TOP + 1], timestamp_period);
    return ret;
}

}//namespace vierkant
