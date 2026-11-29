#include "animation/ragdoll.hpp"

#include "foundation_layer/genesis_log.hpp"

#include <algorithm>
#include <cmath>

namespace Genesis
{
    namespace Animation
    {
        namespace
        {
            bool finiteMatrix(const Math::Mat4 &m)
            {
                for (float value : m.m) if (!std::isfinite(value)) return false;
                return true;
            }

            int32_t childNamed(const ModelData &model, int32_t node, const std::string &name)
            {
                if (node < 0 || (size_t)node >= model.nodes.size()) return -1;
                for (int32_t child : model.nodes[(size_t)node].children)
                    if (child >= 0 && (size_t)child < model.nodes.size() && model.nodes[(size_t)child].name == name) return child;
                return -1;
            }
        }

        bool RagdollActivationSystem::configureHumanoid(ECS::World &world, ECS::Entity entity)
        {
            ECS::SkeletonComponent *skeleton = world.getComponent<ECS::SkeletonComponent>(entity);
            if (!skeleton || !skeleton->model) return false;
            if (!skeleton->initialized) SkeletonSystem::initializeSkeleton(world, entity);
            ECS::RagdollComponent &ragdoll = world.addComponent<ECS::RagdollComponent>(entity);
            ragdoll.bones.clear();
            const ModelData &model = *skeleton->model;
            struct Profile { const char *name; const char *end; ECS::ColliderShape shape; float radius; float mass; };
            const Profile profiles[] = {
                {"Pelvis", "Spine", ECS::ColliderShape::Box, 0.20f, 8.0f},
                {"Spine", "Head", ECS::ColliderShape::Box, 0.25f, 10.0f},
                {"Head", "", ECS::ColliderShape::Sphere, 0.18f, 4.0f},
                {"UpperArm.L", "LowerArm.L", ECS::ColliderShape::Capsule, 0.105f, 2.0f},
                {"LowerArm.L", "Hand.L", ECS::ColliderShape::Capsule, 0.085f, 1.2f},
                {"UpperArm.R", "LowerArm.R", ECS::ColliderShape::Capsule, 0.105f, 2.0f},
                {"LowerArm.R", "Hand.R", ECS::ColliderShape::Capsule, 0.085f, 1.2f},
                {"UpperLeg.L", "LowerLeg.L", ECS::ColliderShape::Capsule, 0.14f, 4.0f},
                {"LowerLeg.L", "Foot.L", ECS::ColliderShape::Capsule, 0.115f, 2.5f},
                {"UpperLeg.R", "LowerLeg.R", ECS::ColliderShape::Capsule, 0.14f, 4.0f},
                {"LowerLeg.R", "Foot.R", ECS::ColliderShape::Capsule, 0.115f, 2.5f},
            };
            for (const Profile &profile : profiles)
            {
                int32_t node = -1;
                for (size_t i = 0; i < model.nodes.size(); ++i)
                    if (model.nodes[i].name == profile.name) { node = (int32_t)i; break; }
                if (node < 0) continue;
                int32_t end = childNamed(model, node, profile.end);
                const Math::Mat4 bone_global = skeleton->rest_global_poses[(size_t)node];
                Math::Vec3 center = bone_global.translation();
                float length = profile.radius * 2.0f;
                if (end >= 0)
                {
                    const Math::Vec3 endpoint = skeleton->rest_global_poses[(size_t)end].translation();
                    center = (center + endpoint) * 0.5f;
                    length = Math::distance(bone_global.translation(), endpoint);
                }
                else if (std::string(profile.name) == "Head") center += Math::Vec3(0, 0.16f, 0);
                else center += Math::Vec3(0, 0.12f, 0);
                ECS::RagdollBone bone;
                bone.node_index = node;
                bone.shape = profile.shape;
                bone.radius = profile.radius;
                bone.height = std::max(profile.radius * 2.0f, length);
                bone.mass = profile.mass;
                bone.body_offset = bone_global.inversed() * Math::Mat4::translate(center);
                if (bone.shape == ECS::ColliderShape::Box)
                    bone.half_extents = Math::Vec3(profile.radius, std::max(0.12f, length * 0.5f), profile.radius * 0.75f);
                int32_t parent_node = model.nodes[(size_t)node].parent;
                while (parent_node >= 0)
                {
                    int32_t parent_profile = -1;
                    for (size_t p = 0; p < ragdoll.bones.size(); ++p)
                        if (ragdoll.bones[p].node_index == parent_node) { parent_profile = (int32_t)p; break; }
                    if (parent_profile >= 0) { bone.physical_parent = parent_profile; break; }
                    parent_node = model.nodes[(size_t)parent_node].parent;
                }
                ragdoll.bones.push_back(bone);
            }
            return !ragdoll.bones.empty();
        }

        bool RagdollActivationSystem::createBodies(ECS::World &world, ECS::Entity entity, ECS::RagdollComponent &ragdoll)
        {
            ECS::SkeletonComponent *skeleton = world.getComponent<ECS::SkeletonComponent>(entity);
            ECS::TransformComponent *root_transform = world.getComponent<ECS::TransformComponent>(entity);
            if (!skeleton || !skeleton->initialized || !root_transform) return false;
            const ModelData &model = *skeleton->model;
            const Math::Mat4 entity_world = root_transform->world_matrix;
            auto in_subtree = [&](int32_t node)
            {
                if (ragdoll.root_node < 0) return true;
                for (int32_t current = node; current >= 0 && (size_t)current < model.nodes.size(); current = model.nodes[(size_t)current].parent)
                    if (current == ragdoll.root_node) return true;
                return false;
            };
            for (ECS::RagdollBone &bone : ragdoll.bones)
            {
                bone.simulated = in_subtree(bone.node_index);
                if (!bone.simulated) continue;
                const Math::Mat4 bone_global = skeleton->global_poses[(size_t)bone.node_index];
                const Math::Mat4 body_global = entity_world * bone_global * bone.body_offset;
                const std::string node_name = model.nodes[(size_t)bone.node_index].name;
                bone.body = world.createEntity(world.entityName(entity) + ".ragdoll." + node_name);
                Math::Transform trs = Math::Transform::fromMatrix(body_global);
                ECS::TransformComponent transform;
                transform.position = trs.position; transform.rotation = trs.rotation; transform.scale = trs.scale;
                world.addComponent<ECS::TransformComponent>(bone.body, transform);
                ECS::RigidBodyComponent body;
                body.type = ECS::BodyType::Dynamic;
                body.mass = bone.mass;
                body.linear_damping = 0.12f; body.angular_damping = 0.18f;
                body.restitution = 0.05f; body.friction = 0.75f;
                world.addComponent<ECS::RigidBodyComponent>(bone.body, body);
                ECS::ColliderComponent collider;
                collider.shape = bone.shape; collider.half_extents = bone.half_extents;
                collider.radius = bone.radius; collider.height = bone.height;
                collider.collision_group = 2; collider.collision_mask = 1;
                collider.debug_draw = false;
                world.addComponent<ECS::ColliderComponent>(bone.body, collider);
            }
            for (ECS::RagdollBone &bone : ragdoll.bones)
            {
                if (!bone.simulated || bone.physical_parent < 0) continue;
                ECS::RagdollBone &parent = ragdoll.bones[(size_t)bone.physical_parent];
                if (!parent.simulated || !parent.body.valid()) { bone.physical_parent = -1; continue; }
                ECS::TransformComponent *child_transform = world.getComponent<ECS::TransformComponent>(bone.body);
                ECS::TransformComponent *parent_transform = world.getComponent<ECS::TransformComponent>(parent.body);
                if (!child_transform || !parent_transform) continue;
                const Math::Vec3 joint = (entity_world * skeleton->global_poses[(size_t)bone.node_index]).translation();
                ECS::BallJointComponent constraint;
                constraint.other = parent.body.id;
                constraint.local_anchor_a = child_transform->rotation.inverse().rotate(joint - child_transform->position);
                constraint.local_anchor_b = parent_transform->rotation.inverse().rotate(joint - parent_transform->position);
                constraint.swing_limit_degrees = ragdoll.swing_limit_degrees;
                constraint.twist_limit_degrees = ragdoll.twist_limit_degrees;
                world.addComponent<ECS::BallJointComponent>(bone.body, constraint);
            }
            ragdoll.initialized = true;
            ragdoll.recovery_remaining = 0.0f;
            return true;
        }

        void RagdollActivationSystem::destroyBodies(ECS::World &world, ECS::RagdollComponent &ragdoll)
        {
            for (ECS::RagdollBone &bone : ragdoll.bones)
            {
                if (bone.body.valid() && world.isAlive(bone.body)) world.destroyEntity(bone.body);
                bone.body = ECS::nullEntity();
                bone.simulated = false;
            }
            ragdoll.initialized = false;
        }

        void RagdollActivationSystem::update(ECS::World &world, float delta_time)
        {
            (void)delta_time;
            world.each<ECS::RagdollComponent>([&](ECS::Entity entity, ECS::RagdollComponent &ragdoll)
            {
                if (ragdoll.active && !ragdoll.initialized) createBodies(world, entity, ragdoll);
                else if (!ragdoll.active && ragdoll.initialized)
                {
                    ECS::SkeletonComponent *skeleton = world.getComponent<ECS::SkeletonComponent>(entity);
                    if (skeleton) ragdoll.recovery_poses = skeleton->local_poses;
                    destroyBodies(world, ragdoll);
                    ragdoll.recovery_remaining = ragdoll.recovery_duration;
                }
            });
        }

        void RagdollActivationSystem::setActive(ECS::World &world, ECS::Entity entity, bool active)
        {
            ECS::RagdollComponent *ragdoll = world.getComponent<ECS::RagdollComponent>(entity);
            if (!ragdoll) return;
            if (ragdoll->active == active) return;
            ragdoll->active = active;
        }

        uint32_t RagdollActivationSystem::applyImpulse(ECS::World &world, ECS::Entity entity, const Math::Vec3 &impulse)
        {
            ECS::RagdollComponent *ragdoll = world.getComponent<ECS::RagdollComponent>(entity);
            if (!ragdoll || !ragdoll->initialized) return 0;
            uint32_t count = 0;
            for (const ECS::RagdollBone &bone : ragdoll->bones)
            {
                ECS::RigidBodyComponent *body = world.getComponent<ECS::RigidBodyComponent>(bone.body);
                if (!body) continue;
                body->linear_velocity += impulse / std::max(0.001f, body->mass);
                body->angular_velocity += Math::Vec3(impulse.z, 0.0f, -impulse.x) * 0.03f;
                body->sleeping = false;
                ++count;
            }
            return count;
        }

        void RagdollPoseSystem::update(ECS::World &world, float delta_time)
        {
            world.each<ECS::RagdollComponent>([&](ECS::Entity entity, ECS::RagdollComponent &ragdoll)
            {
                ECS::SkeletonComponent *skeleton = world.getComponent<ECS::SkeletonComponent>(entity);
                ECS::TransformComponent *root = world.getComponent<ECS::TransformComponent>(entity);
                if (!skeleton || !root) return;
                if (ragdoll.active && ragdoll.initialized)
                {
                    const Math::Mat4 inv_entity = root->world_matrix.inversed();
                    for (const ECS::RagdollBone &bone : ragdoll.bones)
                    {
                        if (!bone.simulated) continue;
                        ECS::TransformComponent *body = world.getComponent<ECS::TransformComponent>(bone.body);
                        if (!body) continue;
                        const Math::Mat4 body_world = Math::Mat4::compose(body->position, body->rotation, body->scale);
                        const Math::Mat4 desired = inv_entity * body_world * bone.body_offset.inversed();
                        if (!finiteMatrix(desired))
                        {
                            GEN_LOG_WARN("[Ragdoll] discarded a non-finite physical bone pose");
                            ragdoll.active = false;
                            break;
                        }
                        const int32_t parent = skeleton->model->nodes[(size_t)bone.node_index].parent;
                        const Math::Mat4 parent_global = parent >= 0 ? skeleton->global_poses[(size_t)parent] : Math::Mat4::identity();
                        skeleton->local_poses[(size_t)bone.node_index] =
                            Math::Transform::fromMatrix(parent_global.inversed() * desired);
                        SkeletonSystem::evaluateGlobals(*skeleton);
                    }
                }
                else if (ragdoll.recovery_remaining > 0.0f && ragdoll.recovery_poses.size() == skeleton->local_poses.size())
                {
                    const float alpha = 1.0f - ragdoll.recovery_remaining / std::max(0.001f, ragdoll.recovery_duration);
                    for (size_t i = 0; i < skeleton->local_poses.size(); ++i)
                    {
                        const Math::Transform &from = ragdoll.recovery_poses[i];
                        Math::Transform &to = skeleton->local_poses[i];
                        to.position = Math::lerp(from.position, to.position, Math::saturate(alpha));
                        to.rotation = Math::Quat::slerp(from.rotation, to.rotation, Math::saturate(alpha));
                        to.scale = Math::lerp(from.scale, to.scale, Math::saturate(alpha));
                    }
                    ragdoll.recovery_remaining = std::max(0.0f, ragdoll.recovery_remaining - delta_time);
                    SkeletonSystem::evaluateGlobals(*skeleton);
                }
            });
        }
    } // namespace Animation
} // namespace Genesis
