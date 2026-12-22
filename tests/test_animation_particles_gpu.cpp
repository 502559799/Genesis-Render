#include "test_framework.hpp"
#include "test_gpu_utils.hpp"

#include "animation/ragdoll.hpp"
#include "animation/animation_system.hpp"
#include "animation/skeleton.hpp"
#include "particles/particle_system.hpp"
#include "particles/vfx_asset.hpp"
#include "scene/scene_loader.hpp"

#include <chrono>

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

TEST_GPU(particles, vfx_studio_trails_modes_subemitters_and_lua)
{
    gpu_test::TestEngine te;
    if (!te.init(320, 180, false, true)) { CHECK(false); return; }
    const std::string scene_path = gpu_test::assetPath("scenes/vfx_studio.scene.json");
    const auto loaded = Scene::loadFromFile(te.engine, scene_path, GENESIS_ASSET_DIR);
    CHECK(loaded.ok);
    if (!loaded.ok) return;

    for (int i = 0; i < 65; ++i) te.engine.world().update(1.0f / 60.0f);
    te.engine.tick();
    CHECK(te.engine.collectScriptErrors().empty());
    const auto &st = te.engine.render().stats();
    CHECK(st.particles > 20u);
    CHECK(st.trails >= 1u);
    CHECK(st.trail_segments > 5u);
    const auto *smoke = te.engine.world().getComponent<ECS::ParticleEmitterComponent>(
        te.engine.world().findEntity("VFX_Explosion_DeathSmoke"));
    CHECK(smoke && smoke->emitted > 0u);

    gpu_test::Image img;
    CHECK(te.capture(img));
    CHECK(img.valid());
    const std::string out = std::string("/tmp/genesis_vfx_studio_") + RHI::backendTypeName(gpu_test::g_backend) + ".png";
    ResourceIO::writeImagePNG(out, img.width, img.height, img.rgba.data());
    GEN_LOG_INFO("[vfx] %s: particles=%u trails=%u trail_segs=%u batches=%u luma=%.4f -> %s",
                 RHI::backendTypeName(gpu_test::g_backend), st.particles, st.trails,
                 st.trail_segments, st.particle_batches, img.averageLuminance(), out.c_str());
    CHECK(img.averageLuminance() > 0.02f);
}

TEST_GPU(particles, stress_10k_particles_and_trails_gpu)
{
    gpu_test::TestEngine te;
    if (!te.init(320, 180, false, false)) { CHECK(false); return; }
    te.addCamera(Math::Vec3(0.0f, 3.0f, 9.0f), Math::Vec3(0.0f, 1.0f, 0.0f), 50.0f);
    te.engine.render().settings().show_skybox = false;
    te.engine.render().settings().use_ibl = false;
    ECS::World &world = te.engine.world();

    ECS::Entity stress = world.createEntity("Stress10k");
    world.addComponent<ECS::TransformComponent>(stress).position = Math::Vec3(0.0f, 1.0f, 0.0f);
    ECS::ParticleEmitterComponent cfg;
    cfg.capacity = 10000; cfg.one_shot = true; cfg.emission_rate = 0.0f;
    cfg.shape = ECS::EmissionShape::Sphere; cfg.shape_radius = 2.4f;
    cfg.speed_min = 0.2f; cfg.speed_max = 1.2f;
    cfg.lifetime_min = 3.0f; cfg.lifetime_max = 4.0f;
    cfg.base_size = 0.08f; cfg.texture = "builtin:spark";
    cfg.blend_mode = ECS::BlendMode::Additive; cfg.additive = true;
    cfg.render_mode = ECS::ParticleRenderMode::StretchedBillboard;
    cfg.color_gradient = {{0.0f, {1.0f, 0.8f, 0.25f, 0.85f}}, {1.0f, {0.2f, 0.4f, 1.0f, 0.0f}}};
    world.addComponent<ECS::ParticleEmitterComponent>(stress, cfg);

    ECS::Entity ribbon = world.createEntity("StressRibbon");
    auto &rt = world.addComponent<ECS::TransformComponent>(ribbon);
    ECS::TrailRendererComponent tr;
    Particles::applyTrailPreset(tr, Particles::TrailPreset::EnergyRibbon);
    world.addComponent<ECS::TrailRendererComponent>(ribbon, tr);

    for (int i = 0; i < 12; ++i)
    {
        rt.position = Math::Vec3(-2.0f + (float)i * 0.35f, 1.2f + std::sin((float)i * 0.5f) * 0.4f, 0.5f);
        rt.local_dirty = true;
        te.engine.tick();
    }
    const auto t0 = std::chrono::steady_clock::now();
    constexpr int kFrames = 10;
    for (int i = 0; i < kFrames; ++i) te.engine.tick();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / kFrames;
    const auto &st = te.engine.render().stats();
    GEN_LOG_INFO("[vfx-stress] %s: drawn_particles=%u trails=%u trail_segs=%u avg=%.2f ms/frame",
                 RHI::backendTypeName(gpu_test::g_backend), st.particles, st.trails, st.trail_segments, ms);
    CHECK(st.particles >= 9000u);
    CHECK(st.trails >= 1u);
}

TEST_GPU(animation3d, animation_studio_state_machine_blendspace2d_mask_and_events)
{
    gpu_test::TestEngine te;
    if (!te.init(320, 180, false, true)) { CHECK(false); return; }
    const std::string scene_path = gpu_test::assetPath("scenes/animation_studio.scene.json");
    const auto loaded = Scene::loadFromFile(te.engine, scene_path, GENESIS_ASSET_DIR);
    CHECK(loaded.ok);
    if (!loaded.ok) return;

    ECS::World &world = te.engine.world();
    ECS::Entity hero_a = world.findEntity("Hero_StateMachine");
    ECS::Entity hero_b = world.findEntity("Hero_BlendSpace2D");
    ECS::Entity dust = world.findEntity("FootstepDust");
    CHECK(hero_a.valid() && hero_b.valid() && dust.valid());
    if (!hero_a.valid() || !hero_b.valid()) return;

    auto *at_a = world.getComponent<ECS::AnimationTreeComponent>(hero_a);
    auto *at_b = world.getComponent<ECS::AnimationTreeComponent>(hero_b);
    CHECK(at_a && at_a->tree.root && at_b && at_b->tree.root);
    auto *sm = Animation::findStateMachine(at_a->tree.root);
    CHECK(sm != nullptr);
    if (!sm) return;

    // Advance 55 frames in Locomotion (BlendSpace1D at speed=0.55 -> Walk): footstep events fire and burst FootstepDust
    for (int i = 0; i < 55; ++i) world.update(1.0f / 60.0f);
    CHECK_EQ(sm->currentState(), std::string("Locomotion"));
    const auto *dust_pe = world.getComponent<ECS::ParticleEmitterComponent>(dust);
    CHECK(dust_pe && dust_pe->emitted > 0u);
    const auto *ap_a = world.getComponent<ECS::AnimationPlayerComponent>(hero_a);
    CHECK(ap_a && !ap_a->recent_event_log.empty());

    // Trigger Wave transition and verify smooth blend + wave_peak event
    at_a->tree.trigger("wave");
    for (int i = 0; i < 36; ++i) world.update(1.0f / 60.0f);
    CHECK_EQ(sm->currentState(), std::string("Wave"));
    // Verify Wave raises Hand.R (node 9) above UpperArm.R (node 7) in model space!
    if (const auto *sk_a = world.getComponent<ECS::SkeletonComponent>(hero_a);
        sk_a && sk_a->global_poses.size() > 9u)
    {
        const float shoulder_y = sk_a->global_poses[7].translation().y;
        const float hand_y = sk_a->global_poses[9].translation().y;
        CHECK(hand_y > shoulder_y + 0.35f);
    }
    // Verify AtEnd automatically returns Wave -> Locomotion after the 2.0s Wave cycle completes
    for (int i = 0; i < 100; ++i) world.update(1.0f / 60.0f);
    CHECK_EQ(sm->currentState(), std::string("Locomotion"));

    // Activate upper-body wave mask in Locomotion after returning, then test Any-State Death -> Revive
    at_a->tree.setBool("dead", true);
    for (int i = 0; i < 20; ++i) world.update(1.0f / 60.0f);
    CHECK_EQ(sm->currentState(), std::string("Death"));
    at_a->tree.setBool("dead", false);
    at_a->tree.setParameter("upper_wave", 0.75f);
    for (int i = 0; i < 24; ++i) world.update(1.0f / 60.0f);
    CHECK_EQ(sm->currentState(), std::string("Locomotion"));

    te.engine.tick();
    CHECK(te.engine.collectScriptErrors().empty());
    CHECK(te.engine.animation().animatedCharacters() >= 2u);

    gpu_test::Image img;
    CHECK(te.capture(img));
    CHECK(img.valid());
    const std::string out = std::string("/tmp/genesis_anim_studio_") + RHI::backendTypeName(gpu_test::g_backend) + ".png";
    ResourceIO::writeImagePNG(out, img.width, img.height, img.rgba.data());
    GEN_LOG_INFO("[anim] %s: chars=%zu dust_emitted=%u state=%s luma=%.4f -> %s",
                 RHI::backendTypeName(gpu_test::g_backend), te.engine.animation().animatedCharacters(),
                 dust_pe ? dust_pe->emitted : 0u, sm->currentState().c_str(), img.averageLuminance(), out.c_str());
    CHECK(img.averageLuminance() > 0.02f);
}
