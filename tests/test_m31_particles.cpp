#include "test_gpu_utils.hpp"
#include "particles/particle_system.hpp"
#include "scene/scene_loader.hpp"
#include <cstring>

using namespace Genesis;
using namespace gpu_test;

namespace
{
    using Emitter = ECS::ParticleEmitterComponent;
    constexpr float dt = 1.f / 60.f;

    Emitter particles()
    {
        Emitter e;
        e.gpu_simulation = true;
        e.blend_mode = ECS::BlendMode::Additive;
        e.texture = "builtin:star";
        e.capacity = 97;
        e.emission_rate = 0;
        e.lifetime_min = e.lifetime_max = 1.21f;
        e.base_size = .24f;
        e.spread = 90;
        e.shape = ECS::EmissionShape::Sphere;
        e.shape_radius = .65f;
        e.angular_velocity = 2;
        e.gravity.y = -.7f;
        e.radial_acceleration = -.4f;
        e.vortex_strength = 2;
        e.turbulence = .36f;
        e.damping = .18f;
        e.color_gradient = {{0, {.2f, .6f, 1, 1}}, {.5f, {.8f, .4f, .1f, .7f}}, {1, {1, 0, .2f, .1f}}};
        e.size_curve = {{0, .8f}, {.3f, 1.4f}, {1, .1f}};
        e.velocity_curve = {{0, 1}, {1, .5f}};
        return e;
    }

    bool render(Engine &engine, Image &image)
    {
        // Re-render without ticking the world (multiple views / paused editor).
        return engine.render().renderAndCapture(engine.world(), 0, image.rgba, image.width, image.height);
    }

    // Test-only readback. A normal frame never maps the live buffer.
    void compare(Engine &engine, const Emitter &e, const std::vector<ECS::Particle> &expected)
    {
        using namespace RHI;
        auto *device = engine.device();
        auto *gpu = engine.render().gpuParticles().output(e.gpu.id);
        CHECK(gpu && e.alive_count && e.alive_count <= expected.size());
        if (!gpu || !e.alive_count || e.alive_count > expected.size()) return;
        BufferDesc desc;
        desc.memory_usage = MemoryUsage::GpuToCpu;
        desc.usage = uint32_t(BufferUsageFlagBits::TransferDst);
        desc.size = e.alive_count * 80;
        auto *staging = device->createBuffer(desc);
        CHECK(staging);
        if (!staging) return;
        auto *cmd = device->createCommandBuffer(CommandBufferUsage::OneTimeSubmit);
        cmd->begin(CommandBufferUsage::OneTimeSubmit);
        cmd->bufferBarrier(gpu, BufferAccess::ShaderWrite, BufferAccess::TransferRead);
        cmd->copyBufferToBuffer(gpu, 0, staging, 0, desc.size);
        cmd->bufferBarrier(staging, BufferAccess::TransferWrite, BufferAccess::HostRead);
        cmd->end();
        device->submitAndWait(cmd);
        device->destroyCommandBuffer(cmd);
        auto *data = static_cast<const uint8_t *>(staging->map(0, desc.size));
        CHECK(data);
        if (data)
        {
            float err = 0;
            for (uint32_t i = 0; i < e.alive_count; ++i)
            {
                const auto &p = expected[i];
                float actual[14];
                std::memcpy(actual, data + i * 80, sizeof(actual));
                float reference[] = {p.position.x, p.position.y, p.position.z, p.size,
                                     p.velocity.x, p.velocity.y, p.velocity.z, p.lifetime,
                                     p.color.r, p.color.g, p.color.b, p.color.a, p.rotation, p.angular_velocity};
                for (int j = 0; j < 14; ++j)
                    err = std::isfinite(actual[j]) ? std::max(err, std::abs(actual[j] - reference[j])) : INFINITY;
            }
            staging->unmap();
            std::printf("  %u particles: max CPU/GPU state error %.8f\n", e.alive_count, err);
            CHECK(err < .0002f);
        }
        device->destroyBuffer(staging);
    }
}

TEST(m31, legacy_assets_and_fallback)
{
    Emitter e = particles();
    const auto saved = Particles::saveEmitterConfig(e);
    CHECK(Particles::loadEmitterConfig(R"({"version":1})", e));
    CHECK(!e.gpu_simulation && !e.gpu.id);
    CHECK(Particles::saveEmitterConfig(e).find("gpu_simulation") == std::string::npos);
    CHECK(Particles::loadEmitterConfig(saved, e));
    CHECK(e.gpu_simulation);
    Particles::ParticleSystem system;
    system.initialize(nullptr, false);
    CHECK(system.gpuFallbackReason(e));
    system.initialize(nullptr, true);
    CHECK(!system.gpuFallbackReason(e));
    auto unsupported = [&](auto set) {
        auto edited = e;
        set(edited);
        CHECK(system.gpuFallbackReason(edited));
    };
    unsupported([](Emitter &x) { x.local_coords = true; });
    unsupported([](Emitter &x) { x.collision_enabled = true; });
    unsupported([](Emitter &x) { x.trail_enabled = true; });
    unsupported([](Emitter &x) { x.sub_emitters.resize(1); });
    unsupported([](Emitter &x) { x.blend_mode = ECS::BlendMode::Alpha; });
    unsupported([](Emitter &x) { x.sheet_columns = 2; });
    unsupported([](Emitter &x) { x.render_mode = ECS::ParticleRenderMode::StretchedBillboard; });
    unsupported([](Emitter &x) { x.color_gradient.resize(9); });
    unsupported([](Emitter &x) { x.capacity = 131073; });
    unsupported([](Emitter &x) { x.prewarm = 4; });
}

TEST_GPU(m31, fixed_steps_instancing_and_restart)
{
    TestEngine te;
    if (!te.init(320, 180)) { CHECK(false); return; }
    auto &engine = te.engine;
    auto &world = engine.world();
    auto &rs = engine.render();
    const bool compute = engine.device()->info().supports_compute;
    te.addCamera({.7f, .9f, 3.2f}, {0, 0, 0});
    rs.settings().show_skybox = rs.settings().use_ibl = false;
    auto id = world.createEntity("particles");
    world.addComponent<ECS::TransformComponent>(id);
    auto &e = world.addComponent<Emitter>(id, particles());
    e.gpu_simulation = false;
    world.update(0);
    Image empty, reference, actual;
    CHECK(render(engine, empty));
    for (bool gpu : {false, true})
    {
        e.gpu_simulation = gpu;
        engine.particles().restart(world, id);
        CHECK_EQ(engine.particles().burst(world, id, 68), 68u);
        world.update(4 * dt);
        CHECK_EQ(engine.particles().spawnAt(world, id, {.3f, .1f, 0}, {.1f, 0, .2f}, 45), 29u);
        world.update(6 * dt);
        CHECK_EQ(e.alive_count, 97u);
        CHECK_EQ(e.dropped, 16u);
        CHECK(render(engine, gpu ? actual : reference));
        CHECK_EQ(rs.stats().particle_batches, 1u);
        CHECK_EQ(rs.stats().particle_dispatches, gpu && compute ? 1u : 0u);
        CHECK_EQ(rs.stats().particle_fallbacks, gpu && !compute ? 1u : 0u);
        CHECK_EQ(rs.stats().gpu_particles, gpu && compute ? 97u : 0u);
        CHECK(e.particles.empty() == (gpu && compute));
        if (!gpu) continue;
        CHECK(!e.gpu_failed);
        CHECK(actual.meanAbsDifference(empty) > .001f);
        const auto mae = actual.meanAbsDifference(reference);
        std::printf("  CPU/GPU image MAE %.8f\n", mae);
        CHECK(mae < .0005f);
        if (compute)
        {
            // Same seed and birth offsets, simulated separately on the CPU.
            ECS::World cpu;
            Particles::ParticleSystem system;
            system.initialize();
            auto other = cpu.createEntity("reference");
            auto &ref = cpu.addComponent<Emitter>(other, particles());
            ref.gpu_simulation = false;
            system.burst(cpu, other, 68);
            system.update(cpu, 4 * dt);
            system.spawnAt(cpu, other, {.3f, .1f, 0}, {.1f, 0, .2f}, 45);
            system.update(cpu, 6 * dt);
            compare(engine, e, ref.particles);
            Image held;
            CHECK(render(engine, held));
            CHECK_EQ(rs.stats().particle_dispatches, 0u);
            CHECK_EQ(rs.stats().particle_upload_bytes, 0u);
            CHECK(held.maxAbsDifference(actual) < .005f);
            world.update(dt);
            system.update(cpu, dt);
            CHECK(render(engine, actual));
            CHECK_EQ(rs.stats().particle_upload_bytes, 496u);
            compare(engine, e, ref.particles);
        }
    }

    const uint64_t stream = e.gpu.id;
    e.enabled = false;
    world.update(dt);
    CHECK(render(engine, actual));
    CHECK_EQ(rs.stats().gpu_particles, 0u);
    e.enabled = true;
    e.trail_enabled = true;
    world.update(dt);
    CHECK(!e.gpu.id && !e.particles.empty());
    CHECK(render(engine, actual));
    CHECK_EQ(rs.stats().particle_fallbacks, 1u);
    CHECK(!rs.gpuParticles().output(stream));
    e.trail_enabled = false;
    e.one_shot = true;
    e.lifetime_min = e.lifetime_max = .07f;
    engine.particles().restart(world, id);
    world.update(dt);
    CHECK(render(engine, actual));
    CHECK_EQ(e.alive_count, e.capacity);
    if (compute) CHECK(e.gpu.id && stream != e.gpu.id);
    world.update(5 * dt);
    CHECK(render(engine, actual));
    CHECK_EQ(e.alive_count, 0u);
    CHECK_EQ(rs.stats().particle_dispatches, 0u);
    CHECK(engine.particles().finished(world, id));
}

TEST_GPU(m31, scene_prewarm_recycle_and_compaction)
{
    TestEngine te;
    if (!te.init(480, 270)) { CHECK(false); return; }
    auto &engine = te.engine;
    auto &world = engine.world();
    const bool compute = engine.device()->info().supports_compute;
    CHECK(Scene::loadFromFile(engine, assetPath("scenes/gpu_particles_lab.scene.json"), GENESIS_ASSET_DIR).ok);
    auto a = world.findEntity("CPU / Vortex"), b = world.findEntity("GPU / Vortex");
    auto *cpu = world.getComponent<Emitter>(a), *gpu = world.getComponent<Emitter>(b);
    if (!cpu || !gpu) { CHECK(false); return; }
    CHECK(!cpu->gpu_simulation && gpu->gpu_simulation);
    world.update(dt);
    Image image;
    CHECK(render(engine, image));
    CHECK(image.countAbove(.45f) > 500);
    CHECK_EQ(engine.render().stats().gpu_particle_emitters, compute ? 1u : 0u);
    CHECK_EQ(engine.render().stats().particle_dispatches, compute ? 1u : 0u);
    CHECK_EQ(engine.render().stats().particle_fallbacks, compute ? 0u : 1u);
    CHECK(gpu->expired > 0 && gpu->alive_count > 4000);
    CHECK(gpu->gpu.steps.empty() && gpu->gpu.births.empty());
    const auto stream = gpu->gpu.id;
    Emitter duplicate = *gpu;
    CHECK(!duplicate.gpu.id);
    for (int i = 0; i < 12; ++i)
    {
        world.update(dt);
        CHECK(render(engine, image));
        CHECK_EQ(gpu->alive_count, cpu->alive_count);
        CHECK_EQ(engine.render().stats().gpu_particles, compute ? gpu->alive_count : 0u);
        CHECK(!gpu->gpu_failed);
        if (compute) CHECK_EQ(engine.render().stats().particle_upload_bytes, 3060u);
    }
    // Scrub through five seconds without rendering. The previous GPU stream
    // and the oldest pending births expire while the timeline advances.
    for (int i = 0; i < 20; ++i) world.update(.25f);
    CHECK_EQ(cpu->fixed_steps, gpu->fixed_steps);
    CHECK(!gpu->gpu_failed && gpu->gpu.steps.size() <= 256);
    // Compare compacted, unordered GPU survivors against the CPU output at
    // exactly the same camera and world-space origin, with no other emitter.
    cpu->enabled = false;
    CHECK(render(engine, image));
    auto config = Particles::saveEmitterConfig(*gpu);
    CHECK(Particles::loadEmitterConfig(config, *gpu));
    gpu->gpu_simulation = false;
    world.update(13 * dt);
    for (int i = 0; i < 20; ++i) world.update(.25f);
    Image reference;
    CHECK(render(engine, reference));
    CHECK(!engine.render().gpuParticles().output(stream));
    std::printf("  Compacted image MAE %.8f\n", image.meanAbsDifference(reference));
    CHECK(image.meanAbsDifference(reference) < .0005f);
    CHECK(Scene::loadFromText(engine, R"({"version":2,"entities":[{"name":"shorthand","components":{
        "particle_emitter":{"gpu_simulation":true,"additive":true,"prewarm":0.1,"preset":"magic"}}}]})",
        GENESIS_ASSET_DIR).ok);
    auto *shortform = world.getComponent<Emitter>(world.findEntity("shorthand"));
    CHECK(shortform && shortform->gpu_simulation);
}
