#include "test_gpu_utils.hpp"
#include "renderer/material_graph.hpp"
#include "scene/scene_loader.hpp"
#include "scene/surface_fx_json.hpp"
#include "script/script_system.hpp"

using namespace Genesis;
using namespace Genesis::Render;
using namespace gpu_test;

namespace
{
    Image frame(Engine &engine, float dt = 0.f)
    {
        Image image;
        CHECK(engine.render().renderAndCapture(engine.world(), dt, image.rgba, image.width, image.height));
        CHECK(image.valid());
        return image;
    }
}

TEST(m34, layer_opt_in_and_curve_roundtrip)
{
    Material m;
    m.fx.dissolve = .4f;
    CHECK(!m.usesSurfaceFx() && !m.usesPhysicalLayout() && !m.isTransparent());
    m.fx.layer = true;
    CHECK(m.usesSurfaceLayer() && m.usesPhysicalLayout() && !m.isTransparent());
    m.fx.distortion = .04f;
    CHECK(m.isTransparent());
    m.fx.layer = false;
    CHECK(!m.isTransparent());
    m.fx = Scene::readSurfaceFx({{"fx_layer", true}, {"fx_duration", 2}, {"fx_loop", true},
                                 {"fx_curve", {{1, 0}, {-1, -2}, {.5, .4}, {.5, 2}, {"bad", 0}}},
                                 {"fx_strength", .8}, {"fresnel", 1}});
    CHECK_EQ(m.fx.curve.size(), 3u);
    CHECK_NEAR(m.fx.sample(0), 0.f, .0001f);
    CHECK_NEAR(m.fx.sample(.5f), .4f, .0001f);
    CHECK_NEAR(m.fx.sample(1), .8f, .0001f);
    CHECK_NEAR(m.fx.sample(3), .8f, .0001f);
    Material copy;
    copy.copyFrom(m);
    copy.fx.loop = false;
    CHECK_NEAR(copy.fx.sample(3), 0.f, .0001f);
    nlohmann::json j;
    Scene::writeSurfaceFx(j, m.fx);
    auto restored = Scene::readSurfaceFx(j);
    CHECK(restored.layer && restored.loop && restored.duration == 2 && restored.curve.size() == 3);
    CHECK_NEAR(restored.sample(3.5f), .4f, .0001f);
    m.shading = MaterialShading::SurfaceFx;
    CHECK(!m.usesSurfaceLayer() && !m.usesPhysicalLayout() && m.isTransparent());
    j["fx_curve"].clear();
    for (int i = 0; i < 64; ++i) j["fx_curve"].push_back({i / 64.f, .5f});
    CHECK_EQ(Scene::readSurfaceFx(j).curve.size(), SurfaceFx::max_keys);
}

TEST_GPU(m34, base_models_lua_animation_and_replay)
{
    TestEngine te;
    if (!te.init(480, 270, false, true)) return;
    auto &engine = te.engine;
    auto &rs = engine.render();
    CHECK(Scene::loadFromFile(engine, assetPath("scenes/surface_layers_lab.scene.json"), GENESIS_ASSET_DIR).ok);
    auto metal = rs.scene().findMaterial("Cobalt FX"), cloth = rs.scene().findMaterial("Velvet FX");
    auto skin = rs.scene().findMaterial("Amber FX");
    if (!metal || !cloth || !skin) { CHECK(false); return; }
    CHECK(engine.script().executeString(R"LUA(
        local m = renderer:findMaterial("Cobalt FX")
        assert(m.fx_layer and m.fx_loop and m.fx_duration == 4)
        m.fx_strength = -1
        assert(m.fx_strength == 0)
        m.fx_strength = 2
        assert(m.fx_strength == 1)
    )LUA", "=m34"));
    engine.world().update(1.f / 60.f);
    rs.previewSurfaceFx(1.f);
    const auto live = frame(engine);
    CHECK(rs.pipelineWarmup().requested && !rs.pipelineWarmup().warm.failed);
    CHECK_EQ(rs.pipelineWarmup().first.created, 0u);
    CHECK_EQ(rs.stats().surface_layer_draws, 3u);
    CHECK_EQ(rs.stats().background_captures, 0u);
    CHECK_EQ(rs.stats().surface_fx_depth_passes, 0u);
    CHECK_EQ(rs.stats().transparent_items, 0u);
    const auto calls = rs.stats().draw_calls;
    CHECK(live.countAbove(.45f) > 4000);
    CHECK(live.maxAbsDifference(frame(engine, 1.25f)) < .005f);
    rs.previewSurfaceFx(.1f);
    CHECK(live.meanAbsDifference(frame(engine)) > .002f);
    rs.previewSurfaceFx(1.f);
    CHECK(live.maxAbsDifference(frame(engine)) < .005f);
    for (const auto &m : {metal, cloth, skin})
    {
        m->fx.layer = false;
        auto off = frame(engine);
        CHECK_EQ(rs.stats().draw_calls, calls);
        CHECK_EQ(rs.stats().surface_layer_draws, 2u);
        CHECK(live.meanAbsDifference(off) > .0006f);
        m->fx.layer = true;
        m->fx.strength = 0.f;
        // The FX shader must preserve the base BRDF, including SSS and cloth.
        CHECK(off.maxAbsDifference(frame(engine)) < .009f);
        m->fx.strength = 1.f;
    }
    CHECK(live.maxAbsDifference(frame(engine)) < .005f);
    const auto saved = Scene::saveToText(engine, GENESIS_ASSET_DIR);
    CHECK(Scene::loadFromText(engine, saved, GENESIS_ASSET_DIR).ok);
    CHECK_EQ(rs.surfaceTime(), 0.f);
    auto reloaded = rs.scene().findMaterial("Cobalt FX");
    CHECK(reloaded && reloaded->fx.layer && reloaded->fx.curve.size() == 3 && reloaded->fx.duration == 4);
}

TEST_GPU(m34, graph_and_screen_inputs)
{
    TestEngine te;
    if (!te.init(480, 270)) return;
    auto &engine = te.engine;
    auto &rs = engine.render();
    CHECK(Scene::loadFromFile(engine, assetPath("scenes/surface_fx_lab.scene.json"), GENESIS_ASSET_DIR).ok);
    auto warp = rs.scene().findMaterial("Warp"), mist = rs.scene().findMaterial("Mist");
    auto halo = rs.scene().findMaterial("Halo"), ember = rs.scene().findMaterial("Ember");
    if (!warp || !mist || !halo || !ember) { CHECK(false); return; }
    for (auto &m : {warp, mist, halo, ember}) m->fx.layer = true;
    warp->shading = MaterialShading::BlinnPhong;
    mist->shading = MaterialShading::Default;
    halo->shading = MaterialShading::Unlit;
    ember->shading = MaterialShading::CookTorrance;
    engine.world().update(1.f / 60);
    const auto lit = frame(engine);
    CHECK_EQ(rs.stats().surface_layer_draws, 4u);
    CHECK_EQ(rs.stats().surface_fx_fallbacks, 0u);
    CHECK_EQ(rs.stats().background_captures, 1u);
    CHECK_EQ(rs.stats().surface_fx_depth_passes, 1u);
    mist->fx.depth_fade = 0;
    CHECK(frame(engine).meanAbsDifference(lit) > .0001f);
    CHECK_EQ(rs.stats().surface_fx_depth_passes, 0u);
    mist->fx.depth_fade = .6f;
    ember->fx.distortion = .04f;
    ember->transmission = .4f;
    ember->fx.depth_fade = .5f;
    rs.settings().framegraph = true;
    rs.resize(361, 215);
    const auto shared = frame(engine);
    CHECK_EQ(rs.stats().background_captures, 1u);
    CHECK_EQ(rs.stats().surface_fx_fallbacks, 0u);
    CHECK_EQ(rs.stats().feedback_skips, 0u);
    CHECK(shared.maxAbsDifference(frame(engine)) < .005f);
    MaterialGraph g;
    g.nodes = {{1, "color", {}, {}, {.1f, 1.f, .08f}}};
    g.outputs[0] = 1;
    std::string error;
    halo->setGraph(compileMaterialGraph(g, error));
    CHECK(halo->usesGraph());
    const auto graph = frame(engine);
    CHECK(graph.meanAbsDifference(shared) > .0005f);
    CHECK(halo->has_graph_binding);
    halo->fx.dissolve = 1;
    CHECK(graph.meanAbsDifference(frame(engine)) > .001f);
    CHECK_EQ(rs.stats().surface_layer_draws, 3u);
    CHECK(rs.previewMaterialNode(halo, 1, error));
    auto preview = frame(engine);
    CHECK_EQ(rs.stats().surface_layer_draws, 4u);
    CHECK(preview.meanAbsDifference(frame(engine)) > .001f);
    halo->fx.dissolve = 0;
    CHECK(graph.maxAbsDifference(frame(engine)) < .005f);
    halo->setGraph(nullptr);
    CHECK(shared.maxAbsDifference(frame(engine)) < .005f);
}

TEST_GPU(m34, dissolve_casts_matching_shadows)
{
    TestEngine te;
    if (!te.init(320, 200)) return;
    auto &engine = te.engine;
    auto &rs = engine.render();
    auto &s = rs.settings();
    s.show_skybox = s.use_ibl = s.taa_enabled = false;
    s.shadow_map_size = 512;
    s.shadow_cascades = 2;
    s.shadow_max_distance = 24.f;
    s.shadow_strength = 1.f;
    te.addCamera({0, 5, 8}, {0, 0, 0});
    te.addDirectionalLight({-.9f, -.85f, 0.f}, Math::Color::white(), 3.f);
    MaterialData matte;
    matte.metallic_factor = 0;
    matte.roughness_factor = .85f;
    te.addMesh(Procedural::wrapMesh(Procedural::makeBox(2.f, 2.f, 2.f), matte, "caster"), {1.5f, 2, 0}, 1, "caster");
    te.addMesh(Procedural::wrapMesh(Procedural::makePlane(30.f, 30.f), matte, "floor"), {0, 0, 0}, 1, "floor");
    auto caster = rs.scene().createMaterial("caster layer");
    auto &world = engine.world();
    world.getComponent<ECS::MeshComponent>(world.findEntity("caster"))->material_overrides = {caster->index};
    caster->fx.layer = true;
    caster->fx.dissolve = 1;
    caster->fx.curve = {{0, 0}, {1, 1}};
    caster->fx.noise_scale = 4;
    world.update(1.f / 60.f);
    for (bool fg : {false, true})
    {
        s.framegraph = fg;
        s.fg_shadows = true;
        auto shadow = [&](float time) {
            rs.previewSurfaceFx(time);
            s.shadows_enabled = true;
            const auto on = frame(engine);
            if (time < 1.f) CHECK(rs.stats().surface_layer_shadow_draws > 0);
            else CHECK_EQ(rs.stats().surface_layer_shadow_draws, 0u);
            s.shadows_enabled = false;
            const auto off = frame(engine);
            // Compare only the receiver to the left of the caster.
            double diff = 0;
            if (on.valid() && off.valid())
                for (unsigned y = 0; y < on.height; ++y)
                    for (unsigned x = 0; x < on.width / 2; ++x)
                        diff += off.luminance(x, y) - on.luminance(x, y);
            return diff;
        };
        double full = shadow(0), partial = shadow(.55f), gone = shadow(1);
        std::printf("  Receiver shadow: full %.2f partial %.2f gone %.2f\n", full, partial, gone);
        CHECK(full > 10 && partial > gone + 1 && partial < full - 1);
        CHECK(std::abs(gone) < 1.);
        CHECK_NEAR(shadow(0), full, .05);
    }
}
