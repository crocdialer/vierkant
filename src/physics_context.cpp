#include <algorithm>
#include <mutex>
#include <shared_mutex>
#include <unordered_set>

#include <crocore/ThreadPool.hpp>
#include <vierkant/Visitor.hpp>
#include <vierkant/physics_context.hpp>

// The Jolt headers don't include Jolt.h. Always include Jolt.h before including any other Jolt header.
// You can use Jolt.h in your precompiled header to speed up compilation.
#include <Jolt/Jolt.h>

// Jolt includes
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyActivationListener.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Character/Character.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/CompoundShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/PlaneShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/GearConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/PathConstraint.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/Constraints/SixDOFConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/SoftBody/SoftBodyContactListener.h>
#include <Jolt/RegisterTypes.h>

// STL includes
#include "Physics/Constraints/ConeConstraint.h"


#include <cstdarg>

#include "curve_path.hpp"

// template specializations for hashing
namespace std
{
template<>
struct hash<vierkant::collision::none_t>
{
    size_t operator()(vierkant::collision::none_t const &) const noexcept { return 0; };
};

template<>
struct hash<vierkant::collision::plane_t>
{
    size_t operator()(vierkant::collision::plane_t const &) const noexcept;
};

template<>
struct hash<vierkant::collision::sphere_t>
{
    size_t operator()(vierkant::collision::sphere_t const &) const noexcept;
};

template<>
struct hash<vierkant::collision::box_t>
{
    size_t operator()(vierkant::collision::box_t const &) const noexcept;
};

template<>
struct hash<vierkant::collision::cylinder_t>
{
    size_t operator()(vierkant::collision::cylinder_t const &) const noexcept;
};

template<>
struct hash<vierkant::collision::capsule_t>
{
    size_t operator()(vierkant::collision::capsule_t const &) const noexcept;
};

template<>
struct hash<vierkant::collision::mesh_t>
{
    size_t operator()(vierkant::collision::mesh_t const &) const noexcept;
};

template<>
struct hash<vierkant::constraint::spring_settings_t>
{
    size_t operator()(vierkant::constraint::spring_settings_t const &) const noexcept;
};

template<>
struct hash<vierkant::constraint::none_t>
{
    size_t operator()(vierkant::constraint::none_t const &) const noexcept { return 0; };
};

template<>
struct hash<vierkant::constraint::point_t>
{
    size_t operator()(vierkant::constraint::point_t const &) const noexcept;
};

template<>
struct hash<vierkant::constraint::distance_t>
{
    size_t operator()(vierkant::constraint::distance_t const &) const noexcept;
};

}// namespace std

// Callback for traces, connect this to your own trace function if you have one
static void trace_impl(const char *inFMT, ...)
{
    // Format the message
    va_list list;
    va_start(list, inFMT);
    char buffer[1024];
    vsnprintf(buffer, sizeof(buffer), inFMT, list);
    va_end(list);
    spdlog::debug(buffer);
}

namespace vierkant
{

//! anonymous namespace to force internal linkage
namespace
{
glm::vec3 type_cast(const JPH::Vec3 &v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
JPH::Vec3 type_cast(const glm::vec3 &v) { return {v.x, v.y, v.z}; }
glm::vec4 type_cast(const JPH::Vec4 &v) { return {v.GetX(), v.GetY(), v.GetZ(), v.GetW()}; }
JPH::Vec4 type_cast(const glm::vec4 &v) { return {v.x, v.y, v.z, v.w}; }
glm::quat type_cast(const JPH::Quat &q) { return {q.GetW(), q.GetX(), q.GetY(), q.GetZ()}; }
JPH::Quat type_cast(const glm::quat &q) { return {q.x, q.y, q.z, q.w}; }

vierkant::AABB type_cast(const JPH::AABox &in_aabb) { return {type_cast(in_aabb.mMin), type_cast(in_aabb.mMax)}; }

vierkant::transform_t type_cast(const JPH::Mat44 &mat)
{
    glm::mat4 tmp(type_cast(mat.GetColumn4(0)), type_cast(mat.GetColumn4(1)), type_cast(mat.GetColumn4(2)),
                  type_cast(mat.GetColumn4(3)));
    vierkant::transform_t ret = vierkant::transform_cast(tmp);
    return ret;
}

//! returns a local coordinate frame for a given normalized direction
glm::mat3 local_frame(const glm::vec3 &direction)
{
    const float len2 = dot(direction.xy(), direction.xy());
    glm::vec3 tangentX = len2 > 0 ? glm::vec3(-direction.y, direction.x, 0) / sqrtf(len2) : glm::vec3(1, 0, 0);
    glm::vec3 tangentY = cross(direction, tangentX);
    return {tangentX, tangentY, direction};
}

//! curve of a path-object for jolt. jolt-bodies have no scale, so the scale goes into the curve.
//! auto-handles are resolved first, they change under non-uniform scale
vierkant::baked_curve_t bake_path(const vierkant::PhysicsContext::path_object_t &path_object)
{
    const auto &[curve, transform] = path_object;
    vierkant::curve_t scaled = curve;
    const auto handles = vierkant::curve_handles(curve);
    for(size_t i = 0; i < scaled.points.size(); ++i)
    {
        auto &p = scaled.points[i];
        p.position *= transform.scale;
        p.in_handle = handles[i].first * transform.scale;
        p.out_handle = handles[i].second * transform.scale;
        p.auto_handles = false;
    }
    return vierkant::bake_curve(scaled);
}

//! world-pose of a path-object, without scale
JPH::Mat44 path_pose(const vierkant::transform_t &transform)
{ return JPH::Mat44::sRotationTranslation(type_cast(transform.rotation), type_cast(transform.translation)); }

//! frame of a path at a fraction, as jolt builds it: tangent, binormal, normal, point
JPH::Mat44 path_frame(const JPH::PathConstraintPath &path, float fraction)
{
    JPH::Vec3 point, tangent, normal, binormal;
    path.GetPointOnPath(fraction, point, tangent, normal, binormal);
    return {JPH::Vec4(tangent, 0.f), JPH::Vec4(binormal, 0.f), JPH::Vec4(normal, 0.f), JPH::Vec4(point, 1.f)};
}

// Callback for asserts, connect this to your own assert handler if you have one
[[maybe_unused]] bool AssertFailedImpl(const char *inExpression, const char *inMessage, const char *inFile,
                                       uint32_t inLine)
{
    spdlog::error("{} : {} : ({}) {}", inFile, inLine, inExpression, inMessage ? inMessage : "");
    return true;
};

class JoltDebugRenderer final : public JPH::DebugRenderer
{
public:
    JoltDebugRenderer() { Initialize(); }

    /// Draw a single back face culled triangle
    void DrawTriangle(JPH::RVec3Arg /*inV1*/, JPH::RVec3Arg /*inV2*/, JPH::RVec3Arg /*inV3*/, JPH::ColorArg /*inColor*/,
                      ECastShadow /*inCastShadow*/) override
    {}

    void DrawLine(JPH::RVec3Arg inFrom, JPH::RVec3Arg inTo, JPH::ColorArg inColor) override
    {
        line_geometry->positions.push_back(type_cast(inFrom));
        line_geometry->positions.push_back(type_cast(inTo));
        line_geometry->colors.push_back(type_cast(inColor.ToVec4()));
        line_geometry->colors.push_back(type_cast(inColor.ToVec4()));
    }

    JPH::DebugRenderer::Batch CreateTriangleBatch(const Triangle *inTriangles, int inTriangleCount) override
    { return CreateTriangleBatch(inTriangles->mV, inTriangleCount * 3, nullptr, 0); };

    JPH::DebugRenderer::Batch CreateTriangleBatch(const Vertex *inVertices, int inVertexCount,
                                                  const uint32_t *inIndices, int inIndexCount) override
    {
        auto geom = vierkant::Geometry::create();
        geom->positions.resize(inVertexCount);
        geom->normals.resize(inVertexCount);
        geom->tex_coords.resize(inVertexCount);
        geom->colors.resize(inVertexCount, glm::vec4(1));
        for(int i = 0; i < inVertexCount; ++i)
        {
            const auto &v = inVertices[i];
            geom->positions[i] = {v.mPosition.x, v.mPosition.y, v.mPosition.z};
            geom->normals[i] = {v.mNormal.x, v.mNormal.y, v.mNormal.z};
            geom->tex_coords[i] = {v.mUV.x, v.mUV.y};
            geom->colors[i] = type_cast(v.mColor.ToVec4());
        }
        if(inIndices) { geom->indices = {inIndices, inIndices + inIndexCount}; }

        auto out_batch = new Batch;
        out_batch->triangles = geom;
        return out_batch;
    };

    void DrawGeometry(JPH::RMat44Arg inModelMatrix, const JPH::AABox &inWorldSpaceBounds, float /*inLODScaleSq*/,
                      JPH::ColorArg inModelColor, const GeometryRef &inGeometry, ECullMode /*inCullMode*/,
                      ECastShadow /*inCastShadow*/, EDrawMode inDrawMode) override
    {
        if(!inGeometry->mLODs.empty())
        {
            auto *batch = (Batch *) (inGeometry->mLODs.front().mTriangleBatch.GetPtr());

            if(inDrawMode == JPH::DebugRenderer::EDrawMode::Solid)
            {
                aabbs.push_back(type_cast(inWorldSpaceBounds));
                colors.push_back(type_cast(inModelColor.ToVec4()));
                triangle_meshes.emplace_back(type_cast(inModelMatrix), batch->triangles);
            }
        }
    };

    void DrawText3D(JPH::RVec3Arg /*inPosition*/, const JPH::string_view & /*inString*/, JPH::ColorArg /*inColor*/,
                    float /*inHeight*/) override {};

    void clear()
    {
        line_geometry->positions.clear();
        line_geometry->colors.clear();
        aabbs.clear();
        colors.clear();
        triangle_meshes.clear();
    }

    GeometryPtr line_geometry = vierkant::Geometry::create();
    std::vector<vierkant::AABB> aabbs;
    std::vector<glm::vec4> colors;
    std::vector<std::pair<vierkant::transform_t, GeometryConstPtr>> triangle_meshes;

private:
    struct Batch : public JPH::RefTargetVirtual
    {
        // stores an indexed triangle geometry
        vierkant::GeometryPtr triangles;

        std::atomic<uint32_t> m_ref_count = 0;
        void AddRef() override { ++m_ref_count; }
        void Release() override
        {
            if(--m_ref_count == 0) delete this;
        }
    };
};

///// Implementation of a JoltJobSystem using a thread pool
class JoltJobSystem final : public JPH::JobSystemWithBarrier
{
public:
    JoltJobSystem(const uint32_t max_jobs, const uint32_t max_barriers, crocore::ThreadPool &pool)
        : JobSystemWithBarrier(max_barriers), m_threadpool(pool), m_jobs(max_jobs, max_jobs),
          m_max_concurrency(pool.num_threads() - 1)
    {}
    ~JoltJobSystem() override
    {
        // queued tasks hold a raw Job*, which they release back into m_jobs. none may outlive us.
        for(uint32_t num_queued = m_num_queued; num_queued; num_queued = m_num_queued)
        {
            // a pool without worker-threads only runs its tasks when polled
            if(m_threadpool.num_threads()) { m_num_queued.wait(num_queued); }
            else
            {
                m_threadpool.poll();
            }
        }
    }

    [[nodiscard]] int GetMaxConcurrency() const override { return (int) m_max_concurrency; }
    JPH::JobHandle CreateJob(const char *name, JPH::ColorArg color, const JobFunction &inJobFunction,
                             uint32_t inNumDependencies) override
    {
        Job *job = allocate_job(name, color, inJobFunction, inNumDependencies);

        // Construct handle to keep a reference, the job is queued below and may immediately complete
        JobHandle handle(job);

        // If there are no dependencies, queue the job now
        if(inNumDependencies == 0) { queue(job); }

        return handle;
    }

    void CreateJobs(const char *name, JPH::ColorArg color, const JobFunction &inJobFunction, JobHandle *outJobs,
                    uint32_t inNumJobs, uint32_t inNumDependencies) override
    {
        // all handles exist before any job of the batch is queued
        for(uint32_t i = 0; i < inNumJobs; ++i)
        {
            outJobs[i] = JobHandle(allocate_job(name, color, inJobFunction, inNumDependencies));
        }

        if(inNumDependencies == 0)
        {
            static_assert(sizeof(JobHandle) == sizeof(Job *));
            QueueJobs(reinterpret_cast<Job **>(outJobs), inNumJobs);
        }
    }

protected:
    // See JPH::JobSystem
    void QueueJob(Job *inJob) override { queue(inJob); }
    void QueueJobs(Job **inJobs, const uint32_t inNumJobs) override
    {
        for(auto j = inJobs, end = inJobs + inNumJobs; j < end; ++j) { queue(*j); }
    }
    void FreeJob(Job *inJob) override { m_jobs.destroy(inJob); }

private:
    Job *allocate_job(const char *name, JPH::ColorArg color, const JobFunction &inJobFunction,
                      uint32_t inNumDependencies)
    {
        // loop until we can get a job from the free list
        uint32_t index;
        for(;;)
        {
            index = m_jobs.create(name, color, this, inJobFunction, inNumDependencies);
            if(index != crocore::fixed_size_free_list<Job>::s_invalid_index) break;
            JPH_ASSERT(false, "No jobs available!");
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
        return &m_jobs.get(index);
    }

    inline void queue(Job *inJob)
    {
        inJob->AddRef();
        m_num_queued++;
        m_threadpool.post_no_track([this, inJob] {
            inJob->Execute();
            inJob->Release();
            if(!--m_num_queued) { m_num_queued.notify_all(); }
        });
    }

    crocore::ThreadPool &m_threadpool;
    crocore::fixed_size_free_list<Job> m_jobs;
    std::atomic<size_t> m_max_concurrency;

    //! number of tasks posted to the threadpool that have not run yet, see the destructor
    std::atomic<uint32_t> m_num_queued = 0;
};

// Layer that objects can be in, determines which other objects it can collide with
// Typically you at least want to have 1 layer for moving bodies and 1 layer for static bodies, but you can have more
// layers if you want. E.g. you could have a layer for high detail collision (which is not used by the physics simulation
// but only if you do collision testing).
namespace Layers
{
constexpr JPH::ObjectLayer NON_MOVING = 0;
constexpr JPH::ObjectLayer MOVING = 1;
constexpr JPH::ObjectLayer NUM_LAYERS = 2;
};// namespace Layers

/// Class that determines if two object layers can collide
class JoltObjectLayerPairFilter : public JPH::ObjectLayerPairFilter
{
public:
    [[nodiscard]] bool ShouldCollide(JPH::ObjectLayer inObject1, JPH::ObjectLayer inObject2) const override
    {
        switch(inObject1)
        {
            case Layers::NON_MOVING: return inObject2 == Layers::MOVING;// Non moving only collides with moving
            case Layers::MOVING: return true;                           // Moving collides with everything
            default: JPH_ASSERT(false); return false;
        }
    }
};

// Each broadphase layer results in a separate bounding volume tree in the broad phase. You at least want to have
// a layer for non-moving and moving objects to avoid having to update a tree full of static objects every frame.
// You can have a 1-on-1 mapping between object layers and broadphase layers (like in this case) but if you have
// many object layers you'll be creating many broad phase trees, which is not efficient. If you want to fine tune
// your broadphase layers define JPH_TRACK_BROADPHASE_STATS and look at the stats reported on the TTY.
namespace BroadPhaseLayers
{
constexpr JPH::BroadPhaseLayer NON_MOVING(0);
constexpr JPH::BroadPhaseLayer MOVING(1);
constexpr uint32_t NUM_LAYERS(2);
};// namespace BroadPhaseLayers

// BroadPhaseLayerInterface implementation
// This defines a mapping between object and broadphase layers.
class JoltBPLayerInterface final : public JPH::BroadPhaseLayerInterface
{
public:
    JoltBPLayerInterface()
    {
        // Create a mapping table from object to broad phase layer
        mObjectToBroadPhase[Layers::NON_MOVING] = BroadPhaseLayers::NON_MOVING;
        mObjectToBroadPhase[Layers::MOVING] = BroadPhaseLayers::MOVING;
    }

    [[nodiscard]] uint32_t GetNumBroadPhaseLayers() const override { return BroadPhaseLayers::NUM_LAYERS; }

    [[nodiscard]] JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer inLayer) const override
    {
        JPH_ASSERT(inLayer < Layers::NUM_LAYERS);
        return mObjectToBroadPhase[inLayer];
    }

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    [[nodiscard]] const char *GetBroadPhaseLayerName(JPH::BroadPhaseLayer inLayer) const override
    {
        switch(static_cast<JPH::BroadPhaseLayer::Type>(inLayer))
        {
            case static_cast<JPH::BroadPhaseLayer::Type>(BroadPhaseLayers::NON_MOVING): return "NON_MOVING";
            case static_cast<JPH::BroadPhaseLayer::Type>(BroadPhaseLayers::MOVING): return "MOVING";
            default: JPH_ASSERT(false); return "INVALID";
        }
    }
#endif// JPH_EXTERNAL_PROFILE || JPH_PROFILE_ENABLED

private:
    JPH::BroadPhaseLayer mObjectToBroadPhase[Layers::NUM_LAYERS]{};
};

/// Class that determines if an object layer can collide with a broadphase layer
class JoltObjectVsBroadPhaseLayerFilter : public JPH::ObjectVsBroadPhaseLayerFilter
{
public:
    [[nodiscard]] bool ShouldCollide(JPH::ObjectLayer inLayer1, JPH::BroadPhaseLayer inLayer2) const override
    {
        switch(inLayer1)
        {
            case Layers::NON_MOVING: return inLayer2 == BroadPhaseLayers::MOVING;
            case Layers::MOVING: return true;
            default: JPH_ASSERT(false); return false;
        }
    }
};

class BodyInterfaceImpl : public vierkant::PhysicsContext::BodyInterface
{
public:
    BodyInterfaceImpl(JPH::BodyInterface &jolt_body_interface,
                      const std::unordered_map<uint32_t, JPH::BodyID> &body_id_map)
        : m_jolt_body_interface(jolt_body_interface), m_body_id_map(body_id_map)
    {}

    ~BodyInterfaceImpl() override = default;

    [[nodiscard]] bool get_transform(uint32_t objectId, vierkant::transform_t &t) const override
    {
        if(auto body_id = get_body_id(objectId))
        {
            JPH::RVec3 position;
            JPH::Quat rotation{};
            m_jolt_body_interface.GetPositionAndRotation(*body_id, position, rotation);
            t.translation = type_cast(position);
            t.rotation = type_cast(rotation);
            return true;
        }
        return false;
    }

    void set_transform(uint32_t objectId, const vierkant::transform_t &t) const override
    {
        if(auto body_id = get_body_id(objectId))
        {
            auto position = type_cast(t.translation);
            auto rotation = type_cast(t.rotation);
            m_jolt_body_interface.SetPositionAndRotation(*body_id, position, rotation, JPH::EActivation::Activate);
        }
    }

    void add_force(uint32_t objectId, const glm::vec3 &force) override
    {
        if(auto body_id = get_body_id(objectId)) { m_jolt_body_interface.AddForce(*body_id, type_cast(force)); }
    }

    void add_force(uint32_t objectId, const glm::vec3 &force, const glm::vec3 &offset) override
    {
        if(auto body_id = get_body_id(objectId))
        {
            m_jolt_body_interface.AddForce(*body_id, type_cast(force), type_cast(offset));
        }
    }

    void add_impulse(uint32_t objectId, const glm::vec3 &impulse) override
    {
        if(auto body_id = get_body_id(objectId)) { m_jolt_body_interface.AddImpulse(*body_id, type_cast(impulse)); }
    }

    void add_impulse(uint32_t objectId, const glm::vec3 &impulse, const glm::vec3 &offset) override
    {
        if(auto body_id = get_body_id(objectId))
        {
            m_jolt_body_interface.AddImpulse(*body_id, type_cast(impulse), type_cast(offset));
        }
    }

    [[nodiscard]] glm::vec3 velocity(uint32_t objectId) const override
    {
        if(auto body_id = get_body_id(objectId))
        {
            auto velocity = m_jolt_body_interface.GetLinearVelocity(*body_id);
            return type_cast(velocity);
        }
        return {};
    }

    void set_velocity(uint32_t objectId, const glm::vec3 &velocity) override
    {
        if(auto body_id = get_body_id(objectId))
        {
            m_jolt_body_interface.SetLinearVelocity(*body_id, type_cast(velocity));
        }
    }

    [[nodiscard]] glm::vec3 angular_velocity(uint32_t objectId) const override
    {
        if(auto body_id = get_body_id(objectId))
        {
            return type_cast(m_jolt_body_interface.GetAngularVelocity(*body_id));
        }
        return {};
    }

    void activate(uint32_t objectId) override
    {
        if(auto body_id = get_body_id(objectId)) { m_jolt_body_interface.ActivateBody(*body_id); }
    }

    void activate_in_aabb(const vierkant::AABB &aabb) override
    {
        m_jolt_body_interface.ActivateBodiesInAABox(JPH::AABox(type_cast(aabb.min), type_cast(aabb.max)),
                                                    m_broad_phase_layer_filter, m_object_layer_filter);
    }

    bool is_active(uint32_t objectId) override
    {
        if(auto body_id = get_body_id(objectId)) { return m_jolt_body_interface.IsActive(*body_id); }
        return false;
    }

private:
    [[nodiscard]] inline std::optional<JPH::BodyID> get_body_id(uint32_t objectId) const
    {
        if(const auto it = m_body_id_map.find(objectId); it != m_body_id_map.end()) { return it->second; }
        return {};
    }

    //! lookup of body-ids
    JPH::BodyInterface &m_jolt_body_interface;
    JPH::ObjectLayerFilter m_object_layer_filter;
    JPH::BroadPhaseLayerFilter m_broad_phase_layer_filter;
    const std::unordered_map<uint32_t, JPH::BodyID> &m_body_id_map;
};

//! selects bodies for a query
class QueryBodyFilter final : public JPH::BodyFilter
{
public:
    explicit QueryBodyFilter(const vierkant::physics_query_t &query) : m_query(query) {}

    [[nodiscard]] bool ShouldCollideLocked(const JPH::Body &body) const override
    {
        if(body.IsSensor() && !m_query.sensors) { return false; }
        return std::ranges::find(m_query.ignore, static_cast<uint32_t>(body.GetUserData())) == m_query.ignore.end();
    }

private:
    const vierkant::physics_query_t &m_query;
};

//! collects the object-id of each body that was hit
class ObjectIdCollector final : public JPH::CollideShapeCollector
{
public:
    void OnBody(const JPH::Body &body) override { m_current_id = static_cast<uint32_t>(body.GetUserData()); }

    void AddHit(const JPH::CollideShapeResult & /*result*/) override
    {
        // hits arrive grouped by body
        if(object_ids.empty() || object_ids.back() != m_current_id) { object_ids.push_back(m_current_id); }
    }

    std::vector<uint32_t> object_ids;

private:
    uint32_t m_current_id = 0;
};

class JoltContext : public JPH::BodyActivationListener, public JPH::ContactListener, public JPH::SoftBodyContactListener
{
public:
    /// Maximum amount of jobs to allow
    constexpr static uint32_t max_physics_jobs = 2048;

    /// Maximum amount of barriers to allow
    constexpr static uint32_t max_physics_barriers = 8;

    /// Max distance between the floor and a character to still consider it standing on the floor
    constexpr static float character_max_separation = 0.05f;

    explicit JoltContext(crocore::ThreadPool *const thread_pool = nullptr) : thread_pool(thread_pool)
    {
        // Register allocation hook. In this example we'll just let Jolt use malloc / free but you can override these if you want (see Memory.h).
        // This needs to be done before any other Jolt function is called.
        JPH::RegisterDefaultAllocator();

        // register trace-function
        JPH::Trace = &trace_impl;

        JPH_IF_ENABLE_ASSERTS(JPH::AssertFailed = AssertFailedImpl;)

        // Create a factory, this class is responsible for creating instances of classes based on their name or hash and is mainly used for deserialization of saved data.
        // It is not directly used in this example but still required.
        m_factory = std::make_unique<JPH::Factory>();
        JPH::Factory::sInstance = m_factory.get();

        // Register all physics types with the factory and install their collision handlers with the CollisionDispatch class.
        // If you have your own custom shape types you probably need to register their handlers with the CollisionDispatch before calling this function.
        // If you implement your own default material (PhysicsMaterial::sDefault) make sure to initialize it before this function or else this function will create one for you.
        JPH::RegisterTypes();

        m_temp_allocator = std::make_unique<JPH::TempAllocatorImpl>(10 * 1024 * 1024);

        if(thread_pool)
        {
            job_system = std::make_unique<JoltJobSystem>(JoltContext::max_physics_jobs,
                                                         JoltContext::max_physics_barriers, *thread_pool);
        }
        else
        {
            job_system = std::make_unique<JPH::JobSystemThreadPool>(
                    max_physics_jobs, max_physics_barriers, static_cast<int>(std::thread::hardware_concurrency() - 1));
        }
        physics_system.Init(m_maxBodies, m_numBodyMutexes, m_maxBodyPairs, m_maxContactConstraints,
                            m_broad_phase_layer_interface, m_object_vs_broadphase_layer_filter,
                            m_object_vs_object_layer_filter);

        // A body activation listener gets notified when bodies activate and go to sleep
        // Note that this is called from a job so whatever you do here needs to be thread safe.
        // Registering one is entirely optional.
        physics_system.SetBodyActivationListener(this);

        // A contact listener gets notified when bodies (are about to) collide, and when they separate again.
        // Note that this is called from a job so whatever you do here needs to be thread safe.
        // Registering one is entirely optional.
        physics_system.SetContactListener(this);
        physics_system.SetSoftBodyContactListener(this);

        body_system = std::make_unique<BodyInterfaceImpl>(physics_system.GetBodyInterfaceNoLock(), body_id_map);

        JPH::DebugRenderer::sInstance = nullptr;
        debug_render = std::make_unique<JoltDebugRenderer>();
    }

    ~JoltContext() override
    {
        // ~Character destroys its body without removing it first, and needs the physics-system alive.
        // neither is given by member-destruction-order, 'characters' is declared before 'physics_system'.
        for(const auto &[object_id, character]: characters) { character->RemoveFromPhysicsSystem(); }
        characters.clear();

        // stupid singleton-hack
        JPH::DebugRenderer::sInstance = debug_render.get();
        debug_render.reset();

        // Unregisters all types with the factory and cleans up the default material
        JPH::UnregisterTypes();
        JPH::Factory::sInstance = nullptr;
    }

    // If you take larger steps than 1 / 60th of a second you need to do multiple collision steps
    // in order to keep the simulation stable. Do 1 collision step per 1 / 60th of a second (round up).
    inline void update(float delta, int num_steps = 1)
    {
        physics_system.Update(delta, num_steps, m_temp_allocator.get(), job_system.get());

        // refresh ground-state, needs to happen after every PhysicsSystem::Update
        for(const auto &[object_id, character]: characters) { character->PostSimulation(character_max_separation); }
    }

    //! create a JPH::Character, owning its own dynamic body with locked rotation
    JPH::BodyID create_character(uint32_t objectId, const vierkant::transform_t &transform,
                                 const vierkant::physics_component_t &cmp, float mass, const JPH::Shape *shape)
    {
        const JPH::Ref<JPH::CharacterSettings> settings = new JPH::CharacterSettings;
        settings->mShape = shape;
        settings->mLayer = Layers::MOVING;
        settings->mMass = mass;
        settings->mMaxSlopeAngle = cmp.character->max_slope_angle;

        // no contact-friction: it would stick the character to walls mid-air and fight the
        // velocity-tracker on the ground. all resistance comes from the tracker instead,
        // cmp.friction is deliberately ignored here.
        settings->mFriction = 0.f;

        // only contacts on the shape's lower hemisphere may support the character.
        // the default plane accepts any contact, which would let a character 'stand' by touching a ceiling.
        // GetLocalBounds() is relative to the center-of-mass, the supporting-volume relative to the shape's origin.
        auto bounds = shape->GetLocalBounds();
        float bottom = bounds.mMin.GetY() + shape->GetCenterOfMass().GetY();
        float radius = .25f * (bounds.GetSize().GetX() + bounds.GetSize().GetZ());
        settings->mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -(bottom + radius));

        auto character = new JPH::Character(settings, type_cast(transform.translation), type_cast(transform.rotation),
                                            objectId, &physics_system);
        character->AddToPhysicsSystem(JPH::EActivation::Activate);
        characters[objectId] = character;

        // match the motion-quality used for all other bodies
        auto body_id = character->GetBodyID();
        physics_system.GetBodyInterface().SetMotionQuality(body_id, JPH::EMotionQuality::LinearCast);
        return body_id;
    }

    void OnBodyActivated(const JPH::BodyID & /*inBodyID*/, uint64_t /*inBodyUserData*/) override {}

    void OnBodyDeactivated(const JPH::BodyID & /*inBodyID*/, uint64_t /*inBodyUserData*/) override {}

    JPH::ValidateResult OnContactValidate(const JPH::Body & /*inBody1*/, const JPH::Body & /*inBody2*/,
                                          JPH::RVec3Arg /*inBaseOffset*/,
                                          const JPH::CollideShapeResult & /*inCollisionResult*/) override
    {
        // Allows you to ignore a contact before it is created (using layers to not make objects collide is cheaper!)
        return JPH::ValidateResult::AcceptAllContactsForThisBodyPair;
    }

    void OnContactAdded(const JPH::Body &inBody1, const JPH::Body &inBody2, const JPH::ContactManifold & /*inManifold*/,
                        JPH::ContactSettings & /*ioSettings*/) override
    {
        const auto obj1 = static_cast<uint32_t>(inBody1.GetUserData());
        const auto obj2 = static_cast<uint32_t>(inBody2.GetUserData());
        {
            std::shared_lock lock(callback_mutex);
            if(!callback_map.contains(obj1) && !callback_map.contains(obj2)) { return; }
        }

        std::unique_lock lock(contact_mutex);
        auto &pair = contact_pairs[contact_key(inBody1.GetID(), inBody2.GetID())];
        if(!pair.num_contacts++)
        {
            pair.object_id1 = obj1;
            pair.object_id2 = obj2;
            if(!object_contacts[object_key(obj1, obj2)]++) { contact_events.push_back({obj1, obj2, true}); }
        }
    }

    void OnContactPersisted(const JPH::Body & /*inBody1*/, const JPH::Body & /*inBody2*/,
                            const JPH::ContactManifold & /*inManifold*/, JPH::ContactSettings & /*ioSettings*/) override
    {
        //        spdlog::debug("A contact was persisted");
    }

    void OnContactRemoved(const JPH::SubShapeIDPair &inSubShapePair) override
    {
        // the bodies might be gone already
        std::unique_lock lock(contact_mutex);
        auto it = contact_pairs.find(contact_key(inSubShapePair.GetBody1ID(), inSubShapePair.GetBody2ID()));
        if(it != contact_pairs.end() && !--it->second.num_contacts)
        {
            const auto [obj1, obj2, num_contacts] = it->second;
            contact_pairs.erase(it);

            auto object_it = object_contacts.find(object_key(obj1, obj2));
            if(!--object_it->second)
            {
                object_contacts.erase(object_it);
                contact_events.push_back({obj1, obj2, false});
            }
        }
    }

    //! end all contacts of an object now, jolt reports them with the next step
    void end_contacts(uint32_t object_id)
    {
        std::unique_lock lock(contact_mutex);
        std::erase_if(contact_pairs, [this, object_id](const auto &item) {
            const auto &pair = item.second;
            if(pair.object_id1 != object_id && pair.object_id2 != object_id) { return false; }
            if(object_contacts.erase(object_key(pair.object_id1, pair.object_id2)))
            {
                contact_events.push_back({pair.object_id1, pair.object_id2, false});
            }
            return true;
        });
    }

    JPH::SoftBodyValidateResult
    OnSoftBodyContactValidate([[maybe_unused]] const JPH::Body &inSoftBody,
                              [[maybe_unused]] const JPH::Body &inOtherBody,
                              [[maybe_unused]] JPH::SoftBodyContactSettings &ioSettings) override
    { return JPH::SoftBodyValidateResult::AcceptContact; }

    void OnSoftBodyContactAdded([[maybe_unused]] const JPH::Body &inSoftBody,
                                [[maybe_unused]] const JPH::SoftBodyManifold &inManifold) override
    {}

    //! collision-shape storage
    std::unordered_map<vierkant::CollisionShapeId, JPH::Ref<JPH::Shape>> shapes;
    std::unordered_map<vierkant::collision::shape_t, std::pair<vierkant::CollisionShapeId, uint32_t>> shape_ids;

    //! constraint storage
    std::unordered_map<vierkant::ConstraintId, JPH::Ref<JPH::Constraint>> constraints;

    //! lookup of constraint-ids
    std::unordered_map<uint32_t, std::unordered_set<vierkant::ConstraintId>> constraint_id_map;

    //! map object-ids to a set of connected objects
    std::unordered_map<uint32_t, std::unordered_set<uint32_t>> constraint_dependencies;
    std::unordered_set<uint32_t> dirty_contraint_objects;

    //! a path-constraint and the path it was built from
    struct path_record_t
    {
        //! object with the constraint-component
        uint32_t owner = 0;
        uint32_t path_object = 0;

        //! the path-object has no body
        bool fixed_to_world = true;
        vierkant::PhysicsContext::path_object_t source;

        //! another curve or scale, or another pose of a path fixed to the world.
        //! a path on a body needs no rebuild when it moves, jolt carries it
        [[nodiscard]] bool changed(const std::optional<vierkant::PhysicsContext::path_object_t> &current) const
        {
            if(!current) { return true; }
            const auto &a = source.transform, &b = current->transform;
            if(source.curve != current->curve || a.scale != b.scale) { return true; }
            return fixed_to_world && (a.translation != b.translation || a.rotation != b.rotation);
        }
    };
    std::unordered_map<vierkant::ConstraintId, path_record_t> path_constraints;

    //! lookup of body-ids
    std::unordered_map<uint32_t, JPH::BodyID> body_id_map;

    //! character storage. their bodies are additionally tracked in body_id_map.
    std::unordered_map<uint32_t, JPH::Ref<JPH::Character>> characters;

    //! lookup of callback-structs
    std::unordered_map<uint32_t, vierkant::PhysicsContext::callbacks_t> callback_map;

    //! guards callback_map. physics-jobs take it while jolt holds its locks, so never call jolt with it
    std::shared_mutex callback_mutex;

    //! two touching bodies. compound- and mesh-shapes have a contact per sub-shape
    struct contact_pair_t
    {
        uint32_t object_id1 = 0;
        uint32_t object_id2 = 0;
        uint32_t num_contacts = 0;
    };
    std::unordered_map<uint64_t, contact_pair_t> contact_pairs;

    static uint64_t contact_key(const JPH::BodyID &body1, const JPH::BodyID &body2)
    { return static_cast<uint64_t>(body1.GetIndexAndSequenceNumber()) << 32 | body2.GetIndexAndSequenceNumber(); }

    //! number of contact_pairs per two objects. more than one while an object gets a new body
    std::unordered_map<uint64_t, uint32_t> object_contacts;

    static uint64_t object_key(uint32_t object_id1, uint32_t object_id2)
    { return static_cast<uint64_t>(std::min(object_id1, object_id2)) << 32 | std::max(object_id1, object_id2); }

    //! contacts that began or ended, waiting for PhysicsContext::dispatch_contacts
    struct contact_event_t
    {
        uint32_t object_id1 = 0;
        uint32_t object_id2 = 0;
        bool begin = false;
    };
    std::vector<contact_event_t> contact_events;

    //! guards contact_pairs, object_contacts and contact_events, written by physics-jobs
    std::mutex contact_mutex;

    std::shared_mutex mutex;

    //! the actual physics system.
    JPH::PhysicsSystem physics_system;

    std::unique_ptr<BodyInterfaceImpl> body_system;

    //! job-system backing physics-jobs
    std::unique_ptr<JPH::JobSystemWithBarrier> job_system;
    crocore::ThreadPool *thread_pool = nullptr;

    std::unique_ptr<JoltDebugRenderer> debug_render;

private:
    // This is the max amount of rigid bodies that you can add to the physics system.
    // If you try to add more you'll get an error.
    uint32_t m_maxBodies = 65536;

    // This determines how many mutexes to allocate to protect rigid bodies from concurrent access.
    // Set it to 0 for the default settings.
    uint32_t m_numBodyMutexes = 0;

    // This is the max amount of body pairs that can be queued at any time (the broad phase will detect overlapping
    // body pairs based on their bounding boxes and will insert them into a queue for the narrowphase).
    // If you make this buffer too small the queue will fill up
    // and the broad phase jobs will start to do narrow phase work. This is slightly less efficient.
    uint32_t m_maxBodyPairs = 65536;

    // This is the maximum size of the contact constraint buffer.
    // If more contacts (collisions between bodies) are detected than this number then these contacts will be ignored
    // and bodies will start interpenetrating / fall through the world.
    uint32_t m_maxContactConstraints = 10240;

    // Create mapping table from object layer to broadphase layer
    // Note: As this is an interface, PhysicsSystem will take a reference to this so this instance needs to stay alive!
    JoltBPLayerInterface m_broad_phase_layer_interface;

    // Create class that filters object vs broadphase layers
    // Note: As this is an interface, PhysicsSystem will take a reference to this so this instance needs to stay alive!
    JoltObjectVsBroadPhaseLayerFilter m_object_vs_broadphase_layer_filter;

    // Create class that filters object vs object layers
    // Note: As this is an interface, PhysicsSystem will take a reference to this so this instance needs to stay alive!
    JoltObjectLayerPairFilter m_object_vs_object_layer_filter;

    // We need a temp allocator for temporary allocations during the physics update. We're
    // pre-allocating 10 MB to avoid having to do allocations during the physics update.
    // B.t.w. 10 MB is way too much for this example but it is a typical value you can use.
    // If you don't want to pre-allocate you can also use TempAllocatorMalloc to fall back to
    // malloc / free.
    std::unique_ptr<JPH::TempAllocatorImpl> m_temp_allocator;

    // Create a factory, this class is responsible for creating instances of classes
    // based on their name or hash and is mainly used for deserialization of saved data.
    // It is not directly used in this example but still required.
    std::unique_ptr<JPH::Factory> m_factory;
};
}// namespace

struct PhysicsContext::engine
{
    JoltContext jolt;
    explicit engine(crocore::ThreadPool *const thread_pool = nullptr) : jolt(thread_pool) {}
};

PhysicsContext::PhysicsContext(crocore::ThreadPool *const thread_pool)
    : m_engine(std::make_unique<PhysicsContext::engine>(thread_pool))
{}

PhysicsContext::PhysicsContext(PhysicsContext &&other) noexcept { std::swap(m_engine, other.m_engine); }

PhysicsContext &PhysicsContext::operator=(PhysicsContext other)
{
    std::swap(m_engine, other.m_engine);
    return *this;
}

void PhysicsContext::step_simulation(float timestep, int max_sub_steps)
{ m_engine->jolt.update(timestep, max_sub_steps); }

CollisionShapeId PhysicsContext::create_collision_shape(const collision::mesh_t &mesh_cmp, const glm::vec3 &scale)
{
    if(!mesh_provider || !mesh_cmp.mesh_id) { return CollisionShapeId::nil(); }
    auto *mesh_asset = mesh_provider(mesh_cmp.mesh_id);
    if(!mesh_asset || !mesh_asset->bundle) { return CollisionShapeId::nil(); }

    JPH::StaticCompoundShapeSettings compound_shape_settings;
    const auto &mesh_bundle = *mesh_asset->bundle;

    // avoid duplicates
    std::map<std::tuple<uint32_t, uint32_t>, JPH::Ref<JPH::Shape>> shape_map;

    for(uint32_t i = 0; i < mesh_bundle.entries.size(); ++i)
    {
        const auto &entry = mesh_bundle.entries[i];
        assert(!entry.lods.empty());
        if(entry.lods.empty()) { continue; }
        if(mesh_cmp.entry_indices && !mesh_cmp.entry_indices->contains(i)) { continue; }

        const auto &lod = entry.lods[std::min<uint32_t>(mesh_cmp.lod_bias, entry.lods.size() - 1)];

        auto shape_it = shape_map.find({entry.vertex_offset, lod.base_index});
        if(shape_it == shape_map.end())
        {
            JPH::MeshShapeSettings mesh_shape_settings{};

            auto &points = mesh_shape_settings.mTriangleVertices;
            points.resize(entry.num_vertices);

            uint32_t num_triangles = lod.num_indices / 3;
            auto &triangles = mesh_shape_settings.mIndexedTriangles;
            triangles.resize(num_triangles);

            auto data = mesh_bundle.vertex_buffer.data() + entry.vertex_offset * mesh_bundle.vertex_stride;
            for(uint32_t v = 0; v < entry.num_vertices; ++v, data += mesh_bundle.vertex_stride)
            {
                auto p = *reinterpret_cast<const glm::vec3 *>(data) * scale;
                points[v] = {p.x, p.y, p.z};
            }
            for(uint32_t t = 0; t < num_triangles; t++)
            {
                uint32_t base_index = lod.base_index + 3 * t;
                triangles[t] = JPH::IndexedTriangle(mesh_bundle.index_buffer[base_index],
                                                    mesh_bundle.index_buffer[base_index + 1],
                                                    mesh_bundle.index_buffer[base_index + 2], 0);
            }
            JPH::Shape::ShapeResult shape_result = mesh_shape_settings.Create();

            if(shape_result.IsValid())
            {
                auto [new_it, success] = shape_map.insert({{entry.vertex_offset, lod.base_index}, shape_result.Get()});
                assert(success);
                shape_it = new_it;
            }
            else
            {
                spdlog::error("failed to create collision-shape: {}", shape_result.GetError());
                return CollisionShapeId::nil();
            }
        }

        vierkant::transform_t transform;
        if(!mesh_cmp.library) { transform = entry.transform; }
        auto scale_result = shape_it->second->ScaleShape(type_cast(transform.scale));

        if(scale_result.IsValid())
        {
            compound_shape_settings.AddShape(type_cast(transform.translation), type_cast(transform.rotation),
                                             scale_result.Get());
        }
    }

    JPH::Shape::ShapeResult shape_result = compound_shape_settings.Create();
    if(shape_result.IsValid())
    {
        vierkant::CollisionShapeId new_id;
        m_engine->jolt.shapes[new_id] = shape_result.Get();
        return new_id;
    }
    return CollisionShapeId::nil();
}

CollisionShapeId PhysicsContext::create_convex_collision_shape(const collision::mesh_t &mesh_cmp,
                                                               const glm::vec3 &scale)
{
    if(!mesh_provider || !mesh_cmp.mesh_id) { return CollisionShapeId::nil(); }
    auto mesh_asset = mesh_provider(mesh_cmp.mesh_id);
    if(!mesh_asset || !mesh_asset->bundle) { return CollisionShapeId::nil(); }

    JPH::StaticCompoundShapeSettings compound_shape_settings;
    const auto &mesh_bundle = *mesh_asset->bundle;

    // avoid duplicates
    std::map<std::tuple<uint32_t, uint32_t>, JPH::Ref<JPH::Shape>> shape_map;

    // entry_index

    for(uint32_t i = 0; i < mesh_bundle.entries.size(); ++i)
    {
        const auto &entry = mesh_bundle.entries[i];
        assert(!entry.lods.empty());
        if(entry.lods.empty()) { continue; }
        if(mesh_cmp.entry_indices && !mesh_cmp.entry_indices->contains(i)) { continue; }

        const auto &lod = entry.lods[std::min<uint32_t>(mesh_cmp.lod_bias, entry.lods.size() - 1)];

        auto shape_it = shape_map.find({entry.vertex_offset, lod.base_index});
        if(shape_it == shape_map.end())
        {
            JPH::Array<JPH::Vec3> points(lod.num_indices);

            auto data = mesh_bundle.vertex_buffer.data() + entry.vertex_offset * mesh_bundle.vertex_stride;
            auto indices = mesh_bundle.index_buffer.data() + lod.base_index;
            for(uint32_t idx = 0; idx < lod.num_indices; ++idx)
            {
                auto v = *reinterpret_cast<const glm::vec3 *>(data + indices[idx] * mesh_bundle.vertex_stride) * scale;
                points[idx] = {v.x, v.y, v.z};
            }

            JPH::ConvexHullShapeSettings hull_shape_settings(points);
            JPH::Shape::ShapeResult shape_result = hull_shape_settings.Create();

            if(shape_result.IsValid())
            {
                auto [new_it, success] = shape_map.insert({{entry.vertex_offset, lod.base_index}, shape_result.Get()});
                assert(success);
                shape_it = new_it;
            }
        }

        vierkant::transform_t transform;
        if(!mesh_cmp.library) { transform = entry.transform; }
        auto scale_result = shape_it->second->ScaleShape(type_cast(transform.scale));

        if(scale_result.IsValid())
        {
            compound_shape_settings.AddShape(type_cast(transform.translation), type_cast(transform.rotation),
                                             scale_result.Get());
        }
    }
    JPH::Shape::ShapeResult shape_result = compound_shape_settings.Create();
    if(shape_result.IsValid())
    {
        vierkant::CollisionShapeId new_id;
        m_engine->jolt.shapes[new_id] = shape_result.Get();
        return new_id;
    }
    return CollisionShapeId::nil();
}

bool PhysicsContext::add_object(uint32_t objectId, const vierkant::transform_t &transform,
                                const vierkant::physics_component_t &cmp)
{
    // avoid duplicates
    remove_body(objectId, cmp);

    auto shape_id = create_collision_shape(cmp.shape);

    if(shape_id)
    {
        const auto &shape = m_engine->jolt.shapes.at(shape_id);
        auto &body_interface = m_engine->jolt.physics_system.GetBodyInterface();

        float mass = cmp.mass;
        if(auto mesh_shape = std::get_if<collision::mesh_t>(&cmp.shape))
        {
            // no mass for static triangle-shapes, explodes otherwise
            if(!mesh_shape->convex_hull) { mass = 0.f; }
        }

        bool is_static = mass <= 0.f || cmp.sensor;
        auto layer = is_static ? Layers::NON_MOVING : Layers::MOVING;
        auto motion_type = is_static ? JPH::EMotionType::Static
                                     : (cmp.kinematic ? JPH::EMotionType::Kinematic : JPH::EMotionType::Dynamic);

        glm::vec3 scale = cmp.shape_transform ? transform.scale * cmp.shape_transform->scale : transform.scale;
        auto shape_result = shape->ScaleShape(type_cast(scale));
        if(cmp.shape_transform && shape_result.IsValid())
        {
            JPH::RotatedTranslatedShapeSettings rotate_settings(type_cast(cmp.shape_transform->translation),
                                                                type_cast(cmp.shape_transform->rotation),
                                                                shape_result.Get());
            shape_result = rotate_settings.Create();
        }

        if(shape_result.IsValid())
        {
            auto body_create_info = JPH::BodyCreationSettings(shape_result.Get(), type_cast(transform.translation),
                                                              type_cast(transform.rotation), motion_type, layer);

            auto mass_properties = body_create_info.GetMassProperties();
            mass_properties.ScaleToMass(mass);
            body_create_info.mMassPropertiesOverride = mass_properties;
            body_create_info.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;

            body_create_info.mIsSensor = cmp.sensor;
            body_create_info.mFriction = cmp.friction;
            body_create_info.mRestitution = cmp.restitution;
            body_create_info.mLinearDamping = cmp.linear_damping;
            body_create_info.mAngularDamping = cmp.angular_damping;
            body_create_info.mMotionQuality = JPH::EMotionQuality::LinearCast;

            // a kinematic body would drift with it, between the per-frame set_transform calls
            if(motion_type == JPH::EMotionType::Dynamic)
            {
                body_create_info.mLinearVelocity = type_cast(cmp.linear_velocity);
                body_create_info.mAngularVelocity = type_cast(cmp.angular_velocity);
            }

            {
                std::unique_lock lock(m_engine->jolt.mutex);
                JPH::BodyID jolt_bodyId =
                        cmp.character
                                ? m_engine->jolt.create_character(objectId, transform, cmp, mass, shape_result.Get())
                                : body_interface.CreateAndAddBody(body_create_info, JPH::EActivation::Activate);
                body_interface.SetUserData(jolt_bodyId, objectId);
                m_engine->jolt.body_id_map[objectId] = jolt_bodyId;
                spdlog::trace("PhysicsContext::add_object: obj: {} / body {}", objectId, jolt_bodyId.GetIndex());
                return !jolt_bodyId.IsInvalid();
            }
        }
    }
    return false;
}

void PhysicsContext::remove_object(uint32_t objectId, const vierkant::physics_component_t &cmp)
{
    remove_body(objectId, cmp);
    m_engine->jolt.end_contacts(objectId);

    std::unique_lock lock(m_engine->jolt.callback_mutex);
    m_engine->jolt.callback_map.erase(objectId);
}

void PhysicsContext::remove_body(uint32_t objectId, const vierkant::physics_component_t &cmp)
{
    // remove constraints
    remove_constraints(objectId);

    std::unique_lock lock(m_engine->jolt.mutex);
    if(const auto it = m_engine->jolt.body_id_map.find(objectId); it != m_engine->jolt.body_id_map.end())
    {
        spdlog::trace("PhysicsContext::remove_body: obj: {} / body {}", objectId, it->second.GetIndex());
        auto &body_interface = m_engine->jolt.physics_system.GetBodyInterface();

        // characters own their body, its destruction is handled by JPH::Character's destructor
        if(auto character_it = m_engine->jolt.characters.find(objectId);
           character_it != m_engine->jolt.characters.end())
        {
            character_it->second->RemoveFromPhysicsSystem();
            m_engine->jolt.characters.erase(character_it);
        }
        else
        {
            body_interface.RemoveBody(it->second);
            body_interface.DestroyBody(it->second);
        }

        m_engine->jolt.body_id_map.erase(it);

        // check if shape shall be removed too
        auto shape_it = m_engine->jolt.shape_ids.find(cmp.shape);
        if(shape_it != m_engine->jolt.shape_ids.end())
        {
            auto &[shape_id, count] = shape_it->second;
            if(!--count)
            {
                m_engine->jolt.shapes.erase(shape_id);
                m_engine->jolt.shape_ids.erase(shape_it);
            }
        }
    }
}

bool PhysicsContext::contains(uint32_t objectId) const { return m_engine->jolt.body_id_map.contains(objectId); }

void PhysicsContext::read_character_state(uint32_t objectId, vierkant::character_t &character) const
{
    const auto it = m_engine->jolt.characters.find(objectId);
    if(it == m_engine->jolt.characters.end()) { return; }

    character.ground_normal = type_cast(it->second->GetGroundNormal());

    switch(it->second->GetGroundState())
    {
        case JPH::CharacterBase::EGroundState::OnGround: character.ground_state = GroundState::OnGround; break;
        case JPH::CharacterBase::EGroundState::OnSteepGround:
            character.ground_state = GroundState::OnSteepGround;
            break;
        case JPH::CharacterBase::EGroundState::NotSupported: character.ground_state = GroundState::NotSupported; break;
        case JPH::CharacterBase::EGroundState::InAir: character.ground_state = GroundState::InAir; break;
    }
}

vierkant::PhysicsContext::BodyInterface &PhysicsContext::body_interface() { return *m_engine->jolt.body_system; }

PhysicsContext::debug_draw_result_t PhysicsContext::debug_render() const
{
    m_engine->jolt.debug_render->clear();

    JPH::BodyManager::DrawSettings ds;
    ds.mDrawVelocity = true;
    m_engine->jolt.physics_system.DrawBodies(ds, m_engine->jolt.debug_render.get());
    m_engine->jolt.physics_system.DrawConstraints(m_engine->jolt.debug_render.get());
    m_engine->jolt.physics_system.DrawConstraintLimits(m_engine->jolt.debug_render.get());
    m_engine->jolt.physics_system.DrawConstraintReferenceFrame(m_engine->jolt.debug_render.get());
    return {m_engine->jolt.debug_render->line_geometry, m_engine->jolt.debug_render->aabbs,
            m_engine->jolt.debug_render->colors, m_engine->jolt.debug_render->triangle_meshes};
}

bool PhysicsContext::add_constraints(uint32_t objectId, const vierkant::constraint_component_t &constraint_cmp,
                                     const resolve_fn_t &resolve)
{
    carry_path_bodies(objectId);

    // search existing constraints
    remove_constraints(objectId);

    vierkant::ConstraintId constraint_id = vierkant::ConstraintId::nil();
    std::unique_lock lock(m_engine->jolt.mutex);

    for(const auto &constraint: constraint_cmp.body_constraints)
    {
        // 0 for an unknown object, or one without a body
        auto body_object = [this, &resolve](const vierkant::ObjectId &id) -> uint32_t {
            auto obj_id = id ? resolve(id) : std::nullopt;
            return obj_id && m_engine->jolt.body_id_map.contains(*obj_id) ? *obj_id : 0;
        };
        uint32_t obj_id1 = body_object(constraint.body_id1), obj_id2 = body_object(constraint.body_id2);

        // a path-constraint: body_id1 slides along the path of a path-object, which needs no body
        if(const auto *path = std::get_if<constraint::path_t>(&constraint.constraint))
        {
            obj_id2 = path->path ? resolve(path->path).value_or(0) : 0;

            // a path on the sliding object itself would constrain a body to itself
            if(!obj_id1 || !obj_id2 || obj_id1 == obj_id2) { continue; }
        }

        if(obj_id1 || obj_id2)
        {
            constraint_id = create_constraint(constraint.constraint, obj_id1, obj_id2);

            if(constraint_id)
            {
                auto new_constraint = m_engine->jolt.constraints.at(constraint_id);
                m_engine->jolt.physics_system.AddConstraint(new_constraint);

                if(obj_id1) { m_engine->jolt.constraint_id_map[obj_id1].insert(constraint_id); }
                if(obj_id2) { m_engine->jolt.constraint_dependencies[obj_id2].insert(obj_id1); }

                if(std::holds_alternative<constraint::path_t>(constraint.constraint))
                {
                    m_engine->jolt.path_constraints[constraint_id] = {
                            objectId, obj_id2, !m_engine->jolt.body_id_map.contains(obj_id2), *path_provider(obj_id2)};
                }
            }
        }
    }
    body_interface().activate(objectId);
    return constraint_id != vierkant::ConstraintId::nil();
}

void PhysicsContext::remove_constraints(uint32_t object_id)
{
    std::unique_lock lock(m_engine->jolt.mutex);
    if(auto dependency_it = m_engine->jolt.constraint_dependencies.find(object_id);
       dependency_it != m_engine->jolt.constraint_dependencies.end())
    {
        for(uint32_t obj_id: dependency_it->second) { m_engine->jolt.dirty_contraint_objects.insert(obj_id); }
        m_engine->jolt.constraint_dependencies.erase(dependency_it);
    }

    if(auto constraint_id_it = m_engine->jolt.constraint_id_map.find(object_id);
       constraint_id_it != m_engine->jolt.constraint_id_map.end())
    {
        const auto &constraint_id_set = constraint_id_it->second;
        for(const auto &constraint_id: constraint_id_set)
        {
            auto constraint_it = m_engine->jolt.constraints.find(constraint_id);
            if(constraint_it != m_engine->jolt.constraints.end())
            {
                m_engine->jolt.physics_system.RemoveConstraint(constraint_it->second);
                m_engine->jolt.constraints.erase(constraint_it);
                m_engine->jolt.path_constraints.erase(constraint_id);
            }
        }
        m_engine->jolt.constraint_id_map.erase(constraint_id_it);
    }
}

void PhysicsContext::set_gravity(const glm::vec3 &g) { m_engine->jolt.physics_system.SetGravity(type_cast(g)); }

glm::vec3 PhysicsContext::gravity() const { return type_cast(m_engine->jolt.physics_system.GetGravity()); }

CollisionShapeId PhysicsContext::create_collision_shape(const vierkant::collision::shape_t &shape)
{
    auto it = m_engine->jolt.shape_ids.find(shape);
    if(it != m_engine->jolt.shape_ids.end())
    {
        auto &[found_id, count] = it->second;

        if(m_engine->jolt.shapes.contains(found_id))
        {
            // increment usage count
            count++;
            return found_id;
        }
        return CollisionShapeId::nil();
    }

    constexpr float convex_radius_ratio = 0.05f;

    auto shape_id = std::visit(
            [this](auto &&s) -> CollisionShapeId {
                using T = std::decay_t<decltype(s)>;

                if constexpr(std::is_same_v<T, CollisionShapeId>)
                {
                    if(m_engine->jolt.shapes.contains(s)) { return s; }
                    return vierkant::CollisionShapeId::nil();
                }
                if constexpr(std::is_same_v<T, collision::none_t>) { return vierkant::CollisionShapeId::nil(); }

                vierkant::CollisionShapeId new_id = CollisionShapeId::nil();

                if constexpr(std::is_same_v<T, collision::plane_t>)
                {
                    new_id = {};
                    m_engine->jolt.shapes[new_id] =
                            new JPH::PlaneShape(JPH::Plane(type_cast(s.coefficients)), nullptr, s.half_extent);
                }
                else if constexpr(std::is_same_v<T, collision::box_t>)
                {
                    new_id = {};
                    float convex_radius = convex_radius_ratio *
                                          std::min(std::min(s.half_extents.x, s.half_extents.y), s.half_extents.z);
                    m_engine->jolt.shapes[new_id] = new JPH::BoxShape(type_cast(s.half_extents), convex_radius);
                }
                else if constexpr(std::is_same_v<T, collision::sphere_t>)
                {
                    new_id = {};
                    m_engine->jolt.shapes[new_id] = new JPH::SphereShape(s.radius);
                }
                else if constexpr(std::is_same_v<T, collision::cylinder_t>)
                {
                    new_id = {};
                    float convex_radius = convex_radius_ratio * s.radius;
                    m_engine->jolt.shapes[new_id] = new JPH::CylinderShape(s.height / 2.f, s.radius, convex_radius);
                }
                else if constexpr(std::is_same_v<T, collision::capsule_t>)
                {
                    new_id = {};
                    m_engine->jolt.shapes[new_id] = new JPH::CapsuleShape(s.height / 2.f, s.radius);
                }
                else if constexpr(std::is_same_v<T, collision::mesh_t>)
                {
                    if(mesh_provider)
                    {
                        new_id = s.convex_hull ? create_convex_collision_shape(s) : create_collision_shape(s);
                    }
                }
                if(new_id) { m_engine->jolt.shape_ids[s] = {new_id, 1}; }
                return new_id;
            },
            shape);
    return shape_id;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

vierkant::ConstraintId PhysicsContext::create_constraint(const constraint::constraint_t &constraint, uint32_t objectId1,
                                                         uint32_t objectId2)
{
    auto convert_spring_settings = [](const constraint::spring_settings_t &s) -> JPH::SpringSettings {
        JPH::SpringSettings ret;
        ret.mMode = s.mode == constraint::SpringMode::FrequencyAndDamping ? JPH::ESpringMode::FrequencyAndDamping
                                                                          : JPH::ESpringMode::StiffnessAndDamping;
        ret.mDamping = s.damping;
        ret.mFrequency = s.frequency_or_stiffness;
        return ret;
    };

    auto convert_motor_settings = [convert_spring_settings](const constraint::motor_t &m) -> JPH::MotorSettings {
        JPH::MotorSettings ret;
        ret.mSpringSettings = convert_spring_settings(m.spring_settings);
        ret.mMinForceLimit = m.min_force_limit;
        ret.mMaxForceLimit = m.max_force_limit;
        ret.mMinTorqueLimit = m.min_torque_limit;
        ret.mMaxTorqueLimit = m.max_torque_limit;
        return ret;
    };

    auto motor_state = [](constraint::MotorState state) -> JPH::EMotorState {
        switch(state)
        {
            case constraint::MotorState::Velocity: return JPH::EMotorState::Velocity;
            case constraint::MotorState::Position: return JPH::EMotorState::Position;
            default:
            case constraint::MotorState::Off: return JPH::EMotorState::Off;
        }
    };

    auto correct_axis = [](const glm::vec3 &axis_in) -> glm::vec3 {
        constexpr float eps = 1.e-5f;
        float len2 = glm::length2(axis_in);
        return len2 < eps ? glm::vec3(1.f, 0.f, 0.f) : axis_in / sqrtf(len2);
    };

    auto constraint_id = std::visit(
            [this, convert_spring_settings, convert_motor_settings, motor_state, correct_axis, objectId1,
             objectId2](auto &&c) -> ConstraintId {
                using T = std::decay_t<decltype(c)>;

                if constexpr(std::is_same_v<T, constraint::none_t>) { return ConstraintId::nil(); }

                if constexpr(std::is_same_v<T, ConstraintId>)
                {
                    if(m_engine->jolt.constraints.contains(c)) { return c; }
                }

                vierkant::ConstraintId new_id;
                JPH::Constraint *new_constraint = nullptr;

                // resolve body-ids
                JPH::BodyID body1;
                JPH::BodyID body2;
                auto body_it1 = m_engine->jolt.body_id_map.find(objectId1);
                auto body_it2 = m_engine->jolt.body_id_map.find(objectId2);

                if(body_it1 != m_engine->jolt.body_id_map.end()) { body1 = body_it1->second; }
                if(body_it2 != m_engine->jolt.body_id_map.end()) { body2 = body_it2->second; }

                if constexpr(std::is_same_v<T, constraint::point_t>)
                {
                    JPH::PointConstraintSettings settings;
                    settings.mSpace = c.space == constraint::ConstraintSpace::World
                                              ? JPH::EConstraintSpace::WorldSpace
                                              : JPH::EConstraintSpace::LocalToBodyCOM;

                    settings.mPoint1 = type_cast(c.point1);
                    settings.mPoint2 = type_cast(c.point2);
                    new_constraint =
                            m_engine->jolt.physics_system.GetBodyInterface().CreateConstraint(&settings, body1, body2);
                }

                if constexpr(std::is_same_v<T, constraint::distance_t>)
                {
                    JPH::DistanceConstraintSettings settings;
                    settings.mSpace = c.space == constraint::ConstraintSpace::World
                                              ? JPH::EConstraintSpace::WorldSpace
                                              : JPH::EConstraintSpace::LocalToBodyCOM;

                    settings.mPoint1 = type_cast(c.point1);
                    settings.mPoint2 = type_cast(c.point2);
                    settings.mMinDistance = c.min_distance;
                    settings.mMaxDistance = c.max_distance;
                    settings.mLimitsSpringSettings = convert_spring_settings(c.spring_settings);

                    new_constraint =
                            m_engine->jolt.physics_system.GetBodyInterface().CreateConstraint(&settings, body1, body2);
                }

                if constexpr(std::is_same_v<T, constraint::slider_t>)
                {
                    JPH::SliderConstraintSettings settings;
                    settings.mSpace = c.space == constraint::ConstraintSpace::World
                                              ? JPH::EConstraintSpace::WorldSpace
                                              : JPH::EConstraintSpace::LocalToBodyCOM;

                    settings.mAutoDetectPoint = c.auto_detect_point;

                    // use local_frame to derive normal
                    glm::vec3 slider_axis = correct_axis(c.slider_axis1);
                    glm::vec3 slider_normal = local_frame(slider_axis)[0];

                    settings.mPoint1 = type_cast(c.point1);
                    settings.mSliderAxis1 = type_cast(slider_axis);
                    settings.mNormalAxis1 = type_cast(slider_normal);

                    // use local_frame to derive normal
                    slider_axis = correct_axis(c.slider_axis2);
                    slider_normal = local_frame(slider_axis)[0];

                    settings.mPoint2 = type_cast(c.point2);
                    settings.mSliderAxis2 = type_cast(correct_axis(slider_axis));
                    settings.mNormalAxis2 = type_cast(correct_axis(slider_normal));

                    settings.mLimitsMin = std::min(c.limits_min, 0.f);
                    settings.mLimitsMax = std::max(c.limits_max, 0.f);
                    settings.mLimitsSpringSettings = convert_spring_settings(c.limits_spring_settings);

                    settings.mMotorSettings = convert_motor_settings(c.motor);

                    new_constraint =
                            m_engine->jolt.physics_system.GetBodyInterface().CreateConstraint(&settings, body1, body2);

                    if(auto *slider_constraint = dynamic_cast<JPH::SliderConstraint *>(new_constraint))
                    {
                        slider_constraint->SetMotorState(motor_state(c.motor.state));
                        slider_constraint->SetTargetVelocity(c.motor.target_velocity);
                        slider_constraint->SetTargetPosition(c.motor.target_position);
                    }
                }

                if constexpr(std::is_same_v<T, constraint::hinge_t>)
                {
                    JPH::HingeConstraintSettings settings;
                    settings.mSpace = c.space == constraint::ConstraintSpace::World
                                              ? JPH::EConstraintSpace::WorldSpace
                                              : JPH::EConstraintSpace::LocalToBodyCOM;

                    // use local_frame to derive normal1
                    glm::vec3 hinge_axis = correct_axis(c.hinge_axis1);
                    glm::vec3 hinge_normal = local_frame(hinge_axis)[0];

                    settings.mPoint1 = type_cast(c.point1);
                    settings.mHingeAxis1 = type_cast(hinge_axis);
                    settings.mNormalAxis1 = type_cast(hinge_normal);

                    // use local_frame to derive normal2
                    hinge_axis = correct_axis(c.hinge_axis2);
                    hinge_normal = local_frame(hinge_axis)[0];

                    settings.mPoint2 = type_cast(c.point2);
                    settings.mHingeAxis2 = type_cast(hinge_axis);
                    settings.mNormalAxis2 = type_cast(hinge_normal);

                    settings.mLimitsMin = std::min(c.limits_min, 0.f);
                    settings.mLimitsMax = std::max(c.limits_max, 0.f);
                    settings.mLimitsSpringSettings = convert_spring_settings(c.limits_spring_settings);
                    settings.mMaxFrictionTorque = c.max_friction_torque;

                    settings.mMotorSettings = convert_motor_settings(c.motor);

                    new_constraint =
                            m_engine->jolt.physics_system.GetBodyInterface().CreateConstraint(&settings, body1, body2);

                    if(auto *hinge_constraint = dynamic_cast<JPH::HingeConstraint *>(new_constraint))
                    {
                        hinge_constraint->SetMotorState(motor_state(c.motor.state));
                        hinge_constraint->SetTargetAngularVelocity(c.motor.target_velocity);
                        hinge_constraint->SetTargetAngle(c.motor.target_position);
                    }
                }

                if constexpr(std::is_same_v<T, constraint::gear_t>)
                {
                    JPH::GearConstraintSettings settings;
                    settings.mSpace = c.space == constraint::ConstraintSpace::World
                                              ? JPH::EConstraintSpace::WorldSpace
                                              : JPH::EConstraintSpace::LocalToBodyCOM;

                    settings.mHingeAxis1 = type_cast(correct_axis(c.hinge_axis1));
                    settings.mHingeAxis2 = type_cast(correct_axis(c.hinge_axis2));

                    // prevent negative or zero ratios
                    settings.mRatio = std::max(c.ratio, 0.001f);
                    new_constraint =
                            m_engine->jolt.physics_system.GetBodyInterface().CreateConstraint(&settings, body1, body2);
                }

                if constexpr(std::is_same_v<T, constraint::swing_twist_t>)
                {
                    JPH::SwingTwistConstraintSettings settings;
                    settings.mSpace = c.space == constraint::ConstraintSpace::World
                                              ? JPH::EConstraintSpace::WorldSpace
                                              : JPH::EConstraintSpace::LocalToBodyCOM;

                    // use local_frame to derive planes
                    auto twist_axis1 = correct_axis(c.twist_axis1);
                    auto twist_plane1 = local_frame(twist_axis1)[0];

                    settings.mPosition1 = type_cast(c.position1);
                    settings.mTwistAxis1 = type_cast(twist_axis1);
                    settings.mPlaneAxis1 = type_cast(twist_plane1);

                    auto twist_axis2 = correct_axis(c.twist_axis2);
                    auto twist_plane2 = local_frame(twist_axis2)[0];

                    settings.mPosition2 = type_cast(c.position2);
                    settings.mTwistAxis2 = type_cast(twist_axis2);
                    settings.mPlaneAxis2 = type_cast(twist_plane2);

                    // prevent negative or zero ratios
                    settings.mSwingType = c.swing_type == constraint::SwingType::Cone ? JPH::ESwingType::Cone
                                                                                      : JPH::ESwingType::Pyramid;

                    settings.mNormalHalfConeAngle = c.normal_half_cone_angle;
                    settings.mPlaneHalfConeAngle = c.plane_half_cone_angle;
                    settings.mTwistMinAngle = c.twist_min_angle;
                    settings.mTwistMaxAngle = c.twist_max_angle;
                    settings.mMaxFrictionTorque = c.max_friction_torque;

                    settings.mSwingMotorSettings = convert_motor_settings(c.swing_motor);
                    settings.mTwistMotorSettings = convert_motor_settings(c.twist_motor);

                    new_constraint =
                            m_engine->jolt.physics_system.GetBodyInterface().CreateConstraint(&settings, body1, body2);
                }

                if constexpr(std::is_same_v<T, constraint::cone_t>)
                {
                    JPH::ConeConstraintSettings settings;
                    settings.mSpace = c.space == constraint::ConstraintSpace::World
                                              ? JPH::EConstraintSpace::WorldSpace
                                              : JPH::EConstraintSpace::LocalToBodyCOM;

                    settings.mPoint1 = type_cast(c.point1);
                    settings.mTwistAxis1 = type_cast(correct_axis(c.twist_axis1));
                    settings.mPoint2 = type_cast(c.point2);
                    settings.mTwistAxis2 = type_cast(correct_axis(c.twist_axis2));
                    settings.mHalfConeAngle = c.half_cone_angle;

                    new_constraint =
                            m_engine->jolt.physics_system.GetBodyInterface().CreateConstraint(&settings, body1, body2);
                }

                if constexpr(std::is_same_v<T, constraint::path_t>)
                {
                    // objectId1 slides along the path of objectId2. in jolt the path belongs to body 1,
                    // so the bodies swap: the body of the path-object, or the world, and then the sliding body
                    auto path_object = path_provider ? path_provider(objectId2) : std::nullopt;
                    if(!path_object || body1.IsInvalid()) { return ConstraintId::nil(); }
                    auto baked = bake_path(*path_object);

                    // jolt needs a tangent
                    if(vierkant::curve_length(baked) <= 0.f) { return ConstraintId::nil(); }

                    // path relative to the body it is fixed to. the world is at the origin
                    auto &body_interface = m_engine->jolt.physics_system.GetBodyInterface();
                    const JPH::Mat44 path_to_world = path_pose(path_object->transform);
                    const JPH::Mat44 path_to_body =
                            body2.IsInvalid() ? path_to_world
                                              : body_interface.GetWorldTransform(body2).InversedRotationTranslation() *
                                                        path_to_world;

                    // the body moves onto the path with its point: to the closest point of the path
                    const JPH::Vec3 point = body_interface.GetCenterOfMassTransform(body1) * type_cast(c.point);
                    const float fraction = vierkant::closest_distance(
                            baked, type_cast(path_to_world.InversedRotationTranslation() * point));
                    const JPH::Vec3 on_path =
                            path_to_world * type_cast(vierkant::sample_curve(baked, fraction).position);
                    body_interface.SetPosition(body1, body_interface.GetPosition(body1) + on_path - point,
                                               JPH::EActivation::Activate);

                    JPH::PathConstraintSettings settings;
                    settings.mPath = new vierkant::CurvePath(std::move(baked));
                    settings.mPathPosition = path_to_body.GetTranslation();
                    settings.mPathRotation = path_to_body.GetQuaternion();
                    settings.mPathFraction = fraction;
                    settings.mMaxFrictionForce = c.max_friction_force;
                    settings.mPositionMotorSettings = convert_motor_settings(c.motor);
                    settings.mRotationConstraintType = static_cast<JPH::EPathRotationConstraintType>(c.rotation);
                    new_constraint = body_interface.CreateConstraint(&settings, body2, body1);

                    if(auto *path_constraint = dynamic_cast<JPH::PathConstraint *>(new_constraint))
                    {
                        path_constraint->SetPositionMotorState(motor_state(c.motor.state));
                        path_constraint->SetTargetVelocity(c.motor.target_velocity);
                        path_constraint->SetTargetPathFraction(c.motor.target_position);
                    }
                }

                if(new_constraint) { m_engine->jolt.constraints[new_id] = new_constraint; }
                return new_id;
            },
            constraint);
    return constraint_id;
}

std::unordered_set<uint32_t> PhysicsContext::dirty_contraint_objects()
{
    // path-constraints whose path has changed
    std::unique_lock lock(m_engine->jolt.mutex);
    for(const auto &[constraint_id, record]: m_engine->jolt.path_constraints)
    {
        if(record.changed(path_provider ? path_provider(record.path_object) : std::nullopt))
        {
            m_engine->jolt.dirty_contraint_objects.insert(record.owner);
        }
    }
    return std::move(m_engine->jolt.dirty_contraint_objects);
}

void PhysicsContext::carry_path_bodies(uint32_t objectId)
{
    std::unique_lock lock(m_engine->jolt.mutex);
    auto &body_interface = m_engine->jolt.physics_system.GetBodyInterface();

    for(const auto &[constraint_id, record]: m_engine->jolt.path_constraints)
    {
        if(record.owner != objectId) { continue; }
        auto current = path_provider ? path_provider(record.path_object) : std::nullopt;
        if(!current || !record.changed(current)) { continue; }

        const vierkant::CurvePath new_path(bake_path(*current));
        if(new_path.GetPathMaxFraction() <= 0.f) { continue; }

        // the body keeps its distance along the path, and its offset to the path-frame there
        const auto *path_constraint =
                static_cast<const JPH::PathConstraint *>(m_engine->jolt.constraints.at(constraint_id).GetPtr());
        const float fraction = path_constraint->GetPathFraction();
        const JPH::Mat44 old_frame = path_constraint->GetBody1()->GetCenterOfMassTransform() *
                                     path_constraint->GetConstraintToBody1Matrix() *
                                     path_frame(*path_constraint->GetPath(), fraction);
        const JPH::Mat44 new_frame =
                path_pose(current->transform) * path_frame(new_path, std::min(fraction, new_path.GetPathMaxFraction()));

        const JPH::BodyID body = path_constraint->GetBody2()->GetID();
        const JPH::Mat44 moved =
                new_frame * old_frame.InversedRotationTranslation() * body_interface.GetWorldTransform(body);
        body_interface.SetPositionAndRotation(body, moved.GetTranslation(), moved.GetQuaternion().Normalized(),
                                              JPH::EActivation::Activate);
    }
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

void PhysicsContext::set_threadpool(crocore::ThreadPool &pool)
{
    m_engine->jolt.job_system =
            std::make_unique<JoltJobSystem>(JoltContext::max_physics_jobs, JoltContext::max_physics_barriers, pool);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

void PhysicsContext::set_callbacks(uint32_t objectId, const PhysicsContext::callbacks_t &callbacks)
{
    std::unique_lock lock(m_engine->jolt.callback_mutex);
    m_engine->jolt.callback_map[objectId] = callbacks;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

void PhysicsContext::dispatch_contacts()
{
    std::vector<JoltContext::contact_event_t> events;
    {
        std::unique_lock lock(m_engine->jolt.contact_mutex);
        events.swap(m_engine->jolt.contact_events);
    }

    // look up and copy for each call: a callback might change callbacks, remove objects or clear the scene
    auto notify = [this](uint32_t object_id, uint32_t other_id, bool begin) {
        callbacks_t::contact_cb_t callback;
        {
            std::shared_lock lock(m_engine->jolt.callback_mutex);
            const auto it = m_engine->jolt.callback_map.find(object_id);
            if(it == m_engine->jolt.callback_map.end()) { return; }
            callback = begin ? it->second.contact_begin : it->second.contact_end;
        }
        if(callback) { callback(object_id, other_id); }
    };

    for(const auto &event: events)
    {
        notify(event.object_id1, event.object_id2, event.begin);
        notify(event.object_id2, event.object_id1, event.begin);
    }
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

std::optional<physics_hit_t> PhysicsContext::cast_ray(const vierkant::Ray &ray, float max_distance,
                                                      const physics_query_t &query) const
{
    const auto &physics_system = m_engine->jolt.physics_system;
    const JPH::RRayCast ray_cast(type_cast(ray.origin), type_cast(ray.direction * max_distance));
    JPH::ClosestHitCollisionCollector<JPH::CastRayCollector> collector;
    physics_system.GetNarrowPhaseQuery().CastRay(ray_cast, {}, collector, {}, {}, QueryBodyFilter(query));
    if(!collector.HadHit()) { return {}; }

    const JPH::BodyLockRead lock(physics_system.GetBodyLockInterface(), collector.mHit.mBodyID);
    if(!lock.Succeeded()) { return {}; }
    const auto &body = lock.GetBody();
    const JPH::RVec3 position = ray_cast.GetPointOnRay(collector.mHit.mFraction);
    return physics_hit_t{.object_id = static_cast<uint32_t>(body.GetUserData()),
                         .position = type_cast(position),
                         .normal = type_cast(body.GetWorldSpaceSurfaceNormal(collector.mHit.mSubShapeID2, position)),
                         .distance = collector.mHit.mFraction * max_distance};
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

std::optional<physics_hit_t> PhysicsContext::cast_sphere(const vierkant::Ray &ray, float radius, float max_distance,
                                                         const physics_query_t &query) const
{
    const auto &physics_system = m_engine->jolt.physics_system;
    JPH::SphereShape sphere(radius);
    sphere.SetEmbedded();

    const JPH::RShapeCast shape_cast(&sphere, JPH::Vec3::sReplicate(1.f),
                                     JPH::RMat44::sTranslation(type_cast(ray.origin)),
                                     type_cast(ray.direction * max_distance));
    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
    physics_system.GetNarrowPhaseQuery().CastShape(shape_cast, {}, JPH::RVec3::sZero(), collector, {}, {},
                                                   QueryBodyFilter(query));
    if(!collector.HadHit()) { return {}; }

    const auto &hit = collector.mHit;
    return physics_hit_t{.object_id =
                                 static_cast<uint32_t>(physics_system.GetBodyInterface().GetUserData(hit.mBodyID2)),
                         .position = type_cast(hit.mContactPointOn2),
                         .normal = type_cast(-hit.mPenetrationAxis.NormalizedOr(-JPH::Vec3::sAxisY())),
                         .distance = hit.mFraction * max_distance};
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

std::vector<uint32_t> PhysicsContext::overlap_sphere(const vierkant::Sphere &sphere, const physics_query_t &query) const
{
    JPH::SphereShape shape(sphere.radius);
    shape.SetEmbedded();

    // touching a triangle counts from both sides
    JPH::CollideShapeSettings settings;
    settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;

    ObjectIdCollector collector;
    m_engine->jolt.physics_system.GetNarrowPhaseQuery().CollideShape(
            &shape, JPH::Vec3::sReplicate(1.f), JPH::RMat44::sTranslation(type_cast(sphere.center)), settings,
            JPH::RVec3::sZero(), collector, {}, {}, QueryBodyFilter(query));
    return std::move(collector.object_ids);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

std::vector<vierkant::Object3DPtr> clone_objects(vierkant::ObjectStore &object_store,
                                                 const std::set<vierkant::Object3DPtr> &objects,
                                                 const std::optional<std::string> &instance_seed)
{
    // derive a new object-id for a clone. with an instance-seed the result is deterministic
    // (stable across reloads), so persisted references into sub-scenes keep resolving;
    // without a seed a fresh random id is used (a genuinely new object, e.g. copy/paste).
    // the mapping is kept, to remap references in the 2nd pass
    std::unordered_map<vierkant::ObjectId, vierkant::ObjectId> object_id_map;
    auto make_object_id = [&instance_seed, &object_id_map](const vierkant::ObjectId &orig) {
        auto ret = instance_seed ? vierkant::ObjectId::from_name(*instance_seed + orig.str())
                                 : vierkant::ObjectId::random();
        object_id_map[orig] = ret;
        return ret;
    };

    auto remap_id = [&object_id_map](vierkant::ObjectId &id) {
        if(auto it = object_id_map.find(id); id && it != object_id_map.end()) { id = it->second; }
    };

    std::vector<vierkant::Object3DPtr> clones;
    clones.reserve(objects.size());

    // 1st pass, generate clones + new object-ids and init map
    for(const auto &obj: objects)
    {
        auto cloned_obj = object_store.clone(obj.get());
        clones.push_back(cloned_obj);

        vierkant::LambdaVisitor visitor;
        visitor.traverse(*cloned_obj, [&make_object_id](auto &obj) -> bool {
            if(auto *phy_cmp_ptr = obj.template get_component_ptr<vierkant::physics_component_t>())
            {
                phy_cmp_ptr->mode = vierkant::physics_component_t::INACTIVE;
            }
            if(auto *id_cmp = obj.template get_component_ptr<vierkant::id_component_t>())
            {
                id_cmp->id = make_object_id(id_cmp->id);
            }
            return true;
        });
    }

    // 2nd pass: adjust object-ids in constraints, look-at targets and followed paths
    for(const auto &cloned_obj: clones)
    {
        vierkant::LambdaVisitor visitor;
        visitor.traverse(*cloned_obj, [&remap_id](auto &obj) -> bool {
            // remap body-ids for constraints
            if(auto *constraint_cmp = obj.template get_component_ptr<vierkant::constraint_component_t>())
            {
                for(auto &body_constraint: constraint_cmp->body_constraints)
                {
                    remap_id(body_constraint.body_id1);
                    remap_id(body_constraint.body_id2);
                    if(auto *path = std::get_if<constraint::path_t>(&body_constraint.constraint))
                    {
                        remap_id(path->path);
                    }
                }
            }

            // a target inside the cloned set follows the clone
            if(auto *look_at_cmp = obj.template get_component_ptr<vierkant::look_at_component_t>())
            {
                remap_id(look_at_cmp->target);
            }
            if(auto *follow_cmp = obj.template get_component_ptr<vierkant::follow_path_component_t>())
            {
                remap_id(follow_cmp->path);
            }
            return true;
        });
    }
    return clones;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

void PhysicsScene::add_object(const Object3DPtr &object)
{
    vierkant::Scene::add_object(object);

    if(object)
    {
        vierkant::LambdaVisitor visitor;
        visitor.traverse(*object, [](auto &obj) -> bool {
            if(auto phy_cmp_ptr = obj.template get_component_ptr<vierkant::physics_component_t>())
            {
                phy_cmp_ptr->mode = vierkant::physics_component_t::INACTIVE;
            }
            return true;
        });
    }
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

void PhysicsScene::remove_object(const Object3DPtr &object)
{
    if(object)
    {
        // remove all children
        vierkant::LambdaVisitor visitor;
        visitor.traverse(*object, [this](const auto &obj) -> bool {
            if(auto *phy_cmp_ptr = obj.template get_component_ptr<vierkant::physics_component_t>())
            {
                m_context.remove_object(obj.id(), *phy_cmp_ptr);
            }
            if(auto *constraint_cmp_ptr = obj.template get_component_ptr<vierkant::constraint_component_t>())
            {
                m_context.remove_constraints(obj.id());
            }
            return true;
        });

        // grow aabb by a factor, wake up other objects there
        constexpr float aabb_grow_factor = 1.2f;
        m_context.body_interface().activate_in_aabb(object->aabb().transform(object->global_transform()) *
                                                    aabb_grow_factor);
    }
    vierkant::Scene::remove_object(object);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

void PhysicsScene::clear()
{
    m_context = vierkant::PhysicsContext(&m_thread_pool);
    Scene::clear();
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

void PhysicsScene::update(double time_delta)
{
    Scene::update(time_delta);

    auto is_movable = [](const vierkant::physics_component_t &cmp) -> bool {
        auto *mesh_shape = std::get_if<collision::mesh_t>(&cmp.shape);
        return cmp.kinematic || cmp.mass == 0.f || cmp.sensor || (mesh_shape && !mesh_shape->convex_hull);
    };

    // jolt owns a simulation-driven body's world translation+rotation, the scene-graph keeps its scale.
    // marking those channels absolute lets the readback below write jolt's pose straight in.
    auto set_simulation_driven = [](vierkant::Object3D *obj, bool simulation_driven) {
        constexpr uint8_t mask = vierkant::transform_component_t::ABSOLUTE_TRANSLATION |
                                 vierkant::transform_component_t::ABSOLUTE_ROTATION;
        const uint8_t space = obj->transform_space();
        const uint8_t next = simulation_driven ? (space | mask) : (space & ~mask);
        if(next == space) { return; }

        // re-interpreting the stored channels would teleport the object, convert instead
        const auto global = obj->global_transform();
        obj->set_transform_space(next);
        obj->set_global_transform(global);
    };

    // editor-layer objects are tool-state, never simulated
    vierkant::SelectVisitor<vierkant::Object3D> visitor(~vierkant::LAYER_EDITOR, false);
    root()->accept(visitor);

    for(auto *obj: visitor.objects)
    {
        auto phys_cmp = obj->get_component_ptr<vierkant::physics_component_t>();
        if(!phys_cmp) { continue; }
        bool obj_enabled = obj->global_enable();

        // before the enabled-check, which would reset the mode of a disabled object
        if(phys_cmp->mode == physics_component_t::REMOVE)
        {
            m_context.remove_object(obj->id(), *phys_cmp);
            obj->remove_component<physics_component_t>();
            set_simulation_driven(obj, false);
            continue;
        }

        if(phys_cmp->mode == physics_component_t::UPDATE)
        {
            if(auto mesh_shape = std::get_if<collision::mesh_t>(&phys_cmp->shape))
            {
                if(auto mesh_cmp = obj->get_component_ptr<vierkant::mesh_component_t>())
                {
                    mesh_shape->mesh_id = mesh_cmp->mesh->id;
                    mesh_shape->entry_indices = mesh_cmp->entry_indices;
                    mesh_shape->library = mesh_cmp->library;
                }
            }

            // a disabled object gets its body once enabled
            if(obj_enabled)
            {
                m_context.add_object(obj->id(), obj->global_transform(), *phys_cmp);

                // check if additional constraints-pass is required
                phys_cmp->mode = obj->has_component<vierkant::constraint_component_t>()
                                         ? physics_component_t::CONSTRAINT_UPDATE
                                         : physics_component_t::ACTIVE;
            }
            else
            {
                phys_cmp->mode = physics_component_t::INACTIVE;
                m_context.remove_body(obj->id(), *phys_cmp);
            }
        }
        else if(obj_enabled && phys_cmp->mode == physics_component_t::INACTIVE)
        {
            m_context.add_object(obj->id(), obj->global_transform(), *phys_cmp);

            // check if additional constraints-pass is required
            phys_cmp->mode = obj->has_component<vierkant::constraint_component_t>()
                                     ? physics_component_t::CONSTRAINT_UPDATE
                                     : physics_component_t::ACTIVE;
        }
        else if(!obj_enabled)
        {
            phys_cmp->mode = physics_component_t::INACTIVE;
            m_context.remove_body(obj->id(), *phys_cmp);
        }

        set_simulation_driven(obj, obj_enabled && !is_movable(*phys_cmp));

        // manually update non-moving/kinematic objects
        if(is_movable(*phys_cmp))
        {
            // object -> physics
            m_context.body_interface().set_transform(obj->id(), obj->global_transform());
        }
    }

    for(const uint32_t obj_id: m_context.dirty_contraint_objects())
    {
        auto *dirty_obj = object_by_id(obj_id);
        if(auto *phys_cmp = dirty_obj->get_component_ptr<vierkant::physics_component_t>())
        {
            phys_cmp->mode = physics_component_t::CONSTRAINT_UPDATE;
        }
    }

    // constraint iteration
    for(auto *obj: visitor.objects)
    {
        auto *phys_cmp = obj->get_component_ptr<vierkant::physics_component_t>();

        if(const auto *constraint_cmp = obj->get_component_ptr<vierkant::constraint_component_t>();
           phys_cmp && constraint_cmp && phys_cmp->mode == physics_component_t::CONSTRAINT_UPDATE)
        {
            phys_cmp->mode = physics_component_t::ACTIVE;
            m_context.add_constraints(obj->id(), *constraint_cmp,
                                      [this](const vierkant::ObjectId &id) -> std::optional<uint32_t> {
                                          auto *target = object_by_id(id);
                                          return target ? std::optional(target->id()) : std::nullopt;
                                      });
        }
    }

    // character-input -> forces. must run before every step, jolt clears accumulated forces after each step
    auto apply_character_forces = [&](float dt) {
        for(auto *obj: visitor.objects)
        {
            auto *phys_cmp = obj->get_component_ptr<vierkant::physics_component_t>();
            if(!phys_cmp || !phys_cmp->character || phys_cmp->mode != physics_component_t::ACTIVE) { continue; }
            auto &character = *phys_cmp->character;

            // yaw-only basis, engine is -z forward. pitch must not tilt the movement
            const glm::vec3 forward(-std::sin(character.yaw), 0.f, -std::cos(character.yaw));
            const glm::vec3 right(std::cos(character.yaw), 0.f, -std::sin(character.yaw));

            // clamp, not normalize: preserves analog fine-control
            glm::vec2 move = character.move;
            if(const float move_length = glm::length(move); move_length > 1.f) { move /= move_length; }
            glm::vec3 v_des = (right * move.x + forward * move.y) * character.max_speed;

            bool on_ground = character.ground_state == GroundState::OnGround;
            float t_accel = on_ground ? character.t_accel_ground : character.t_accel_air;
            float max_accel = on_ground ? character.max_accel_ground : character.max_accel_air;

            glm::vec3 velocity = m_context.body_interface().velocity(obj->id());

            // on ground too steep to walk on the tracker is silent, so gravity slides the character
            // back down. driving it there would let it walk up walls.
            if(character.ground_state != GroundState::OnSteepGround)
            {
                // critically-damped velocity-tracker. vertical velocity is excluded, otherwise we'd fight gravity
                glm::vec3 accel = (v_des - glm::vec3(velocity.x, 0.f, velocity.z)) / t_accel;
                if(const float accel_length = glm::length(accel); accel_length > max_accel)
                {
                    accel *= max_accel / accel_length;
                }

                // the body has no friction, so nothing holds the character on a walkable slope.
                // cancelling the gravity-component along the ground-plane does, and is a no-op on the flat.
                // deliberately outside the clamp above: this is compensation, not locomotion.
                if(on_ground)
                {
                    const glm::vec3 &n = character.ground_normal;
                    accel -= m_context.gravity() - n * glm::dot(m_context.gravity(), n);
                }
                m_context.body_interface().add_force(obj->id(), phys_cmp->mass * accel);
            }

            // jump is an edge and is consumed here, whether or not it can be acted on
            const bool jump = character.jump;
            character.jump = false;
            character.time_since_grounded = on_ground ? 0.f : character.time_since_grounded + dt;

            if(const float gravity = -m_context.gravity().y;
               jump && gravity > 0.f && character.time_since_grounded <= character.coyote_time)
            {
                // a descending platform must not eat the jump
                if(velocity.y < 0.f)
                {
                    m_context.body_interface().set_velocity(obj->id(), {velocity.x, 0.f, velocity.z});
                }

                float v_jump = std::sqrt(2.f * gravity * character.jump_height);
                m_context.body_interface().add_impulse(obj->id(), phys_cmp->mass * v_jump * glm::vec3(0.f, 1.f, 0.f));

                // close the coyote-window, the ground-state lags a step behind and would re-open it
                character.time_since_grounded = character.coyote_time + 1.f;
            }
        }
    };

    // simulation -> character. the ground-state feeds the next step's forces, so it refreshes per step
    auto read_character_states = [&] {
        for(auto *obj: visitor.objects)
        {
            if(auto *phys_cmp = obj->get_component_ptr<vierkant::physics_component_t>();
               phys_cmp && phys_cmp->character)
            {
                m_context.read_character_state(obj->id(), *phys_cmp->character);
            }
        }
    };

    // advance simulation in fixed steps. a variable step degrades jolt's warm-starting and unsettles stacks,
    // the clamp drops stalls (loading, shader-compilation) instead of simulating them.
    // the 2 collision-steps below subdivide each fixed step, they do not bound it -> the solver runs at 120hz
    m_accumulator += simulation_playback ? std::min(time_delta, max_frame_time) : 0.0;
    auto num_steps = static_cast<uint32_t>(m_accumulator / fixed_timestep);
    m_accumulator -= num_steps * fixed_timestep;

    if(num_steps)
    {
        for(uint32_t i = 0; i < num_steps; ++i)
        {
            if(fixed_update_fn)
            {
                fixed_update_fn(fixed_timestep);

                // objects might have been added or removed
                visitor.objects.clear();
                root()->accept(visitor);
            }
            apply_character_forces(static_cast<float>(fixed_timestep));
            m_context.step_simulation(static_cast<float>(fixed_timestep), 2);
            read_character_states();
        }
    }
    else
    {
        // a zero-delta step is not a no-op: it refreshes the broadphase and the character ground-states
        m_context.step_simulation(0.f, 1);
        read_character_states();
    }

    for(auto *obj: visitor.objects)
    {
        if(auto *phys_cmp = obj->get_component_ptr<vierkant::physics_component_t>())
        {
            // manually update non-moving/kinematic objects
            if(!is_movable(*phys_cmp))
            {
                // physics -> object. translation/rotation are absolute channels for a simulation-driven
                // body, so jolt's world-pose goes straight in. get_transform leaves the scale alone,
                // seeding from the stored transform keeps the authored one.
                if(vierkant::transform_t transform = obj->transform() ? *obj->transform() : vierkant::transform_t{};
                   m_context.body_interface().get_transform(obj->id(), transform))
                {
                    obj->set_transform(transform);

                    // velocity is body-state, keep it for a re-created body
                    phys_cmp->linear_velocity = m_context.body_interface().velocity(obj->id());
                    phys_cmp->angular_velocity = m_context.body_interface().angular_velocity(obj->id());
                }
            }
        }
    }

    // last, callbacks may remove objects
    m_context.dispatch_contacts();
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

std::shared_ptr<PhysicsScene> PhysicsScene::create(const std::shared_ptr<vierkant::ObjectStore> &object_store,
                                                   const vierkant::AssetProviderPtr &asset_provider)
{ return std::shared_ptr<PhysicsScene>(new PhysicsScene(object_store, asset_provider)); }

PhysicsScene::PhysicsScene(const std::shared_ptr<vierkant::ObjectStore> &object_store,
                           const vierkant::AssetProviderPtr &asset_provider)
    : Scene(object_store, asset_provider)
{
    m_context.path_provider = [this](uint32_t object_id) -> std::optional<PhysicsContext::path_object_t> {
        auto *obj = object_by_id(object_id);
        auto *path_cmp = obj ? obj->get_component_ptr<vierkant::path_component_t>() : nullptr;
        if(!path_cmp) { return std::nullopt; }
        return PhysicsContext::path_object_t{path_cmp->curve, obj->global_transform()};
    };
}

}//namespace vierkant

size_t std::hash<vierkant::collision::plane_t>::operator()(const vierkant::collision::plane_t &s) const noexcept
{
    size_t h = 0;
    vierkant::hash_combine(h, s.coefficients);
    vierkant::hash_combine(h, s.half_extent);
    return h;
}

size_t std::hash<vierkant::collision::box_t>::operator()(const vierkant::collision::box_t &s) const noexcept
{ return std::hash<glm::vec3>()(s.half_extents); }

size_t std::hash<vierkant::collision::sphere_t>::operator()(const vierkant::collision::sphere_t &s) const noexcept
{ return std::hash<float>()(s.radius); }

size_t std::hash<vierkant::collision::cylinder_t>::operator()(const vierkant::collision::cylinder_t &s) const noexcept
{
    size_t h = 0;
    vierkant::hash_combine(h, s.radius);
    vierkant::hash_combine(h, s.height);
    return h;
}

size_t std::hash<vierkant::collision::capsule_t>::operator()(const vierkant::collision::capsule_t &s) const noexcept
{
    size_t h = 0;
    vierkant::hash_combine(h, s.radius);
    vierkant::hash_combine(h, s.height);
    return h;
}

size_t std::hash<vierkant::collision::mesh_t>::operator()(const vierkant::collision::mesh_t &s) const noexcept
{
    size_t h = 0;
    vierkant::hash_combine(h, s.mesh_id);
    if(s.entry_indices)
    {
        for(const auto &entry_idx: *s.entry_indices) { vierkant::hash_combine(h, entry_idx); }
    }
    vierkant::hash_combine(h, s.library);
    vierkant::hash_combine(h, s.convex_hull);
    vierkant::hash_combine(h, s.lod_bias);
    return h;
}

size_t std::hash<vierkant::constraint::spring_settings_t>::operator()(
        const vierkant::constraint::spring_settings_t &s) const noexcept
{
    size_t h = 0;
    vierkant::hash_combine(h, s.mode);
    vierkant::hash_combine(h, s.frequency_or_stiffness);
    vierkant::hash_combine(h, s.damping);
    return h;
}

size_t std::hash<vierkant::constraint::point_t>::operator()(const vierkant::constraint::point_t &c) const noexcept
{
    size_t h = 0;
    vierkant::hash_combine(h, c.space);
    vierkant::hash_combine(h, c.point1);
    vierkant::hash_combine(h, c.point2);
    return h;
}

size_t std::hash<vierkant::constraint::distance_t>::operator()(const vierkant::constraint::distance_t &c) const noexcept
{
    size_t h = 0;
    vierkant::hash_combine(h, c.space);
    vierkant::hash_combine(h, c.point1);
    vierkant::hash_combine(h, c.point2);
    vierkant::hash_combine(h, c.min_distance);
    vierkant::hash_combine(h, c.max_distance);
    vierkant::hash_combine(h, c.spring_settings);
    return h;
}