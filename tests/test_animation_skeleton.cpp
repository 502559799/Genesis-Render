#include "test_framework.hpp"

#include "animation/animation.hpp"
#include "animation/ragdoll.hpp"
#include "animation/skeleton.hpp"
#include "ecs/systems.hpp"
#include "physics/physics.hpp"
#include "resource/resource_types.hpp"

using namespace Genesis;

#ifndef GENESIS_ASSET_DIR
#define GENESIS_ASSET_DIR "assets"
#endif

TEST(skeleton, identity_weighted_and_normal_skinning)
{
    MeshData mesh;
    mesh.has_skin = true;
    mesh.vertices.resize(1);
    mesh.vertices[0].position[0] = 1.0f;
    mesh.vertices[0].normal[1] = 1.0f; mesh.vertices[0].normal[2] = 0.0f;
    mesh.vertices[0].joints[0] = 0; mesh.vertices[0].weights[0] = 1.0f;
    std::vector<Vertex> out;
    CHECK(Animation::skinMesh(mesh, {Math::Mat4::identity()}, out));
    CHECK_NEAR(out[0].position[0], 1.0f, 1e-6);
    CHECK(Animation::skinMesh(mesh, {Math::Mat4::translate(Math::Vec3(2, 3, 0))}, out));
    CHECK_NEAR(out[0].position[0], 3.0f, 1e-6);
    CHECK_NEAR(out[0].position[1], 3.0f, 1e-6);
    mesh.vertices[0].joints[1] = 1; mesh.vertices[0].weights[0] = mesh.vertices[0].weights[1] = 0.5f;
    CHECK(Animation::skinMesh(mesh, {Math::Mat4::translate(Math::Vec3(2, 0, 0)), Math::Mat4::translate(Math::Vec3(0, 4, 0))}, out));
    CHECK_NEAR(out[0].position[0], 2.0f, 1e-6);
    CHECK_NEAR(out[0].position[1], 2.0f, 1e-6);
    mesh.vertices[0].weights[0] = mesh.vertices[0].weights[1] = 0.0f;
    CHECK(Animation::skinMesh(mesh, {Math::Mat4::identity()}, out));
    CHECK_NEAR(out[0].position[0], 1.0f, 1e-6);
}

TEST(gltf, imports_skins_inverse_binds_and_clips)
{
    auto model = ResourceIO::loadGltfModel(std::string(GENESIS_ASSET_DIR) + "/models/genesis_humanoid.glb");
    CHECK(model != nullptr);
    if (!model) return;
    CHECK_EQ(model->skins.size(), 1u);
    CHECK_EQ(model->animations.size(), 5u);
    CHECK_EQ(model->skins[0].joints.size(), 16u);
    CHECK_EQ(model->skins[0].inverse_bind_matrices.size(), 16u);
    CHECK(model->nodes[1].parent == 0);
    CHECK(model->nodes.back().skin_index == 0);
    const Animation::AnimationClip *walk = nullptr, *run = nullptr, *death = nullptr;
    for (const auto &clip : model->animations)
    {
        if (clip->name == "Walk") walk = clip.get();
        if (clip->name == "Run") run = clip.get();
        if (clip->name == "Death") death = clip.get();
    }
    CHECK(walk && run && death);
    if (walk) CHECK_NEAR(walk->duration, 1.0f, 1e-5);
    if (death) CHECK(death->loop_mode == Animation::LoopMode::None);
    if (run)
    {
        Animation::AnimationPose pose = run->sample(0.375f, false);
        CHECK(pose.nodes.count(0) != 0);
        CHECK(pose.nodes[0].position.z < -0.5f);
    }
}

TEST(skeleton, shared_model_has_independent_output)
{
    auto model = ResourceIO::loadGltfModel(std::string(GENESIS_ASSET_DIR) + "/models/genesis_humanoid.glb");
    CHECK(model != nullptr);
    if (!model) return;
    ECS::World world;
    ECS::Entity a = world.createEntity("a"), b = world.createEntity("b");
    for (ECS::Entity e : {a, b})
    {
        world.addComponent<ECS::TransformComponent>(e);
        ECS::MeshComponent mesh; mesh.model = model;
        world.addComponent<ECS::MeshComponent>(e, mesh);
        CHECK(Animation::SkeletonSystem::initializeSkeleton(world, e));
    }
    auto *sa = world.getComponent<ECS::SkeletonComponent>(a);
    auto *sb = world.getComponent<ECS::SkeletonComponent>(b);
    CHECK(sa && sb && !sa->skinned_meshes.empty());
    if (!sa || !sb || sa->skinned_meshes.empty()) return;
    const float original_x = model->meshes[0].vertices[0].position[0];
    sa->local_poses[4].rotation = Math::Quat::fromAxisAngle(Math::Vec3(0, 0, 1), 1.0f);
    Animation::SkeletonSystem system;
    system.update(world, 0.0f);
    CHECK(sa->skinned_meshes[0].vertices.size() == sb->skinned_meshes[0].vertices.size());
    bool different = false;
    for (size_t i = 0; i < sa->skinned_meshes[0].vertices.size(); ++i)
        for (int k = 0; k < 3; ++k)
            different = different || std::fabs(sa->skinned_meshes[0].vertices[i].position[k] - sb->skinned_meshes[0].vertices[i].position[k]) > 1e-4f;
    CHECK(different);
    CHECK_NEAR(model->meshes[0].vertices[0].position[0], original_x, 1e-6);
}

TEST(physics, sphere_sweep_hits_plane_without_tunneling)
{
    ECS::World world;
    ECS::Entity ground = world.createEntity("ground");
    world.addComponent<ECS::TransformComponent>(ground);
    ECS::RigidBodyComponent body; body.type = ECS::BodyType::Static;
    world.addComponent<ECS::RigidBodyComponent>(ground, body);
    ECS::ColliderComponent collider; collider.shape = ECS::ColliderShape::Plane;
    world.addComponent<ECS::ColliderComponent>(ground, collider);
    Physics::PhysicsSystem physics;
    physics.initialize(&world);
    physics.update(world, 0.0f);
    Physics::SweepHit hit;
    CHECK(physics.sweepSphere(world, Math::Vec3(0, 3, 0), Math::Vec3(0, -2, 0), 0.1f, hit));
    CHECK_NEAR(hit.distance, 2.9f, 1e-4);
    CHECK_NEAR(hit.point.y, 0.0f, 1e-4);
    CHECK(hit.normal.y > 0.99f);
}

TEST(physics, ball_joint_stays_finite_and_connected)
{
    ECS::World world;
    ECS::Entity child = world.createEntity("child"), parent = world.createEntity("parent");
    world.addComponent<ECS::TransformComponent>(child).position = Math::Vec3(0, 1, 0);
    world.addComponent<ECS::TransformComponent>(parent).position = Math::Vec3(0, 0, 0);
    for (ECS::Entity e : {child, parent})
    {
        ECS::RigidBodyComponent body; body.mass = 1.0f;
        world.addComponent<ECS::RigidBodyComponent>(e, body);
        ECS::ColliderComponent collider; collider.shape = ECS::ColliderShape::Sphere; collider.radius = 0.1f;
        collider.collision_group = 2; collider.collision_mask = 1;
        world.addComponent<ECS::ColliderComponent>(e, collider);
    }
    ECS::BallJointComponent joint;
    joint.other = parent.id; joint.local_anchor_a = Math::Vec3(0, -0.5f, 0); joint.local_anchor_b = Math::Vec3(0, 0.5f, 0);
    world.addComponent<ECS::BallJointComponent>(child, joint);
    Physics::PhysicsSystem physics; physics.initialize(&world);
    for (int i = 0; i < 120; ++i) physics.update(world, 1.0f / 120.0f);
    const auto *a = world.getComponent<ECS::TransformComponent>(child);
    const auto *b = world.getComponent<ECS::TransformComponent>(parent);
    CHECK(a && b);
    if (a && b)
    {
        CHECK(std::isfinite(a->position.y) && std::isfinite(b->position.y));
        CHECK(Math::distance(a->position, b->position) < 1.5f);
    }
}

TEST(ragdoll, activates_simulates_and_recovers)
{
    auto model = ResourceIO::loadGltfModel(std::string(GENESIS_ASSET_DIR) + "/models/genesis_humanoid.glb");
    CHECK(model != nullptr);
    if (!model) return;
    ECS::World world;
    ECS::Entity character = world.createEntity("character");
    world.addComponent<ECS::TransformComponent>(character);
    ECS::MeshComponent mesh; mesh.model = model;
    world.addComponent<ECS::MeshComponent>(character, mesh);
    Animation::SkeletonSystem::initializeSkeleton(world, character);
    CHECK(Animation::RagdollActivationSystem::configureHumanoid(world, character));
    ECS::Entity ground = world.createEntity("ground");
    world.addComponent<ECS::TransformComponent>(ground).position = Math::Vec3(0, -0.2f, 0);
    ECS::RigidBodyComponent ground_body; ground_body.type = ECS::BodyType::Static;
    world.addComponent<ECS::RigidBodyComponent>(ground, ground_body);
    ECS::ColliderComponent ground_collider; ground_collider.shape = ECS::ColliderShape::Plane;
    world.addComponent<ECS::ColliderComponent>(ground, ground_collider);
    world.scheduler().addSystem<Physics::PhysicsSystem>()->initialize(&world);
    world.scheduler().addSystem<Animation::RagdollActivationSystem>();
    world.scheduler().addSystem<Animation::RagdollPoseSystem>();
    world.scheduler().addSystem<ECS::TransformSystem>();
    world.scheduler().addSystem<Animation::SkeletonSystem>();
    Animation::RagdollActivationSystem::setActive(world, character, true);
    for (int i = 0; i < 20; ++i) world.update(1.0f / 60.0f);
    const auto *ragdoll = world.getComponent<ECS::RagdollComponent>(character);
    CHECK(ragdoll && ragdoll->initialized);
    if (ragdoll && ragdoll->initialized)
    {
        CHECK(!ragdoll->bones.empty());
        CHECK(world.isAlive(ragdoll->bones.front().body));
        CHECK_EQ(Animation::RagdollActivationSystem::applyImpulse(world, character, Math::Vec3(0, 2, 1)), ragdoll->bones.size());
        for (int i = 0; i < 10; ++i) world.update(1.0f / 60.0f);
        const auto *skeleton = world.getComponent<ECS::SkeletonComponent>(character);
        bool finite = skeleton && !skeleton->global_poses.empty();
        if (skeleton)
            for (const Math::Mat4 &pose : skeleton->global_poses)
                for (float value : pose.m) finite = finite && std::isfinite(value);
        CHECK(finite);
    }
    Animation::RagdollActivationSystem::setActive(world, character, false);
    world.update(1.0f / 60.0f);
    CHECK(ragdoll && !ragdoll->initialized);
    CHECK(ragdoll && ragdoll->recovery_remaining >= 0.0f);
}
