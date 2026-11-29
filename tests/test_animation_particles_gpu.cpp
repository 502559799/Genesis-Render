#include "test_framework.hpp"
#include "test_gpu_utils.hpp"

#include "animation/ragdoll.hpp"
#include "animation/animation_system.hpp"
#include "animation/skeleton.hpp"
#include "particles/particle_system.hpp"

using namespace Genesis;

TEST_GPU(animation3d, shared_skin_tree_shadow_and_ragdoll)
{
    gpu_test::TestEngine te;
    if (!te.init(192, 128, false, false)) { CHECK(false); return; }
    te.addCamera(Math::Vec3(0, 2.2f, 5.5f), Math::Vec3(0, 1.0f, 0), 48.0f);
    const std::string path = gpu_test::assetPath("models/genesis_humanoid.glb");
    std::shared_ptr<ModelData> shared_model = ResourceIO::loadModel(path);
    ECS::Entity a = te.engine.spawnModel(shared_model, "gpu_character_a", Math::Vec3(-0.8f, 0, 0), 1.0f);
    ECS::Entity b = te.engine.spawnModel(shared_model, "gpu_character_b", Math::Vec3(0.8f, 0, 0), 1.0f);
    CHECK(a.valid() && b.valid());
    if (!a.valid() || !b.valid()) return;
    auto *sa = te.engine.world().getComponent<ECS::SkeletonComponent>(a);
    auto *sb = te.engine.world().getComponent<ECS::SkeletonComponent>(b);
    CHECK(sa && sb && sa->model == sb->model);
    if (Animation::AnimationPlayer *player = te.engine.animation().player(te.engine.world(), a)) player->play("Walk");
    if (Animation::AnimationPlayer *player = te.engine.animation().player(te.engine.world(), b)) { player->play("Idle"); player->seek(0.3f); }
    te.engine.render().settings().framegraph = true;
    te.engine.render().settings().fg_shadows = te.engine.render().settings().shadows_enabled = true;
    te.engine.render().settings().fg_ssao = te.engine.render().settings().fg_bloom = false;
    for (int i = 0; i < 8; ++i) te.engine.tick();
    CHECK(te.engine.animation().animatedCharacters() == 2);
    CHECK(sa && sb && !sa->skinned_meshes.empty() && !sb->skinned_meshes.empty());
    if (sa && sb && !sa->skinned_meshes.empty() && !sb->skinned_meshes.empty())
    {
        bool different = false;
        const auto &va = sa->skinned_meshes[0].vertices;
        const auto &vb = sb->skinned_meshes[0].vertices;
        CHECK_EQ(va.size(), vb.size());
        for (size_t i = 0; i < va.size() && i < vb.size(); ++i)
            for (int k = 0; k < 3; ++k) different = different || std::fabs(va[i].position[k] - vb[i].position[k]) > 1e-4f;
        CHECK(different);
    }
    CHECK(Animation::RagdollActivationSystem::configureHumanoid(te.engine.world(), a));
    Animation::RagdollActivationSystem::setActive(te.engine.world(), a, true);
    for (int i = 0; i < 5; ++i) te.engine.tick();
    Animation::RagdollActivationSystem::applyImpulse(te.engine.world(), a, Math::Vec3(0, 2, 1));
    for (int i = 0; i < 5; ++i) te.engine.tick();
    const auto *ragdoll = te.engine.world().getComponent<ECS::RagdollComponent>(a);
    CHECK(ragdoll && ragdoll->initialized);
    Animation::RagdollActivationSystem::setActive(te.engine.world(), a, false);
    for (int i = 0; i < 3; ++i) te.engine.tick();
    gpu_test::Image image;
    CHECK(te.capture(image));
    CHECK(image.valid());
    CHECK(image.averageLuminance() > 0.01f);
}

TEST_GPU(particles, deterministic_world_geometry_and_collision)
{
    gpu_test::TestEngine te;
    if (!te.init(160, 120, false, false)) { CHECK(false); return; }
    te.addCamera(Math::Vec3(0, 2.0f, 5.0f), Math::Vec3(0, 0.7f, 0), 50.0f);
    te.engine.render().settings().show_skybox = false;
    te.engine.render().settings().use_ibl = false;
    ECS::World &world = te.engine.world();
    ECS::Entity ground = world.createEntity("particle_test_ground");
    world.addComponent<ECS::TransformComponent>(ground);
    ECS::RigidBodyComponent body; body.type = ECS::BodyType::Static;
    world.addComponent<ECS::RigidBodyComponent>(ground, body);
    ECS::ColliderComponent plane; plane.shape = ECS::ColliderShape::Plane;
    world.addComponent<ECS::ColliderComponent>(ground, plane);
    ECS::Entity emitter = world.createEntity("particle_test_emitter");
    world.addComponent<ECS::TransformComponent>(emitter).position = Math::Vec3(0, 1.5f, 0);
    ECS::ParticleEmitterComponent config;
    config.capacity = 48; config.one_shot = true; config.emission_rate = 0.0f;
    config.shape = ECS::EmissionShape::Sphere; config.shape_radius = 0.75f;
    config.speed_min = config.speed_max = 0.1f; config.direction = Math::Vec3(0, 1, 0);
    config.gravity = Math::Vec3(0, -9.81f, 0); config.lifetime_min = config.lifetime_max = 3.0f;
    config.base_size = 0.15f; config.collision_enabled = true; config.collision_radius = 0.04f;
    config.bounce = 0.2f; config.seed = 123;
    config.color_gradient = {{0.0f, {0.2f, 0.8f, 1.0f, 1.0f}}, {1.0f, {0.1f, 0.2f, 0.8f, 0.0f}}};
    world.addComponent<ECS::ParticleEmitterComponent>(emitter, config);
    for (int i = 0; i < 55; ++i) world.update(1.0f / 60.0f);
    te.engine.tick();
    const auto *runtime = world.getComponent<ECS::ParticleEmitterComponent>(emitter);
    CHECK(runtime && runtime->emitted == 48);
    CHECK(runtime && runtime->collisions > 0);
    CHECK(te.engine.render().stats().particles > 0);
    gpu_test::Image image;
    CHECK(te.capture(image));
    CHECK(image.valid());
    const std::string debug_image = std::string("/tmp/genesis_particles_") + RHI::backendTypeName(gpu_test::g_backend) + ".png";
    ResourceIO::writeImagePNG(debug_image, image.width, image.height, image.rgba.data());
    GEN_LOG_INFO("[particles] capture luminance %.6f, image %s", image.averageLuminance(), debug_image.c_str());
    CHECK(image.averageLuminance() > 0.005f);
    Particles::ParticleSystem system;
    system.restart(world, emitter);
    world.update(1.0f / 60.0f);
    CHECK(runtime && runtime->alive_count == 48);
}

TEST_GPU(resize, dynamic_resize_with_framegraph_skinning_and_particles)
{
    gpu_test::TestEngine te;
    if (!te.init(240, 160, false, false)) { CHECK(false); return; }
    te.addCamera(Math::Vec3(0, 2.0f, 5.5f), Math::Vec3(0, 1.0f, 0), 48.0f);
    auto &settings = te.engine.render().settings();
    settings.framegraph = true;
    settings.fg_shadows = settings.shadows_enabled = true;
    settings.fg_ssao = true;
    settings.fg_bloom = true;

    const std::string path = gpu_test::assetPath("models/genesis_humanoid.glb");
    std::shared_ptr<ModelData> model = ResourceIO::loadModel(path);
    ECS::Entity character = te.engine.spawnModel(model, "resize_character", Math::Vec3(-0.6f, 0.0f, 0.0f), 1.0f);
    CHECK(character.valid());
    if (Animation::AnimationPlayer *player = te.engine.animation().player(te.engine.world(), character))
        player->play("Walk");

    ECS::Entity fx = te.engine.world().createEntity("resize_fx");
    te.engine.world().addComponent<ECS::TransformComponent>(fx).position = Math::Vec3(0.7f, 0.8f, 0.0f);
    ECS::ParticleEmitterComponent pcfg;
    Particles::applyPreset(pcfg, Particles::ParticlePreset::Magic);
    pcfg.prewarm = 0.5f;
    te.engine.world().addComponent<ECS::ParticleEmitterComponent>(fx, pcfg);

    const uint32_t kSizes[][2] = {{240, 160}, {320, 200}, {160, 112}, {288, 192}};
    for (const auto &sz : kSizes)
    {
        te.engine.render().resize(sz[0], sz[1]);
        te.engine.tick();
        te.engine.tick();
        gpu_test::Image img;
        CHECK(te.capture(img));
        CHECK_EQ(img.width, sz[0]);
        CHECK_EQ(img.height, sz[1]);
        CHECK(img.averageLuminance() > 0.01f);
    }
}
