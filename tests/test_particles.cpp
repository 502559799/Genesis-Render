#include "test_framework.hpp"
#include "foundation_layer/genesis_log.hpp"

#include "ecs/components.hpp"
#include "particles/particle_system.hpp"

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
        Particles::ParticlePreset::Snow,     Particles::ParticlePreset::Magic};
    for (auto p : kAll)
    {
        ECS::ParticleEmitterComponent preset_cfg;
        Particles::applyPreset(preset_cfg, p);
        std::string err;
        ECS::ParticleEmitterComponent roundtrip;
        CHECK(Particles::loadEmitterConfig(Particles::saveEmitterConfig(preset_cfg), roundtrip, &err));
        CHECK_NEAR(roundtrip.turbulence, preset_cfg.turbulence, 1e-5);
        CHECK_NEAR(roundtrip.turbulence_frequency, preset_cfg.turbulence_frequency, 1e-5);
    }
}
