/* Genesis Render - skeleton-driven physical ragdolls. */
#ifndef __GENESIS_ANIMATION_RAGDOLL_HPP__
#define __GENESIS_ANIMATION_RAGDOLL_HPP__

#include "animation/skeleton.hpp"
#include "physics/physics.hpp"

namespace Genesis
{
    namespace ECS
    {
        struct RagdollBone
        {
            int32_t node_index = -1;
            int32_t physical_parent = -1; // index into RagdollComponent::bones
            ECS::Entity body = ECS::nullEntity();
            Math::Mat4 body_offset = Math::Mat4::identity(); // bone -> body in bind pose
            ECS::ColliderShape shape = ECS::ColliderShape::Capsule;
            Math::Vec3 half_extents = Math::Vec3(0.15f);
            float radius = 0.12f;
            float height = 0.4f;
            float mass = 2.0f;
            bool simulated = false;
        };

        struct RagdollComponent
        {
            static constexpr const char *kComponentName = "Ragdoll";

            bool active = false;
            bool initialized = false;
            int32_t root_node = -1; // -1 = whole skeleton; otherwise a subtree
            std::vector<RagdollBone> bones;
            std::vector<Math::Transform> recovery_poses;
            float recovery_duration = 0.35f;
            float recovery_remaining = 0.0f;
            float swing_limit_degrees = 65.0f;
            float twist_limit_degrees = 40.0f;
        };
    } // namespace ECS

    namespace Animation
    {
        class RagdollActivationSystem : public ECS::System
        {
        public:
            const char *name() const override { return "RagdollActivationSystem"; }
            int32_t order() const override { return 93; }
            void update(ECS::World &world, float delta_time) override;

            // Creates an original capsule/box profile for the bundled humanoid,
            // or for another model with matching joint-distance based limbs.
            static bool configureHumanoid(ECS::World &world, ECS::Entity entity);
            static void setActive(ECS::World &world, ECS::Entity entity, bool active);
            static uint32_t applyImpulse(ECS::World &world, ECS::Entity entity, const Math::Vec3 &impulse);

        private:
            static bool createBodies(ECS::World &world, ECS::Entity entity, ECS::RagdollComponent &ragdoll);
            static void destroyBodies(ECS::World &world, ECS::RagdollComponent &ragdoll);
        };

        class RagdollPoseSystem : public ECS::System
        {
        public:
            const char *name() const override { return "RagdollPoseSystem"; }
            int32_t order() const override { return 96; }
            void update(ECS::World &world, float delta_time) override;
        };
    } // namespace Animation
} // namespace Genesis

#endif
