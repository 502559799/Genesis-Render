#include "test_gpu_utils.hpp"
#include "scene/scene_loader.hpp"
#include "scene/surface_fx_json.hpp"
#include "script/script_system.hpp"

using namespace Genesis;
using namespace gpu_test;
using namespace Genesis::Render;

namespace
{
    Image drawFx(Engine &engine, float dt = 0)
    {
        Image image;
        CHECK(engine.render().renderAndCapture(engine.world(), dt, image.rgba, image.width, image.height));
        CHECK(image.valid());
        return image;
    }

    // Each control must change its own fixture without changing neighbouring
    // columns. Compare RGB, since the glow and grid can have equal luminance.
    void changedOnly(const Image &before, const Image &after, int column)
    {
        CHECK(before.width == 480 && before.height == 270 && before.rgba.size() == after.rgba.size());
        if (!before.valid() || before.rgba.size() != after.rgba.size()) return;
        int changed = 0, outside = 0;
        for (size_t i = 0; i < before.rgba.size(); i += 4)
        {
            int diff = 0;
            for (int c = 0; c < 3; ++c) diff = std::max(diff, std::abs(int(before.rgba[i+c]) - after.rgba[i+c]));
            if (diff < 6) continue;
            int x = int(i / 4 % before.width);
            if (std::abs(x - (95 + 97 * column)) > 48) ++outside;
            ++changed;
        }
        std::printf("  effect %d: %d changed, %d outside\n", column, changed, outside);
        CHECK(changed > 150);
        CHECK_EQ(outside, 0);
    }
}

TEST(m33, surface_config_defaults_and_limits)
{
    nlohmann::json j = nlohmann::json::object();
    Scene::writeSurfaceFx(j, {});
    CHECK(j.empty());
    Material m;
    m.fx = Scene::readSurfaceFx({{"distortion", .5}, {"dissolve", -.5}, {"edge_color", {3, .8, .1}},
                                 {"edge_width", .13}, {"fresnel", 4}, {"fresnel_power", 0},
                                 {"noise_scale", 5}, {"flow_speed", -3}, {"depth_fade", .7}});
    CHECK_EQ(m.fx.distortion, .25f);
    CHECK_EQ(m.fx.dissolve, 0.f);
    CHECK_EQ(m.fx.fresnel_power, .1f);
    CHECK(!m.isTransparent());
    m.shading = MaterialShading::SurfaceFx;
    CHECK(m.isTransparent() && !m.usesGraph() && !m.transmits());
    m.transmission = 1;
    CHECK(!m.transmits());
    Material copy;
    copy.copyFrom(m);
    CHECK(copy.fx.fresnel == 4 && copy.fx.depth_fade == .7f);
    Scene::writeSurfaceFx(j, copy.fx);
    auto restored = Scene::readSurfaceFx(j);
    CHECK(restored.flow_speed == -3 && restored.noise_scale == 5 && restored.edge_width == .13f);
    CHECK(restored.edge_color.r == 3 && restored.edge_color.b == .1f);
}

TEST_GPU(m33, isolated_controls_animation_and_shared_inputs)
{
    TestEngine te;
    if (!te.init(480, 270, false, true)) return;
    auto &engine = te.engine;
    auto &rs = engine.render();
    auto &scene = rs.scene();
    CHECK(Scene::loadFromFile(engine, assetPath("scenes/surface_fx_lab.scene.json"), GENESIS_ASSET_DIR).ok);
    auto warp = scene.findMaterial("Warp"), ember = scene.findMaterial("Ember");
    auto halo = scene.findMaterial("Halo"), mist = scene.findMaterial("Mist");
    if (!warp || !ember || !halo || !mist) { CHECK(false); return; }
    CHECK(warp->shading == MaterialShading::SurfaceFx && warp->fx.distortion > 0);
    CHECK(ember->fx.dissolve > 0 && halo->fx.fresnel > 0 && mist->fx.depth_fade > 0);
    CHECK(engine.script().executeString(R"LUA(
        local m = renderer:createMaterial("Lua FX", "surface_fx")
        assert(m.shading == "surface_fx")
        m.distortion, m.dissolve, m.depth_fade = 0.4, -2, 200
        m.edge_color = color(20, 0.5, -1)
        assert(m.distortion == 0.25 and m.dissolve == 0 and m.depth_fade == 100)
        assert(renderer:findMaterial("Halo").fresnel > 3)
    )LUA", "=m33"));
    const auto luaMaterial = scene.findMaterial("Lua FX");
    CHECK(luaMaterial && luaMaterial->fx.edge_color.r == 16 && luaMaterial->fx.edge_color.g == .5f &&
          luaMaterial->fx.edge_color.b == 0);
    engine.world().update(1.f / 60);
    const auto reference = drawFx(engine);
    CHECK(rs.pipelineWarmup().requested && !rs.pipelineWarmup().warm.failed);
    CHECK_EQ(rs.pipelineWarmup().first.created, 0u);
    CHECK_EQ(rs.stats().surface_fx_draws, 4u);
    CHECK_EQ(rs.stats().background_captures, 1u);
    CHECK_EQ(rs.stats().surface_fx_depth_passes, 1u);
    CHECK_EQ(rs.stats().surface_fx_fallbacks, 0u);
    CHECK(reference.countAbove(.45f) > 3000);
    const auto distortion = warp->fx.distortion;
    warp->fx.distortion = 0;
    changedOnly(reference, drawFx(engine), 0);
    CHECK_EQ(rs.stats().background_captures, 0u);
    warp->fx.distortion = distortion;
    const auto threshold = ember->fx.dissolve;
    ember->fx.dissolve = 0;
    const auto intact = drawFx(engine);
    changedOnly(reference, intact, 1);
    ember->fx.dissolve = 1;
    const auto gone = drawFx(engine);
    CHECK_EQ(rs.stats().surface_fx_draws, 3u);
    changedOnly(intact, gone, 1);
    if (gone.valid()) CHECK(gone.luminance(192, 137) < .18f);
    ember->fx.dissolve = threshold;
    const auto light = halo->fx.fresnel;
    halo->fx.fresnel = 0;
    const auto dark = drawFx(engine);
    changedOnly(reference, dark, 2);
    if (dark.valid() && reference.valid())
    {
        CHECK_NEAR(reference.luminance(289, 137), dark.luminance(289, 137), .02f);
        CHECK(reference.luminance(322, 137) > dark.luminance(322, 137) + .25f);
    }
    halo->fx.fresnel = light;
    const auto fade = mist->fx.depth_fade;
    mist->fx.depth_fade = 0;
    changedOnly(reference, drawFx(engine), 3);
    CHECK_EQ(rs.stats().surface_fx_depth_passes, 0u);
    mist->fx.depth_fade = fade;
    CHECK(reference.maxAbsDifference(drawFx(engine)) < .005f);
    const auto moved = drawFx(engine, .75f);
    CHECK(reference.meanAbsDifference(moved) > .001f);
    CHECK(moved.maxAbsDifference(drawFx(engine)) < .005f);

    warp->fx.dissolve = mist->fx.dissolve = 1;
    drawFx(engine);
    CHECK_EQ(rs.stats().surface_fx_draws, 2u);
    CHECK_EQ(rs.stats().background_captures, 0u);
    CHECK_EQ(rs.stats().surface_fx_depth_passes, 0u);
    warp->fx.dissolve = mist->fx.dissolve = 0;
    halo->shading = MaterialShading::CookTorrance;
    halo->transmission = .8f;
    CHECK(halo->transmits());
    changedOnly(moved, drawFx(engine), 2);
    CHECK_EQ(rs.stats().surface_fx_draws, 3u);
    CHECK_EQ(rs.stats().background_captures, 1u);
    CHECK_EQ(rs.stats().feedback_skips, 0u);
    halo->shading = MaterialShading::SurfaceFx;
    halo->transmission = 0;
    CHECK(moved.maxAbsDifference(drawFx(engine)) < .005f);

    // Two distortion users and four depth readers, sharing one camera.
    mist->fx.distortion = .04f;
    warp->fx.depth_fade = ember->fx.depth_fade = halo->fx.depth_fade = .35f;
    rs.settings().framegraph = true;
    rs.resize(367, 211);
    const auto resized = drawFx(engine);
    CHECK(resized.width == 367 && resized.height == 211 && resized.countAbove(.45f) > 1000);
    CHECK_EQ(rs.stats().background_captures, 1u);
    CHECK_EQ(rs.stats().surface_fx_depth_passes, 1u);
    CHECK_EQ(rs.stats().surface_fx_fallbacks, 0u);
    CHECK_EQ(rs.stats().feedback_skips, 0u);
    CHECK(resized.maxAbsDifference(drawFx(engine)) < .005f);
    for (auto &m : {warp, ember, halo, mist}) m->shading = MaterialShading::Unlit;
    CHECK(drawFx(engine).meanAbsDifference(resized) > .005f);
    CHECK_EQ(rs.stats().surface_fx_draws, 0u);
    CHECK_EQ(rs.stats().background_captures, 0u);
    CHECK_EQ(rs.stats().surface_fx_depth_passes, 0u);
}

TEST_GPU(m33, depth_occlusion_and_custom_target)
{
    TestEngine te;
    if (!te.init(192, 128)) return;
    auto &engine = te.engine;
    auto &rs = engine.render();
    auto &world = engine.world();
    rs.settings().show_skybox = rs.settings().use_ibl = false;
    te.addCamera({0, 0, 5}, {0, 0, 0});
    auto *cam = world.getComponent<ECS::CameraComponent>(world.findEntity("camera"));
    MaterialData dark;
    dark.base_color_factor = {.004f, .004f, .004f, 1};
    te.addMesh(Procedural::wrapMesh(Procedural::makeBox(12, 9, .04f), dark, "wall"), {0,0,-.12f}, 1, "wall");
    te.addMesh(Procedural::wrapMesh(Procedural::makeBox(1.8f, 1.8f, .04f), dark, "fx"), {0,0,0}, 1, "fx");
    auto *mc = world.getComponent<ECS::MeshComponent>(world.findEntity("fx"));
    auto *tc = world.getComponent<ECS::TransformComponent>(world.findEntity("fx"));
    if (!mc || !tc || !cam) { CHECK(false); return; }
    auto mat = rs.scene().createMaterial("fx test");
    mc->material_overrides = {mat->index};
    mat->shading = MaterialShading::SurfaceFx;
    auto sample = [&](float z, float fade) {
        tc->position.z = z;
        tc->local_dirty = true;
        mat->fx.depth_fade = fade;
        world.update(1.f / 60.f);
        const auto image = drawFx(engine);
        return image.valid() ? image.luminance(96, 64) : -1.f;
    };
    for (bool ortho : {false, true})
    {
        cam->orthographic = ortho;
        cam->ortho_size = 4.f;
        float behind = sample(-.6f, 0);
        CHECK_NEAR(sample(-.6f, 1), behind, .01f);
        float hard = sample(0, 0), soft = sample(0, 1);
        CHECK(hard > behind + .5f && soft < hard - .1f && soft > behind + .05f);
        CHECK_NEAR(sample(1.3f, 1), hard, .01f);
    }
    auto rt = rs.createRenderTexture("fx color only", 192, 128, false, false);
    if (!rt || !rt->valid()) { CHECK(false); return; }
    auto cb = std::make_shared<CommandBuffer>("color only");
    cb->setRenderTarget(rt);
    cb->clearRenderTarget(true, Math::Color::black(), false);
    cb->drawScene();
    cb->blit(RenderTargetId::of(rt), RenderTargetId::backbuffer());
    rs.addCustomCommandBuffer(cb);
    rs.settings().pipeline_mode = PipelineMode::Custom;
    const auto fallback = drawFx(engine);
    CHECK_EQ(rs.stats().surface_fx_fallbacks, 1u);
    CHECK_EQ(rs.stats().surface_fx_depth_passes, 0u);
    CHECK(fallback.countAbove(.5f) > 200);
    mat->fx.depth_fade = 0;
    CHECK(fallback.maxAbsDifference(drawFx(engine)) < .005f);
    CHECK_EQ(rs.stats().surface_fx_fallbacks, 0u);
}
