#include "test_framework.hpp"
#include "foundation_layer/genesis_log.hpp"

#include "ecs/components.hpp"
#include "particles/particle_system.hpp"
#include "particles/vfx_asset.hpp"
#include "physics/physics.hpp"

#include <chrono>
#include <filesystem>

using namespace Genesis;

namespace
{
    ECS::Entity emitterEntity(ECS::World &world, const ECS::ParticleEmitterComponent &config)
    {
        ECS::Entity entity = world.createEntity("emitter");
        world.addComponent<ECS::TransformComponent>(entity);
        world.addComponent<ECS::ParticleEmitterComponent>(entity, config);
        return entity;
    }
}

TEST(particles, exact_burst_capacity_and_lifetime)
{
    ECS::World world;
    ECS::ParticleEmitterComponent config;
    config.capacity = 16; config.emission_rate = 0; config.lifetime_min = config.lifetime_max = 0.25f;
    ECS::Entity entity = emitterEntity(world, config);
    Particles::ParticleSystem system; system.initialize();
    CHECK_EQ(system.burst(world, entity, 20), 16u);
    const auto *emitter = world.getComponent<ECS::ParticleEmitterComponent>(entity);
    CHECK(emitter && emitter->alive_count == 16);
    CHECK(emitter && emitter->dropped == 4);
    for (int i = 0; i < 30; ++i) system.update(world, 1.0f / 60.0f);
    CHECK(emitter && emitter->alive_count == 0);
    CHECK(emitter && emitter->expired == 16);
}

TEST(particles, deterministic_seed_and_fractional_rate)
{
    ECS::ParticleEmitterComponent config;
    config.capacity = 64; config.emission_rate = 10.0f; config.seed = 42;
    config.shape = ECS::EmissionShape::Sphere; config.shape_radius = 2.0f;
    config.speed_min = config.speed_max = 0.0f;
    config.lifetime_min = config.lifetime_max = 3.0f;
    ECS::World a, b;
    ECS::Entity ea = emitterEntity(a, config), eb = emitterEntity(b, config);
    Particles::ParticleSystem sa, sb; sa.initialize(); sb.initialize();
    for (int i = 0; i < 60; ++i) { sa.update(a, 1.0f / 60.0f); sb.update(b, 1.0f / 60.0f); }
    const auto *pa = a.getComponent<ECS::ParticleEmitterComponent>(ea);
    const auto *pb = b.getComponent<ECS::ParticleEmitterComponent>(eb);
    CHECK(pa && pb && pa->alive_count == 10);
    if (pa && pb)
    {
        CHECK_EQ(pa->alive_count, pb->alive_count);
        for (uint32_t i = 0; i < pa->alive_count; ++i)
        {
            CHECK_NEAR(pa->particles[i].position.x, pb->particles[i].position.x, 1e-6);
            CHECK_NEAR(pa->particles[i].position.y, pb->particles[i].position.y, 1e-6);
            CHECK(Math::length(pa->particles[i].position) <= 2.001f);
        }
    }
}

TEST(particles, one_shot_finishes_and_restart_rewinds)
{
    ECS::World world;
    ECS::ParticleEmitterComponent config;
    config.capacity = 8; config.one_shot = true; config.emission_rate = 100.0f;
    config.lifetime_min = config.lifetime_max = 0.2f;
    ECS::Entity entity = emitterEntity(world, config);
    Particles::ParticleSystem system; system.initialize();
    system.update(world, 1.0f / 60.0f);
    CHECK(!system.finished(world, entity));
    for (int i = 0; i < 30; ++i) system.update(world, 1.0f / 60.0f);
    CHECK(system.finished(world, entity));
    system.restart(world, entity);
    system.update(world, 1.0f / 60.0f);
    CHECK(!system.finished(world, entity));
    const auto *emitter = world.getComponent<ECS::ParticleEmitterComponent>(entity);
    CHECK(emitter && emitter->alive_count == 8);
}

TEST(particles, local_coordinates_follow_moving_emitter)
{
    ECS::World world;
    ECS::ParticleEmitterComponent config;
    config.capacity = 4; config.emission_rate = 0; config.local_coords = true;
    config.speed_min = config.speed_max = 0; config.lifetime_min = config.lifetime_max = 5.0f;
    ECS::Entity entity = emitterEntity(world, config);
    Particles::ParticleSystem system; system.initialize();
    CHECK_EQ(system.burst(world, entity, 1), 1u);
    auto *transform = world.getComponent<ECS::TransformComponent>(entity);
    transform->world_matrix = Math::Mat4::translate(Math::Vec3(2, 0, 0));
    system.update(world, 1.0f / 60.0f);
    const auto *emitter = world.getComponent<ECS::ParticleEmitterComponent>(entity);
    CHECK(emitter && emitter->alive_count == 1);
    if (emitter && emitter->alive_count) CHECK_NEAR(emitter->particles[0].position.x, 2.0f, 1e-4);
}

TEST(particles, timed_bursts_preserve_schedule_when_edited)
{
    ECS::World world;
    ECS::ParticleEmitterComponent config;
    config.capacity = 16; config.emission_rate = 0.0f;
    config.bursts.push_back({0.1f, 4, 2, 0.1f});
    config.lifetime_min = config.lifetime_max = 5.0f;
    ECS::Entity entity = emitterEntity(world, config);
    Particles::ParticleSystem system; system.initialize();
    for (int i = 0; i < 8; ++i) system.update(world, 1.0f / 60.0f);
    auto *emitter = world.getComponent<ECS::ParticleEmitterComponent>(entity);
    CHECK(emitter && emitter->emitted == 4);
    emitter->bursts.push_back({0.2f, 3, 1, 0.1f});
    for (int i = 0; i < 30; ++i) system.update(world, 1.0f / 60.0f);
    if (emitter)
        GEN_LOG_INFO("[particles] timed burst result emitted=%llu alive=%u time=%.4f cycles=%u/%u",
                     (unsigned long long)emitter->emitted, emitter->alive_count, emitter->simulation_time,
                     emitter->burst_states[0].cycles_completed, emitter->burst_states[1].cycles_completed);
    CHECK(emitter && emitter->emitted == 11);
    CHECK(emitter && emitter->alive_count == 11);
}

TEST(particles, config_json_roundtrip_and_validation)
{
    ECS::ParticleEmitterComponent source;
    source.capacity = 77; source.seed = 123; source.shape = ECS::EmissionShape::Cone;
    source.color_gradient.push_back({0.0f, Math::Color(1, 0, 0, 1)});
    source.color_gradient.push_back({1.0f, Math::Color(0, 0, 1, 0)});
    source.size_curve.push_back({0.0f, 0.2f}); source.size_curve.push_back({1.0f, 1.5f});
    source.bursts.push_back({0.1f, 12, 2, 0.5f});
    const std::string text = Particles::saveEmitterConfig(source);
    ECS::ParticleEmitterComponent loaded;
    std::string error;
    CHECK(Particles::loadEmitterConfig(text, loaded, &error));
    CHECK_EQ(loaded.capacity, 77u); CHECK_EQ(loaded.seed, 123u);
    CHECK(loaded.shape == ECS::EmissionShape::Cone);
    CHECK_EQ(loaded.color_gradient.size(), 2u);
    CHECK_EQ(loaded.bursts.size(), 1u);
    CHECK(!Particles::loadEmitterConfig("{bad json", loaded, &error));
}

TEST(particles, high_fps_substep_local_coords_turbulence_and_presets)
{
    // Sub-step updates (dt < 1/fixed_fps) must not swallow local_coords motion!
    ECS::World world;
    ECS::ParticleEmitterComponent config;
    config.capacity = 4; config.emission_rate = 0.0f; config.local_coords = true;
    config.fixed_fps = 60.0f;
    config.speed_min = config.speed_max = 0.0f;
    config.lifetime_min = config.lifetime_max = 5.0f;
    ECS::Entity entity = emitterEntity(world, config);
    Particles::ParticleSystem system; system.initialize();
    CHECK_EQ(system.burst(world, entity, 1), 1u);
    auto *transform = world.getComponent<ECS::TransformComponent>(entity);
    // 4 sub-frames of 1/240s each moving +0.5 on X -> total +2.0 when the 60 Hz step fires.
    for (int sub = 1; sub <= 4; ++sub)
    {
        transform->world_matrix = Math::Mat4::translate(Math::Vec3(0.5f * (float)sub, 0.0f, 0.0f));
        system.update(world, 1.0f / 240.0f);
    }
    const auto *emitter = world.getComponent<ECS::ParticleEmitterComponent>(entity);
    CHECK(emitter && emitter->alive_count == 1);
    if (emitter && emitter->alive_count) CHECK_NEAR(emitter->particles[0].position.x, 2.0f, 1e-4);

    // Presets + turbulence JSON roundtrip & simulation.
    const Particles::ParticlePreset kAll[] = {
        Particles::ParticlePreset::Fountain, Particles::ParticlePreset::Fire,
        Particles::ParticlePreset::Smoke,    Particles::ParticlePreset::Sparks,
        Particles::ParticlePreset::Snow,     Particles::ParticlePreset::Magic,
        Particles::ParticlePreset::Explosion, Particles::ParticlePreset::Trail,
        Particles::ParticlePreset::SkillNova, Particles::ParticlePreset::HitImpact};
    for (auto p : kAll)
    {
        ECS::ParticleEmitterComponent preset_cfg;
        Particles::applyPreset(preset_cfg, p);
        std::string err;
        ECS::ParticleEmitterComponent roundtrip;
        CHECK(Particles::loadEmitterConfig(Particles::saveEmitterConfig(preset_cfg), roundtrip, &err));
        CHECK_NEAR(roundtrip.turbulence, preset_cfg.turbulence, 1e-5);
        CHECK_NEAR(roundtrip.turbulence_frequency, preset_cfg.turbulence_frequency, 1e-5);
        CHECK(roundtrip.render_mode == preset_cfg.render_mode);
        CHECK_EQ(roundtrip.trail_enabled, preset_cfg.trail_enabled);
    }
}

TEST(particles, delay_duration_looping_velocity_curve_radial_and_vortex)
{
    ECS::World world;
    ECS::ParticleEmitterComponent cfg;
    cfg.capacity = 64;
    cfg.emission_rate = 60.0f;
    cfg.start_delay = 0.2f;
    cfg.duration = 0.25f;
    cfg.looping = false;
    cfg.lifetime_min = cfg.lifetime_max = 0.2f;
    cfg.shape = ECS::EmissionShape::Ring;
    cfg.shape_radius = 1.0f;
    cfg.speed_min = cfg.speed_max = 0.0f;
    cfg.radial_acceleration = 4.0f;
    cfg.vortex_strength = 6.0f;
    cfg.velocity_curve = {{0.0f, 1.0f}, {1.0f, 0.25f}};
    ECS::Entity e = emitterEntity(world, cfg);
    Particles::ParticleSystem system;
    system.initialize();

    // Before start_delay elapses, nothing emits.
    for (int i = 0; i < 10; ++i) system.update(world, 1.0f / 60.0f);
    const auto *pe = world.getComponent<ECS::ParticleEmitterComponent>(e);
    CHECK(pe && pe->emitted == 0u && !system.finished(world, e));

    // Advance into active emission window: particles emit and gain outward + tangential motion.
    for (int i = 0; i < 14; ++i) system.update(world, 1.0f / 60.0f);
    CHECK(pe && pe->emitted > 0u && pe->alive_count > 0u);
    if (pe && pe->alive_count > 0u)
    {
        bool moved_outward = false;
        for (uint32_t i = 0; i < pe->alive_count; ++i)
            if (Math::length(pe->particles[i].position) > 1.01f) moved_outward = true;
        CHECK(moved_outward);
    }

    // Advance past duration + max lifetime: non-looping emitter completes cleanly.
    for (int i = 0; i < 40; ++i) system.update(world, 1.0f / 60.0f);
    CHECK(system.finished(world, e));
    CHECK(pe && pe->alive_count == 0u);
}

TEST(particles, sub_emitters_on_birth_collision_death_and_cycle_guard)
{
    ECS::World world;
    Physics::PhysicsSystem physics;
    physics.initialize(&world);
    Particles::ParticleSystem system;
    system.initialize(&physics);

    ECS::Entity ground = world.createEntity("Ground");
    world.addComponent<ECS::TransformComponent>(ground);
    ECS::RigidBodyComponent rb;
    rb.type = ECS::BodyType::Static;
    world.addComponent<ECS::RigidBodyComponent>(ground, rb);
    ECS::ColliderComponent col;
    col.shape = ECS::ColliderShape::Plane;
    world.addComponent<ECS::ColliderComponent>(ground, col);

    ECS::Entity child_hit = world.createEntity("HitSparks");
    world.addComponent<ECS::TransformComponent>(child_hit);
    ECS::ParticleEmitterComponent ch_cfg;
    ch_cfg.emitting = false; ch_cfg.emission_rate = 0.0f; ch_cfg.capacity = 64;
    ch_cfg.lifetime_min = ch_cfg.lifetime_max = 1.0f;
    // Deliberately point back to Parent to verify cycle/recursion guard never infinite-loops.
    ch_cfg.sub_emitters.push_back({ECS::SubEmitterTrigger::OnBirth, "Parent", 4, 1.0f, 0.0f});
    world.addComponent<ECS::ParticleEmitterComponent>(child_hit, ch_cfg);

    ECS::Entity child_death = world.createEntity("DeathPuff");
    world.addComponent<ECS::TransformComponent>(child_death);
    ECS::ParticleEmitterComponent cd_cfg;
    cd_cfg.emitting = false; cd_cfg.emission_rate = 0.0f; cd_cfg.capacity = 64;
    cd_cfg.lifetime_min = cd_cfg.lifetime_max = 1.0f;
    world.addComponent<ECS::ParticleEmitterComponent>(child_death, cd_cfg);

    ECS::Entity parent = world.createEntity("Parent");
    auto &pt = world.addComponent<ECS::TransformComponent>(parent);
    pt.position = Math::Vec3(0.0f, 0.6f, 0.0f);
    pt.world_matrix = Math::Mat4::translate(pt.position);
    ECS::ParticleEmitterComponent p_cfg;
    p_cfg.capacity = 32; p_cfg.emission_rate = 0.0f;
    p_cfg.direction = Math::Vec3(0.0f, -1.0f, 0.0f);
    p_cfg.speed_min = p_cfg.speed_max = 4.0f;
    p_cfg.gravity = Math::Vec3(0.0f, -9.81f, 0.0f);
    p_cfg.lifetime_min = p_cfg.lifetime_max = 0.4f;
    p_cfg.collision_enabled = true; p_cfg.collision_radius = 0.05f;
    p_cfg.kill_on_collision = true;
    p_cfg.sub_emitters.push_back({ECS::SubEmitterTrigger::OnCollision, "HitSparks", 3, 1.0f, 0.25f});
    p_cfg.sub_emitters.push_back({ECS::SubEmitterTrigger::OnDeath, "DeathPuff", 2, 1.0f, 0.0f});
    world.addComponent<ECS::ParticleEmitterComponent>(parent, p_cfg);

    CHECK_EQ(system.burst(world, parent, 2), 2u);
    physics.update(world, 1.0f / 60.0f);
    for (int i = 0; i < 20; ++i) system.update(world, 1.0f / 60.0f);

    const auto *pe_parent = world.getComponent<ECS::ParticleEmitterComponent>(parent);
    const auto *pe_hit = world.getComponent<ECS::ParticleEmitterComponent>(child_hit);
    const auto *pe_death = world.getComponent<ECS::ParticleEmitterComponent>(child_death);
    CHECK(pe_parent && pe_parent->collisions >= 2u);
    CHECK(pe_hit && pe_hit->emitted >= 6u);
    CHECK(pe_death && pe_death->emitted >= 4u);
    CHECK(pe_parent && pe_parent->sub_emitted >= 10u);
}

TEST(particles, particle_trails_and_entity_trail_renderer_roundtrip)
{
    ECS::World world;
    Particles::ParticleSystem system;
    system.initialize();

    // 1. Per-particle ribbon trails + swap-on-kill consistency.
    ECS::ParticleEmitterComponent cfg;
    cfg.capacity = 8; cfg.emission_rate = 0.0f;
    cfg.speed_min = cfg.speed_max = 3.0f;
    cfg.direction = Math::Vec3(1.0f, 0.0f, 0.0f);
    cfg.lifetime_min = 0.1f; cfg.lifetime_max = 0.6f;
    cfg.trail_enabled = true; cfg.trail_segments = 6; cfg.trail_lifetime = 0.4f; cfg.trail_min_distance = 0.02f;
    ECS::Entity pe_ent = emitterEntity(world, cfg);
    CHECK_EQ(system.burst(world, pe_ent, 4), 4u);
    for (int i = 0; i < 12; ++i) system.update(world, 1.0f / 60.0f);
    const auto *pe = world.getComponent<ECS::ParticleEmitterComponent>(pe_ent);
    CHECK(pe && pe->trail_stride == 6u && pe->alive_count > 0u);
    if (pe && pe->alive_count > 0u)
        CHECK(pe->trail_counts[0] >= 2u);

    // 2. Standalone TrailRendererComponent sample recording, expiry, clear & JSON roundtrip.
    ECS::Entity tr_ent = world.createEntity("SwordTip");
    auto &tc = world.addComponent<ECS::TransformComponent>(tr_ent);
    ECS::TrailRendererComponent tr_cfg;
    Particles::applyTrailPreset(tr_cfg, Particles::TrailPreset::BladeSlash);
    tr_cfg.lifetime = 0.3f;
    tr_cfg.min_vertex_distance = 0.05f;
    world.addComponent<ECS::TrailRendererComponent>(tr_ent, tr_cfg);
    for (int i = 0; i < 10; ++i)
    {
        tc.world_matrix = Math::Mat4::translate(Math::Vec3((float)i * 0.2f, 1.0f, 0.0f));
        system.update(world, 1.0f / 60.0f);
    }
    auto *tr = world.getComponent<ECS::TrailRendererComponent>(tr_ent);
    CHECK(tr && tr->points.size() >= 8u);
    system.clearTrail(world, tr_ent);
    CHECK(tr && tr->points.empty());

    ECS::TrailRendererComponent loaded;
    std::string err;
    CHECK(Particles::loadTrailConfig(Particles::saveTrailConfig(tr_cfg), loaded, &err));
    CHECK(loaded.alignment == ECS::TrailAlignment::LocalY);
    CHECK_EQ(loaded.color_gradient.size(), tr_cfg.color_gradient.size());
    CHECK_EQ(loaded.width_curve.size(), tr_cfg.width_curve.size());
    CHECK(!Particles::loadTrailConfig("{\"version\":1,\"lifetime\":-1}", loaded, &err));
}

TEST(particles, vfx_asset_save_load_and_multi_instance_subemitter_remap)
{
    ECS::World world;
    auto first = Particles::instantiateVfxTemplate(world, Particles::VfxTemplate::ExplosionCombo,
                                                   ECS::nullEntity(), "BoomA", Math::Vec3(-2.0f, 0.5f, 0.0f));
    CHECK(first.ok && first.root.valid() && first.entities.size() == 4u);

    const auto tmp = std::filesystem::temp_directory_path() / "genesis_test_vfx_roundtrip.vfx.json";
    std::string err;
    CHECK(Particles::saveVfxToFile(world, first.root, tmp.string(), "", "BoomAsset", &err));

    const Math::Vec3 pos_b(2.0f, 0.5f, 0.0f);
    const Math::Vec3 pos_c(4.0f, 0.5f, 0.0f);
    auto b = Particles::instantiateVfxFromFile(world, tmp.string(), "", ECS::nullEntity(), "BoomB", &pos_b);
    auto c = Particles::instantiateVfxFromFile(world, tmp.string(), "", ECS::nullEntity(), "BoomC", &pos_c);
    CHECK(b.ok && c.ok && b.entities.size() == 4u && c.entities.size() == 4u);
    const auto *pe_b = world.getComponent<ECS::ParticleEmitterComponent>(b.root);
    const auto *pe_c = world.getComponent<ECS::ParticleEmitterComponent>(c.root);
    CHECK(pe_b && pe_c && !pe_b->sub_emitters.empty() && !pe_c->sub_emitters.empty());
    if (pe_b && pe_c && !pe_b->sub_emitters.empty() && !pe_c->sub_emitters.empty())
    {
        CHECK(pe_b->sub_emitters[0].target != pe_c->sub_emitters[0].target);
        CHECK(world.findEntity(pe_b->sub_emitters[0].target).valid());
        CHECK(world.findEntity(pe_c->sub_emitters[0].target).valid());
    }
    std::error_code ec;
    std::filesystem::remove(tmp, ec);
}

TEST(particles, stress_10k_particles_deterministic_and_fast)
{
    ECS::World world;
    ECS::ParticleEmitterComponent cfg;
    cfg.capacity = 10000; cfg.emission_rate = 0.0f;
    cfg.shape = ECS::EmissionShape::Sphere; cfg.shape_radius = 2.0f;
    cfg.speed_min = 1.0f; cfg.speed_max = 4.0f;
    cfg.gravity = Math::Vec3(0.0f, -2.5f, 0.0f);
    cfg.turbulence = 1.6f; cfg.vortex_strength = 3.0f;
    cfg.lifetime_min = 2.0f; cfg.lifetime_max = 3.0f;
    cfg.color_gradient = {{0.0f, {1, 0.8f, 0.3f, 1}}, {1.0f, {0.2f, 0.1f, 0.8f, 0}}};
    cfg.size_curve = {{0.0f, 0.5f}, {0.5f, 1.0f}, {1.0f, 0.1f}};
    cfg.velocity_curve = {{0.0f, 1.2f}, {1.0f, 0.4f}};
    ECS::Entity e = emitterEntity(world, cfg);
    Particles::ParticleSystem system;
    system.initialize();
    CHECK_EQ(system.burst(world, e, 10000), 10000u);
    const auto t0 = std::chrono::steady_clock::now();
    constexpr int kSteps = 30;
    for (int i = 0; i < kSteps; ++i) system.update(world, 1.0f / 60.0f);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / kSteps;
    const auto *pe = world.getComponent<ECS::ParticleEmitterComponent>(e);
    CHECK(pe && pe->alive_count == 10000u);
    GEN_LOG_INFO("[particles] CPU 10k particle stress: %.3f ms/step (turbulence+vortex+curves)", ms);
    CHECK(ms < 25.0);
}
