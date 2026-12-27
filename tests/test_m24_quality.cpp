#include "test_gpu_utils.hpp"
#include "debug/frame_profile.hpp"
#include "renderer/effect_quality.hpp"
#include "scene/scene_loader.hpp"
#include <limits>

using namespace Genesis;
using namespace Genesis::Render;
using T = EffectTier;

TEST(m24, capacity_boundaries_and_manual_caps)
{
    auto tier = [](QualityDevice d) { return EffectQuality::resolve(T::Auto, d).effective; };
    CHECK(tier({}) == T::Medium);
    CHECK(tier({0, 16384, true}) == T::Medium);
    CHECK(tier({8192, 0, true}) == T::Medium);
    CHECK(tier({0, 4096, true}) == T::Low);
    CHECK(tier({4096, 16384, true}) == T::Low);
    CHECK(tier({4097, 16384, true}) == T::Medium);
    CHECK(tier({7679, 16384, true}) == T::Medium);
    CHECK(tier({7680, 16384, true}) == T::High);
    CHECK(tier({8192, 8192, true}) == T::Medium);
    CHECK(tier({8192, 16384, false}) == T::Medium);
    CHECK_EQ(EffectQuality::resolve(T::High, {2048, 1024, false}).atlasSize(4096), 1024u);
    CHECK_EQ(EffectQuality::resolve(T::Scene, {2048, 16384, false}).atlasSize(4096), 4096u);
    CHECK_EQ(EffectQuality::resolve(T::Low, {}).atlasSize(256), 256u);
    CHECK_EQ(EffectQuality::resolve(T::High, {}).atlasSize(4096), 2048u);
    for (auto t : {T::Inherit, T::Scene, T::Auto, T::Low, T::Medium, T::High})
        CHECK(parseTier(tierName(t)) == t);
    CHECK(parseTier("unexpected") == T::Inherit);
}

TEST(m24, sustained_load_only_caps_mobile_auto)
{
    const QualityDevice phone{5800, 16384, true, true};
    QualityCalibration c;
    CHECK(!c.observe(670, T::Medium));
    CHECK(!c.observe(680, T::Medium));
    CHECK(!c.observe(17, T::Medium));
    CHECK(!c.observe(680, T::Medium));
    CHECK(!c.observe(670, T::Medium));
    CHECK(c.observe(660, T::Medium));
    CHECK(!c.active());
    const auto limited = EffectQuality::resolve(T::Auto, phone, c.cap());
    CHECK(limited.effective == T::Low && limited.compact);
    CHECK(std::string_view(limited.reason) == "sustained_gpu_load");
    for (auto t : {T::Scene, T::Low, T::Medium, T::High})
    {
        const auto q = EffectQuality::resolve(t, phone, c.cap());
        CHECK(q.effective == t && q.compact == (t == T::Low));
    }
    CHECK(EffectQuality::resolve(T::Auto, {5800, 16384, true}, c.cap()).effective == T::Medium);
    c = {};
    for (int i = 0; i < 4; ++i) c.observe(80, T::High);
    CHECK(c.cap() == T::Medium);
    c = {};
    for (int i = 0; i < 8; ++i) c.observe(32, T::Medium);
    CHECK(!c.active() && c.cap() == T::High);
    c = {};
    for (int i = 0; i < 24; ++i) c.submitted();
    CHECK(!c.active() && c.cap() == T::High);
}

TEST(m24, sustained_gpu_overload_respects_resolution_policy)
{
    ResolutionController r;
    r.configure(true, .875f, .625f, 16.67f);
    for (double invalid : {0., -1., 1e10, std::numeric_limits<double>::quiet_NaN(),
                           std::numeric_limits<double>::infinity()})
    {
        CHECK(!r.sample(666) && !r.sample(666));
        CHECK(!r.sample(invalid));
    }
    CHECK(!r.sample(666) && !r.sample(16));
    CHECK_EQ(r.scale(), .875f);
    CHECK(!r.sample(666) && !r.sample(666) && r.sample(666));
    CHECK_EQ(r.scale(), .625f);
    for (int i = 0; i < 100; ++i) r.sample(6);
    CHECK_EQ(r.scale(), .875f);
    r.configure(false, .75f, .5f, 16.67f);
    for (int i = 0; i < 100; ++i) CHECK(!r.sample(666));
    CHECK_EQ(r.scale(), .75f);
}

TEST_GPU(m24, mobile_timing_queue_and_scene_reset)
{
    gpu_test::TestEngine te;
    if (!te.init(320, 180)) return;
    auto &rs = te.engine.render();
    rs.setQualityDefaults(T::Auto, 5800, true);
    for (bool dynamic : {false, true})
    {
        rs.resetResolution();
        rs.settings().dynamic_resolution = dynamic;
        gpu_test::Image out;
        CHECK(te.capture(out));
        CHECK(rs.effectQuality().effective == T::Medium);
        auto sample = [](double ms) {
            auto gpu = std::make_shared<Profile::GPU>();
            gpu->ms = ms;
            gpu->ready = true;
            return gpu;
        };
        auto pending = sample(654);
        pending->ready = false;
        rs.sampleResolution(pending);
        rs.sampleResolution(sample(660));
        rs.sampleResolution(sample(670));
        CHECK(rs.calibratingQuality());
        pending->ready = true;
        rs.sampleResolution(sample(675));
        CHECK(!rs.calibratingQuality());
        CHECK(te.capture(out));
        CHECK(rs.stats().quality.effective == T::Low && rs.stats().quality.compact);
        CHECK_EQ(rs.stats().scene_width, dynamic ? 160u : 320u);
        CHECK_EQ(rs.stats().output_width, 320u);
        CHECK_EQ(rs.settings().render_scale, 1.f);
        CHECK(rs.settings().effect_tier == T::Inherit);
    }
    CHECK(Scene::loadFromText(te.engine, R"({"version":2,"entities":[]})", GENESIS_ASSET_DIR).ok);
    CHECK(rs.calibratingQuality() && rs.effectQuality().effective == T::Medium);
}

TEST_GPU(m24, player_defaults_and_scene_round_trip)
{
    gpu_test::TestEngine te;
    if (!te.init(320, 180)) return;
    auto &engine = te.engine;
    auto &rs = engine.render();
    rs.setQualityDefaults(T::Low, 4096);
    const auto &s = rs.settings();
    for (auto t : {T::Scene, T::Auto, T::Medium, T::High, T::Inherit})
    {
        nlohmann::json doc = {{"version", 2}, {"entities", nlohmann::json::array()}};
        if (t != T::Inherit) doc["render"] = {{"quality_tier", tierName(t)}, {"render_scale", .75}};
        CHECK(Scene::loadFromText(engine, doc.dump(), GENESIS_ASSET_DIR).ok);
        CHECK(s.effect_tier == t);
        const auto q = rs.effectQuality();
        CHECK(q.requested == (t == T::Inherit ? T::Low : t));
        CHECK(q.effective == (t == T::Auto || t == T::Inherit ? T::Low : t));
        const auto saved = nlohmann::json::parse(Scene::saveToText(engine, GENESIS_ASSET_DIR));
        CHECK(saved.at("render").contains("quality_tier") == (t != T::Inherit));
        if (t != T::Inherit)
            CHECK(saved.at("render").at("quality_tier") == tierName(t));
        CHECK(engine.tick());
        CHECK_EQ(rs.stats().scene_width, t == T::Inherit ? 320u : 240u);
        CHECK_EQ(rs.stats().output_width, 320u);
        CHECK_EQ(rs.logicalWidth(), 320u);
        CHECK_EQ(rs.stats().reflection_steps, 0u);
    }
}

TEST_GPU(m24, mobile_ibl_and_compact_resolve_are_warmed)
{
    gpu_test::TestEngine te;
    if (!te.init(320, 180)) return;
    auto &rs = te.engine.render();
    rs.setQualityDefaults(T::Auto, 5800, true);
    std::string text;
    CHECK(ResourceIO::readFileText(gpu_test::assetPath("scenes/camera_lab.scene.json"), text));
    auto doc = nlohmann::json::parse(text);
    auto &r = doc["render"];
    r["quality_tier"] = "auto";
    r["prewarm_pipelines"] = r["volume_fog"] = r["ddgi"] = true;
    r["fog_density"] = .009;
    r["ddgi_strength"] = .18;
    r["cloud_speed"] = 0;
    CHECK(Scene::loadFromText(te.engine, doc.dump(), GENESIS_ASSET_DIR).ok);
    gpu_test::Image base, compact, restored;
    CHECK(te.capture(base));
    CHECK(rs.iblReady() && rs.stats().quality.effective == T::Medium);
    CHECK_EQ(rs.pipelineWarmup().warm.failed, 0u);
    CHECK_EQ(rs.pipelineWarmup().last.created, 0u);
    for (int i = 0; i < 3; ++i)
    {
        auto gpu = std::make_shared<Profile::GPU>();
        gpu->ms = 660.;
        gpu->ready = true;
        rs.sampleResolution(gpu);
    }
    CHECK(te.capture(compact));
    CHECK(rs.stats().quality.compact && rs.stats().quality.effective == T::Low);
    CHECK_EQ(rs.pipelineWarmup().last.created, 0u);
    CHECK_EQ(rs.pipelineWarmup().last.failed, 0u);
    CHECK(compact.averageLuminance() > .05f);
    CHECK(base.maxAbsDifference(compact) > 0.f);
    rs.settings().effect_tier = T::Medium;
    CHECK(te.capture(restored));
    CHECK(!rs.stats().quality.compact && rs.stats().quality.effective == T::Medium);
    CHECK_EQ(rs.pipelineWarmup().last.created, 0u);
    CHECK(restored.averageLuminance() > .05f);
}

TEST_GPU(m24, graph_overrides_switch_and_restore)
{
    gpu_test::TestEngine te;
    if (!te.init(480, 270)) return;
    auto &engine = te.engine;
    auto &rs = engine.render();
    auto &s = rs.settings();
    std::string scene;
    CHECK(ResourceIO::readFileText(gpu_test::assetPath("scenes/camera_lab.scene.json"), scene));
    auto doc = nlohmann::json::parse(scene);
    auto &render = doc["render"];
    auto &graph = render["pipeline_graph"];
    graph["nodes"][1]["mode"] = 2;
    graph["nodes"].push_back({{"id", 8}, {"type", "shadow_map"}, {"mode", 4}});
    graph["links"].push_back({{"from_node", 8}, {"to_node", 1}});
    render["shadow_cascades"] = 1; // Live node overrides this before capping.
    render["shadow_map_size"] = 1536;
    render["prewarm_pipelines"] = render["volume_fog"] = true;
    render["volume_steps"] = 40;
    render["fog_density"] = .01;
    render["cloud_speed"] = 0; // Hold the wind-driven fog noise fixed across captures.
    CHECK(Scene::loadFromText(engine, doc.dump(), GENESIS_ASSET_DIR).ok);
    gpu_test::Image reference, image;
    auto draw = [&](T t, gpu_test::Image &out, uint32_t atlas, uint32_t splits, uint32_t ssr, uint32_t volume) {
        s.effect_tier = t;
        CHECK(te.capture(out));
        const auto &f = rs.stats();
        CHECK(f.quality.effective == (t == T::Inherit ? T::Scene : t));
        CHECK_EQ(f.shadow_atlas, atlas);
        CHECK(rs.shadowMapTexture() && rs.shadowMapTexture()->width() == atlas);
        CHECK_EQ(f.shadow_cascades, splits);
        CHECK_EQ(f.reflection_steps, ssr);
        CHECK_EQ(f.volume_steps, volume);
        CHECK_EQ(f.scene_width, 480u);
        CHECK_EQ(f.output_width, 480u);
        CHECK_EQ(rs.pipelineWarmup().last.created, 0u);
        CHECK_EQ(rs.pipelineWarmup().last.failed, 0u);
        CHECK(out.averageLuminance() > .05f);
    };
    draw(T::Inherit, reference, 1536, 4, 96, 40);
    draw(T::Low, image, 512, 1, 32, 8);
    CHECK(reference.maxAbsDifference(image) > 0);
    auto *texture = rs.shadowMapTexture();
    draw(T::Low, image, 512, 1, 32, 8);
    CHECK(rs.shadowMapTexture() == texture);
    draw(T::Medium, image, 1024, 2, 64, 16);
    draw(T::High, image, 1536, 4, 96, 32);
    draw(T::Scene, image, 1536, 4, 96, 40);
    CHECK_EQ(reference.maxAbsDifference(image), 0.f);
    CHECK_EQ(s.shadow_map_size, 1536u);
    CHECK_EQ(s.shadow_cascades, 1u);
    CHECK_EQ(s.volume_steps, 40u);
    CHECK(rs.pipelineGraph().findNode(8) && rs.pipelineGraph().findNode(8)->mode == 4);
    CHECK(rs.pipelineGraph().findNode(2) && rs.pipelineGraph().findNode(2)->mode == 2);

    s.use_pipeline_graph = false;
    s.shadows_enabled = s.fg_shadows = s.ddgi = true;
    s.shadow_cascades = 4;
    s.probe_budget = 36;
    s.ddgi_strength = 1.f;
    s.effect_tier = T::Low;
    for (bool fg : {false, true})
    {
        s.framegraph = fg;
        CHECK(te.capture(image));
        CHECK_EQ(rs.stats().shadow_atlas, 512u);
        CHECK_EQ(rs.stats().shadow_cascades, 1u);
        CHECK_EQ(rs.stats().reflection_steps, 0u);
        CHECK_EQ(rs.stats().atmosphere.updated, 4u);
    }
    s.effect_tier = T::High;
    s.shadow_map_size = 256;
    s.shadow_cascades = 1;
    s.probe_budget = 2;
    s.volume_steps = 6;
    CHECK(te.capture(image));
    CHECK_EQ(rs.stats().shadow_atlas, 256u);
    CHECK_EQ(rs.stats().shadow_cascades, 1u);
    CHECK_EQ(rs.stats().atmosphere.updated, 2u);
    CHECK_EQ(rs.stats().volume_steps, 6u);
}
