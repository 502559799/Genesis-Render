#include <type_traits>
#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/EmptyShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/PlaneShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/ShapeCast.h>

#include "physics/physics.hpp"
#include "game/terrain.hpp"
#include "foundation_layer/genesis_log.hpp"
#include <unordered_map>

namespace Genesis::Physics
{
    namespace
    {
        JPH::Vec3 vec(Math::Vec3 v) { return {v.x,v.y,v.z}; }
        Math::Vec3 vec(JPH::Vec3 v) { return {v.GetX(),v.GetY(),v.GetZ()}; }
        JPH::Quat quat(Math::Quat q) { return JPH::Quat(q.x,q.y,q.z,q.w).Normalized(); }
        uint64_t key(ECS::Entity e) { return uint64_t(e.generation)<<32 | e.id; }
        ECS::Entity entity(uint64_t id) { return {uint32_t(id), uint32_t(id>>32)}; }

        struct Runtime
        {
            Runtime()
            {
                JPH::RegisterDefaultAllocator();
                JPH::Factory::sInstance = new JPH::Factory();
                JPH::RegisterTypes();
            }
            ~Runtime()
            {
                JPH::UnregisterTypes();
                delete JPH::Factory::sInstance;
                JPH::Factory::sInstance = nullptr;
            }
        };

        struct Layers final : JPH::BroadPhaseLayerInterface, JPH::ObjectVsBroadPhaseLayerFilter,
                              JPH::ObjectLayerPairFilter
        {
            unsigned GetNumBroadPhaseLayers() const override { return 2; }
            JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer l) const override
            {
                return JPH::BroadPhaseLayer(uint8_t(l));
            }
            bool ShouldCollide(JPH::ObjectLayer a, JPH::BroadPhaseLayer b) const override { return a || b.GetValue(); }
            bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override { return a || b; }
        };

        struct SolidFilter final : JPH::BodyFilter
        {
            bool ShouldCollideLocked(const JPH::Body &b) const override { return !b.IsSensor(); }
        };
    }

    struct PhysicsSystem::JoltState final : JPH::ContactListener
    {
        struct Slot
        {
            JPH::BodyID id;
            Body previous;
        };
        struct Ground
        {
            JPH::BodyID id;
            std::shared_ptr<const ECS::TerrainTile> tile;
            bool used = false;
        };
        PhysicsSystem &owner;
        uint64_t epoch;
        Layers layers;
        JPH::TempAllocatorImplWithMallocFallback scratch{4*1024*1024};
        // One execution model on Web and desktop. No worker may mutate ECS.
        JPH::JobSystemSingleThreaded jobs{JPH::cMaxPhysicsJobs};
        JPH::PhysicsSystem system;
        std::unordered_map<uint64_t,Slot> slots;
        std::map<std::pair<uint64_t,ECS::TileCoord>, Ground> terrain;

        JoltState(PhysicsSystem &p, uint64_t revision) : owner(p), epoch(revision)
        {
            system.Init(16384, 0, 32768, 16384, layers, layers, layers);
            system.SetContactListener(this);
        }

        void release(JPH::BodyID id)
        {
            if (id.IsInvalid()) return;
            auto &api = system.GetBodyInterface();
            api.RemoveBody(id);
            api.DestroyBody(id);
        }

        ~JoltState() override
        {
            system.SetContactListener(nullptr);
            for (auto &it : slots) release(it.second.id);
            for (auto &it : terrain) release(it.second.id);
        }

        JPH::ValidateResult OnContactValidate(const JPH::Body &a, const JPH::Body &b, JPH::RVec3Arg,
                                               const JPH::CollideShapeResult &) override
        {
            auto bits = [&](const JPH::Body &item) {
                auto it = slots.find(item.GetUserData());
                if (it == slots.end()) return std::make_pair(1u, ~0u);
                const auto &body = it->second.previous;
                return std::make_pair(body.collision_group, body.collision_mask);
            };
            const auto x = bits(a), y = bits(b);
            return (x.first & y.second) && (y.first & x.second) ?
                JPH::ValidateResult::AcceptAllContactsForThisBodyPair :
                JPH::ValidateResult::RejectAllContactsForThisBodyPair;
        }

        void OnContactAdded(const JPH::Body &a, const JPH::Body &b, const JPH::ContactManifold &m,
                            JPH::ContactSettings &) override
        {
            Contact c;
            c.a = entity(a.GetUserData());
            c.b = entity(b.GetUserData());
            c.normal = vec(m.mWorldSpaceNormal);
            c.point = vec(m.GetWorldSpaceContactPointOn1(0));
            c.penetration = m.mPenetrationDepth;
            c.trigger = a.IsSensor() || b.IsSensor();
            owner.contacts_.push_back(c);
            if (c.trigger) ++owner.trigger_count_;
        }
        void OnContactPersisted(const JPH::Body &a, const JPH::Body &b, const JPH::ContactManifold &m,
                                JPH::ContactSettings &s) override { OnContactAdded(a,b,m,s); }

        static bool sameShape(const Body &a, const Body &b)
        {
            return a.type == b.type && a.has_collider == b.has_collider && a.shape == b.shape &&
                a.radius == b.radius && a.height == b.height && a.inv_mass == b.inv_mass &&
                a.is_trigger == b.is_trigger && a.allow_sleep == b.allow_sleep &&
                a.collision_group == b.collision_group && a.collision_mask == b.collision_mask &&
                a.angular_damping == b.angular_damping && a.linear_damping == b.linear_damping &&
                Math::lengthSquared(a.half_extents-b.half_extents) == 0 &&
                Math::lengthSquared(a.center-b.center) == 0;
        }

        static JPH::ShapeRefC shape(const Body &b)
        {
            if (!b.has_collider) return new JPH::EmptyShape();
            const float r = std::max(.001f, b.radius);
            switch (b.shape)
            {
            case ECS::ColliderShape::Sphere: return new JPH::SphereShape(r);
            case ECS::ColliderShape::Box:
                return new JPH::BoxShape(vec(Math::max(b.half_extents,Math::Vec3(.001f))), 0);
            case ECS::ColliderShape::Capsule:
                if (b.height <= 2*r) return new JPH::SphereShape(r);
                return new JPH::CapsuleShape(.5f*b.height-r,r);
            case ECS::ColliderShape::Plane:
                return new JPH::PlaneShape(JPH::Plane(JPH::Vec3::sAxisY(),0));
            }
            return new JPH::EmptyShape();
        }

        void sync(const Body &b)
        {
            auto &api = system.GetBodyInterface();
            auto &slot = slots[key(b.entity)];
            auto &old = slot.previous;
            const bool fixed = b.isStatic() || b.shape == ECS::ColliderShape::Plane;
            const auto activation = fixed || b.sleeping ? JPH::EActivation::DontActivate : JPH::EActivation::Activate;
            const auto pos = vec(b.position + b.rotation.rotate(b.center));
            if (slot.id.IsInvalid() || !sameShape(old,b))
            {
                release(slot.id);
                auto motion = fixed ? JPH::EMotionType::Static :
                    b.isDynamic() ? JPH::EMotionType::Dynamic : JPH::EMotionType::Kinematic;
                auto geometry = shape(b);
                JPH::BodyCreationSettings desc(geometry, pos, quat(b.rotation), motion, fixed ? 0 : 1);
                desc.mUserData = key(b.entity);
                desc.mIsSensor = b.is_trigger;
                desc.mAllowSleeping = b.allow_sleep;
                desc.mLinearDamping = std::clamp(b.linear_damping,0.f,1.f);
                desc.mAngularDamping = std::clamp(b.angular_damping,0.f,1.f);
                if (!fixed)
                {
                    desc.mLinearVelocity = vec(b.linear_velocity);
                    desc.mAngularVelocity = vec(b.angular_velocity);
                    if (b.isDynamic())
                    {
                        desc.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
                        desc.mMassPropertiesOverride.mMass = 1.f/b.inv_mass;
                        if (!b.is_trigger && b.has_collider) desc.mMotionQuality = JPH::EMotionQuality::LinearCast;
                    }
                }
                slot.id = api.CreateAndAddBody(desc, activation);
                if (slot.id.IsInvalid()) { GEN_LOG_ERROR("[Jolt] Body capacity exceeded"); return; }
                api.SetFriction(slot.id, std::max(0.f,b.friction));
                api.SetRestitution(slot.id, Math::saturate(b.restitution));
                if (!fixed) api.SetGravityFactor(slot.id, b.use_gravity ? b.gravity_scale : 0.f);
            }
            else
            {
                api.SetPositionAndRotationWhenChanged(slot.id, pos, quat(b.rotation), activation);
                if (old.friction != b.friction) api.SetFriction(slot.id,std::max(0.f,b.friction));
                if (old.restitution != b.restitution) api.SetRestitution(slot.id,Math::saturate(b.restitution));
                if (!fixed)
                {
                    if (old.use_gravity != b.use_gravity || old.gravity_scale != b.gravity_scale)
                        api.SetGravityFactor(slot.id, b.use_gravity ? b.gravity_scale : 0.f);
                    if (Math::lengthSquared(old.linear_velocity-b.linear_velocity) ||
                        Math::lengthSquared(old.angular_velocity-b.angular_velocity))
                        api.SetLinearAndAngularVelocity(slot.id,vec(b.linear_velocity),vec(b.angular_velocity));
                    if (old.sleeping && !b.sleeping) api.ActivateBody(slot.id);
                    if (!old.sleeping && b.sleeping) api.DeactivateBody(slot.id);
                }
            }
            old = b;
        }

        void syncTerrain(ECS::World &world)
        {
            for (auto &it : terrain) it.second.used = false;
            world.each<ECS::Terrain3DComponent>([&](ECS::Entity e, auto &t) {
                if (!t.enabled || !t.collision) return;
                for (const auto &entry : t.resident)
                {
                    auto &g = terrain[{key(e),entry.first}];
                    g.used = true;
                    if (g.tile == entry.second.tile && !g.id.IsInvalid()) continue;
                    release(g.id);
                    g.id = {};
                    g.tile = entry.second.tile;
                    const auto &mesh = g.tile->surface;
                    JPH::VertexList vertices;
                    vertices.reserve(mesh.vertices.size());
                    for (const auto &v : mesh.vertices)
                        vertices.emplace_back(v.position[0],v.position[1],v.position[2]);
                    JPH::IndexedTriangleList triangles;
                    triangles.reserve(mesh.indices.size()/3);
                    for (size_t i=0; i<mesh.indices.size(); i+=3)
                        triangles.emplace_back(mesh.indices[i],mesh.indices[i+1],mesh.indices[i+2],0);
                    JPH::MeshShapeSettings shape(std::move(vertices),std::move(triangles));
                    auto result = shape.Create();
                    if (result.HasError()) { GEN_LOG_ERROR("[Jolt] %s",result.GetError().c_str()); continue; }
                    JPH::BodyCreationSettings desc(result.Get(),JPH::RVec3::sZero(),JPH::Quat::sIdentity(),
                                                   JPH::EMotionType::Static,0);
                    desc.mUserData = key(e);
                    desc.mFriction = .82f;
                    g.id = system.GetBodyInterface().CreateAndAddBody(desc,JPH::EActivation::DontActivate);
                    if (g.id.IsInvalid()) GEN_LOG_ERROR("[Jolt] Terrain capacity exceeded");
                }
            });
            for (auto it = terrain.begin(); it != terrain.end();)
                if (it->second.used) ++it;
                else { release(it->second.id); it = terrain.erase(it); }
        }
    };

    size_t PhysicsSystem::terrainColliderCount() const
    {
        return jolt_ ? jolt_->terrain.size() : 0;
    }

    void PhysicsSystem::syncBackend(ECS::World &world)
    {
        bool requested = settings_.backend == Backend::Jolt;
        world.each<ECS::Terrain3DComponent>([&](ECS::Entity, const auto &t) { requested |= t.enabled && t.collision; });
        if (!requested)
        {
            if (jolt_) { jolt_.reset(); contacts_.clear(); trigger_count_ = 0; }
            return;
        }
        static Runtime runtime;
        if (!jolt_ || jolt_->epoch != world.clearRevision())
        {
            jolt_ = std::make_shared<JoltState>(*this,world.clearRevision());
            contacts_.clear();
            trigger_count_ = 0;
        }
        auto &s = *jolt_;
        auto config = s.system.GetPhysicsSettings();
        config.mNumVelocitySteps = std::clamp(settings_.solver_iterations,1u,64u);
        config.mAllowSleeping = settings_.sleeping;
        s.system.SetPhysicsSettings(config);
        s.system.SetGravity(vec(settings_.gravity));
        for (auto it = s.slots.begin(); it != s.slots.end();)
            if (findBody(entity(it->first)) >= 0) ++it;
            else { s.release(it->second.id); it = s.slots.erase(it); }
        s.syncTerrain(world);
        for (const Body &b : bodies_) s.sync(b);
    }

    void PhysicsSystem::stepJolt(float dt)
    {
        auto &s = *jolt_;
        contacts_.clear();
        trigger_count_ = 0;
        if (s.system.Update(dt,1,&s.scratch,&s.jobs) != JPH::EPhysicsUpdateError::None)
            GEN_LOG_ERROR("[Jolt] Contact or pair capacity exceeded");
        auto &api = s.system.GetBodyInterface();
        for (Body &b : bodies_)
        {
            if (b.isStatic()) continue;
            auto &slot = s.slots.at(key(b.entity));
            if (slot.id.IsInvalid()) continue;
            JPH::RVec3 p;
            JPH::Quat q;
            JPH::Vec3 v,w;
            api.GetPositionAndRotation(slot.id,p,q);
            api.GetLinearAndAngularVelocity(slot.id,v,w);
            b.rotation = Math::Quat(q.GetX(),q.GetY(),q.GetZ(),q.GetW());
            b.position = vec(p) - b.rotation.rotate(b.center);
            b.linear_velocity = vec(v);
            b.angular_velocity = vec(w);
            b.sleeping = !api.IsActive(slot.id);
            slot.previous = b;
        }
        // Retain the engine's existing motor/limit semantics. Feed constraint
        // corrections back before the next substep, without integrating twice.
        if (!joints_.empty() || !ball_joints_.empty())
        {
            solveJoints(dt);
            solveBallJoints(dt);
            for (const Body &b : bodies_) if (!b.isStatic()) s.sync(b);
        }
    }

    bool PhysicsSystem::impulseJolt(ECS::World &world, Body &body, Math::Vec3 impulse, Math::Vec3 point)
    {
        if (jolt_->epoch != world.clearRevision() || body.shape == ECS::ColliderShape::Plane) return false;
        jolt_->sync(body);
        auto &slot = jolt_->slots.at(key(body.entity));
        if (slot.id.IsInvalid()) return false;
        auto &api = jolt_->system.GetBodyInterface();
        api.AddImpulse(slot.id,vec(impulse),vec(point));
        JPH::Vec3 linear,angular;
        api.GetLinearAndAngularVelocity(slot.id,linear,angular);
        auto &rb = *world.getComponent<ECS::RigidBodyComponent>(body.entity);
        rb.linear_velocity = body.linear_velocity = vec(linear);
        rb.angular_velocity = body.angular_velocity = vec(angular);
        rb.sleeping = body.sleeping = false;
        rb.sleep_timer = 0;
        slot.previous = body;
        return true;
    }

    bool PhysicsSystem::castJolt(Math::Vec3 origin, Math::Vec3 delta, float radius, RayHit &out) const
    {
        if (!world_ || jolt_->epoch != world_->clearRevision()) return false;
        const float length = Math::length(delta);
        if (!(length > 1.e-7f) || !std::isfinite(length)) return false;
        const auto &query = jolt_->system.GetNarrowPhaseQuery();
        const auto &api = jolt_->system.GetBodyInterface();
        JPH::BodyID id;
        float fraction;
        if (radius > 0)
        {
            JPH::SphereShape sphere(radius);
            sphere.SetEmbedded();
            JPH::RShapeCast cast(&sphere,JPH::Vec3::sReplicate(1),JPH::RMat44::sTranslation(vec(origin)),vec(delta));
            JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> hits;
            query.CastShape(cast,{},JPH::RVec3::sZero(),hits,{},{},SolidFilter{});
            if (!hits.HadHit()) return false;
            fraction = hits.mHit.mFraction;
            id = hits.mHit.mBodyID2;
            out.normal = vec(-hits.mHit.mPenetrationAxis.NormalizedOr(JPH::Vec3::sAxisY()));
        }
        else
        {
            JPH::RRayCast ray(vec(origin),vec(delta));
            JPH::RayCastResult hit;
            if (!query.CastRay(ray,hit,{},{},SolidFilter{})) return false;
            fraction = hit.mFraction;
            id = hit.mBodyID;
            out.normal = vec(api.GetTransformedShape(id).GetWorldSpaceSurfaceNormal(hit.mSubShapeID2,ray.GetPointOnRay(fraction)));
        }
        out.entity = entity(api.GetUserData(id));
        out.point = origin + delta*fraction;
        out.distance = length*fraction;
        return true;
    }
}
