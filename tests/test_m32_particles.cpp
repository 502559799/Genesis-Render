#include "test_gpu_utils.hpp"
#include "particles/particle_system.hpp"
#include "scene/scene_loader.hpp"

using namespace Genesis;
using namespace gpu_test;

namespace
{
    using Emitter = ECS::ParticleEmitterComponent;
    using Mode = ECS::ParticleRenderMode;
    constexpr float dt = 1.f / 60.f;

    Image draw(Engine &engine)
    {
        Image image;
        CHECK(engine.render().renderAndCapture(engine.world(), 0, image.rgba, image.width, image.height));
        CHECK(image.valid());
        return image;
    }
}

TEST(m32, old_and_new_assets)
{
    Emitter e;
    auto old = Particles::saveEmitterConfig(e);
    CHECK(old.find("mesh_source") == std::string::npos && old.find("soft_distance") == std::string::npos);
    for (uint32_t mode = 0; mode <= 4; ++mode)
    {
        Mode parsed;
        CHECK(Particles::parseParticleRenderMode(Particles::particleRenderModeName(Mode(mode)), parsed));
        CHECK_EQ(parsed, Mode(mode));
        CHECK(Particles::loadEmitterConfig("{\"version\":1,\"render_mode\":" + std::to_string(mode) + "}", e));
        CHECK_EQ(e.render_mode, Mode(mode));
    }
    CHECK(!Particles::loadEmitterConfig(R"({"version":1,"render_mode":5})", e));
    CHECK(Particles::loadEmitterConfig(R"({"version":1,"render_mode":"mesh","mesh_source":"Ring","soft_distance":0.52})", e));
    const auto saved = Particles::saveEmitterConfig(e);
    CHECK(Particles::loadEmitterConfig(old, e));
    CHECK(e.mesh_source.empty() && e.soft_distance == 0 && e.render_mode == Mode::Billboard);
    CHECK(Particles::loadEmitterConfig(saved, e));
    CHECK(e.mesh_source == "Ring" && e.render_mode == Mode::Mesh);
    CHECK_NEAR(e.soft_distance, .52f, 1e-6);
    Particles::ParticleSystem system;
    system.initialize(nullptr, true);
    e.gpu_simulation = true;
    e.sheet_columns = 8; // retained for switching back to a billboard
    e.blend_mode = ECS::BlendMode::Additive;
    CHECK(!system.gpuFallbackReason(e));
    e.blend_mode = ECS::BlendMode::Alpha;
    CHECK(system.gpuFallbackReason(e));
}

TEST_GPU(m32, lab_paused_switches_and_resize)
{
    TestEngine te;
    if (!te.init(480, 270)) return;
    auto &engine = te.engine;
    auto &world = engine.world();
    auto &rs = engine.render();
    CHECK(Scene::loadFromFile(engine, assetPath("scenes/particle_surface_lab.scene.json"), GENESIS_ASSET_DIR).ok);
    const auto saved = Scene::saveToText(engine, GENESIS_ASSET_DIR);
    world.clear();
    CHECK(Scene::loadFromText(engine, saved, GENESIS_ASSET_DIR).ok);
    auto *a = world.getComponent<Emitter>(world.findEntity("A / Mesh"));
    auto *b = world.getComponent<Emitter>(world.findEntity("B / Hard"));
    auto *c = world.getComponent<Emitter>(world.findEntity("C / Soft"));
    if (!a || !b || !c) { CHECK(false); return; }
    CHECK(a->mesh_source == "Ring Geometry" && a->render_mode == Mode::Mesh);
    CHECK(b->soft_distance == 0 && c->soft_distance == .52f && b->seed == c->seed);
    const bool gpu = engine.device()->info().supports_compute;
    world.update(dt);
    const Image soft = draw(engine);
    CHECK(rs.pipelineWarmup().requested && !rs.pipelineWarmup().warm.failed);
    CHECK_EQ(rs.pipelineWarmup().first.created, 0u);
    CHECK_EQ(rs.pipelineWarmup().first.failed, 0u);
    CHECK(soft.countAbove(.45f) > 500);
    CHECK_EQ(rs.stats().particle_dispatches, gpu ? 3u : 0u);
    CHECK_EQ(rs.stats().particle_fallbacks, gpu ? 0u : 3u);
    CHECK_EQ(rs.stats().particle_mesh_draws, 1u);
    CHECK_EQ(rs.stats().particle_mesh_fallbacks, 0u);
    CHECK_EQ(rs.stats().particle_depth_passes, 1u);
    CHECK_EQ(rs.stats().particle_depth_fallbacks, 0u);
    CHECK(rs.stats().soft_particles > 15 && rs.stats().mesh_particles > 20);
    c->soft_distance = 0;
    const Image hard = draw(engine);
    CHECK_EQ(rs.stats().particle_dispatches, 0u);
    CHECK_EQ(rs.stats().particle_depth_passes, 0u);
    CHECK_EQ(rs.stats().soft_particles, 0u);
    if (!hard.valid() || !soft.valid() || hard.rgba.size() != soft.rgba.size()) return;
    size_t changed = 0, outside = 0;
    for (uint32_t y = 0; y < hard.height; ++y)
        for (uint32_t x = 0; x < hard.width; ++x)
            if (std::abs(hard.luminance(x, y) - soft.luminance(x, y)) > .02f)
            {
                if (x <= hard.width * .59f) ++outside;
                ++changed;
            }
    CHECK(changed > 50);
    CHECK_EQ(outside, 0u);
    c->soft_distance = .52f;
    CHECK(draw(engine).maxAbsDifference(soft) < .005f);
    CHECK_EQ(rs.stats().particle_upload_bytes, 0u);
    a->mesh_source.clear();
    const auto cube = draw(engine);
    CHECK_EQ(rs.stats().particle_mesh_fallbacks, 0u);
    CHECK(cube.meanAbsDifference(soft) > .0001f);
    a->mesh_source = "missing";
    CHECK(draw(engine).maxAbsDifference(cube) < .005f);
    CHECK_EQ(rs.stats().particle_mesh_fallbacks, 1u);
    a->mesh_source = "Ring Geometry";
    rs.settings().framegraph = true;
    rs.resize(409, 213);
    const auto resized = draw(engine);
    CHECK(resized.width == 409 && resized.height == 213 && resized.countAbove(.45f) > 300);
    CHECK_EQ(rs.stats().particle_depth_passes, 1u);
    CHECK_EQ(rs.stats().particle_mesh_fallbacks, 0u);
    CHECK(draw(engine).maxAbsDifference(resized) < .005f);
}

TEST_GPU(m32, instancing_chunks_and_soft_mesh)
{
    TestEngine te;
    if (!te.init(320, 180)) return;
    auto &engine = te.engine;
    auto &world = engine.world();
    auto &rs = engine.render();
    te.addCamera({0, 0, 4}, {0, 0, 0});
    rs.settings().show_skybox = rs.settings().use_ibl = false;
    auto id = world.createEntity("debris");
    world.addComponent<ECS::TransformComponent>(id);
    auto &e = world.addComponent<Emitter>(id);
    e.render_mode = Mode::Mesh;
    e.blend_mode = ECS::BlendMode::Additive;
    e.emission_rate = e.speed_min = e.speed_max = 0;
    e.base_size = .08f;
    e.shape = ECS::EmissionShape::Sphere;
    world.update(0);
    const auto empty = draw(engine);
    Image cpu;
    for (bool request : {false, true})
    {
        const bool gpu = request && engine.device()->info().supports_compute;
        e.gpu_simulation = request;
        engine.particles().restart(world, id);
        CHECK_EQ(engine.particles().burst(world, id, 513), 513u);
        world.update(dt);
        const auto image = draw(engine);
        CHECK_EQ(rs.stats().mesh_particles, 513u);
        CHECK_EQ(rs.stats().particle_mesh_draws, gpu ? 1u : 3u);
        CHECK_EQ(rs.stats().gpu_particles, gpu ? 513u : 0u);
        CHECK(image.meanAbsDifference(empty) > .001f);
        if (!request) cpu = image;
        else
        {
            std::printf("  CPU/GPU mesh MAE %.8f\n", cpu.meanAbsDifference(image));
            CHECK(cpu.meanAbsDifference(image) < .0005f);
        }
        // No opaque surface here. Clear depth must never fade a particle.
        e.soft_distance = 10;
        CHECK(draw(engine).meanAbsDifference(image) < .0001f);
        CHECK_EQ(rs.stats().soft_particles, 513u);
        CHECK_EQ(rs.stats().particle_depth_passes, 1u);
        CHECK_EQ(rs.stats().particle_dispatches, 0u);
        e.soft_distance = 0;
    }
    e.gpu_simulation = false;
    engine.particles().restart(world, id);
    CHECK_EQ(engine.particles().burst(world, id, 513), 513u);
    Emitter other = e;
    other.seed = 7;
    auto id2 = world.createEntity("shards");
    world.addComponent<ECS::TransformComponent>(id2);
    world.addComponent<Emitter>(id2, other);
    engine.particles().restart(world, id2);
    CHECK_EQ(engine.particles().burst(world, id2, 513), 513u);
    world.update(dt);
    draw(engine);
    CHECK_EQ(rs.stats().mesh_particles, 1026u);
    CHECK_EQ(rs.stats().particle_mesh_draws, 6u);
}

TEST_GPU(m32, opaque_intersections_perspective_and_ortho)
{
    TestEngine te;
    if (!te.init(256, 256)) return;
    auto &engine = te.engine;
    auto &world = engine.world();
    auto &rs = engine.render();
    rs.settings().show_skybox = rs.settings().use_ibl = false;
    te.addCamera({0, 0, 5}, {0, 0, 0});
    auto *camera = world.getComponent<ECS::CameraComponent>(world.findEntity("camera"));
    if (!camera) { CHECK(false); return; }
    camera->ortho_size = 4;
    MaterialData dark;
    dark.base_color_factor = {.015f, .015f, .015f, 1};
    te.addMesh(Procedural::wrapMesh(Procedural::makeBox(8, 8, .04f), dark, "wall"), {0, 0, -.12f}, 1, "wall");
    auto id = world.createEntity("smoke");
    world.addComponent<ECS::TransformComponent>(id);
    auto &e = world.addComponent<Emitter>(id);
    e.texture = "builtin:soft";
    e.base_size = 1.5f;
    e.emission_rate = e.speed_min = e.speed_max = 0;
    e.start_rotation_max = 0;
    for (bool ortho : {false, true})
    {
        camera->orthographic = ortho;
        auto sample = [&](float z, float fade) {
            e.soft_distance = fade;
            engine.particles().restart(world, id);
            CHECK_EQ(engine.particles().spawnAt(world, id, {0, 0, z}, {0, 0, 0}, 1), 1u);
            world.update(dt);
            const auto image = draw(engine);
            CHECK_EQ(rs.stats().particle_depth_passes, fade > 0 ? 1u : 0u);
            return image.valid() ? image.luminance(image.width / 2, image.height / 2) : 0.f;
        };
        const float hidden = sample(-.5f, 0);
        CHECK_NEAR(sample(-.5f, 1), hidden, .01f);
        const float hard = sample(0, 0), soft = sample(0, 1), far = sample(1.5f, 1);
        std::printf("  ortho %d: hidden %.3f hard %.3f soft %.3f far %.3f\n", ortho, hidden, hard, soft, far);
        CHECK(hard > hidden + .35f);
        CHECK(soft > hidden + .03f && soft < hard - .1f);
        CHECK_NEAR(far, hard, .025f);
    }
    CHECK(Scene::loadFromText(engine, R"({"version":2,"entities":[{"name":"shorthand","components":{
        "particle_emitter":{"preset":"magic","render_mode":"mesh","mesh_source":"wall","soft_distance":0.3}}}]})",
        GENESIS_ASSET_DIR).ok);
    const auto *shortform = world.getComponent<Emitter>(world.findEntity("shorthand"));
    CHECK(shortform && shortform->render_mode == Mode::Mesh && shortform->mesh_source == "wall" &&
          shortform->soft_distance == .3f);
}

TEST_GPU(m32, custom_target_without_depth_and_restore)
{
    TestEngine te;
    if (!te.init(192, 128)) return;
    auto &engine = te.engine;
    auto &world = engine.world();
    auto &rs = engine.render();
    te.addCamera({0, 0, 4}, {0, 0, 0});
    rs.settings().show_skybox = rs.settings().use_ibl = false;
    auto id = world.createEntity("alpha mesh");
    world.addComponent<ECS::TransformComponent>(id);
    auto &e = world.addComponent<Emitter>(id);
    e.render_mode = Mode::Mesh;
    e.soft_distance = 1;
    e.emission_rate = e.speed_min = e.speed_max = 0;
    e.base_size = 1.5f;
    e.gpu_simulation = true; // alpha requires CPU ordering
    CHECK_EQ(engine.particles().burst(world, id, 1), 1u);
    world.update(dt);
    const auto forward = draw(engine);
    CHECK_EQ(rs.stats().particle_fallbacks, 1u);
    CHECK_EQ(rs.stats().soft_particles, 1u);
    CHECK_EQ(rs.stats().particle_depth_passes, 1u);
    auto target = rs.createRenderTexture("color only", 192, 128, false, false);
    CHECK(target && target->valid());
    if (!target || !target->valid()) return;
    auto cb = std::make_shared<Render::CommandBuffer>("no depth");
    cb->setRenderTarget(target);
    cb->clearRenderTarget(true, Math::Color::black(), false);
    cb->drawScene();
    cb->blit(Render::RenderTargetId::of(target), Render::RenderTargetId::backbuffer(), Render::PostEffect::None);
    rs.addCustomCommandBuffer(cb);
    rs.settings().pipeline_mode = Render::PipelineMode::Custom;
    auto image = draw(engine);
    CHECK_EQ(rs.stats().particle_depth_passes, 0u);
    CHECK_EQ(rs.stats().particle_depth_fallbacks, 1u);
    CHECK_EQ(rs.stats().soft_particles, 0u);
    CHECK_EQ(rs.stats().mesh_particles, 1u);
    CHECK(image.countAbove(.15f) > 300);
    e.soft_distance = 0;
    CHECK(image.maxAbsDifference(draw(engine)) < .005f);
    CHECK_EQ(rs.stats().particle_depth_fallbacks, 0u);
    rs.settings().pipeline_mode = Render::PipelineMode::Forward;
    e.soft_distance = 1;
    CHECK(draw(engine).maxAbsDifference(forward) < .005f);
    CHECK_EQ(rs.stats().particle_depth_passes, 1u);
}
