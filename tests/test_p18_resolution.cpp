#include "test_gpu_utils.hpp"
#include "game/ui_layout.hpp"
#include "scene/scene_loader.hpp"
#include <filesystem>
#include <limits>

using namespace Genesis;
using namespace gpu_test;

TEST(p18_resolution, hysteresis_limits_and_invalid_samples)
{
    Render::ResolutionController c;
    CHECK(c.configure(true, 1.f, .68f, 10.f));
    CHECK(!c.sample(std::numeric_limits<double>::quiet_NaN()));
    CHECK(!c.sample(-1) && !c.sample(1000));
    CHECK(!c.sample(30));
    for (int i = 0; i < 50; ++i) c.sample(9.5);
    CHECK_EQ(c.scale(), 1.f);
    for (int i = 0; i < 150; ++i) c.sample(16);
    CHECK_EQ(c.scale(), .68f);
    for (int i = 0; i < 200; ++i) c.sample(4);
    CHECK_EQ(c.scale(), 1.f);
    c.configure(false, .2f, 1.f, 0);
    CHECK_EQ(c.scale(), .5f);
    CHECK_EQ(c.extent(1, c.scale()), 1u);
    CHECK_EQ(c.extent(641, c.scale()), 321u);
    CHECK_EQ(c.extent(641, std::numeric_limits<float>::infinity()), 641u);
}

TEST_GPU(p18_resolution, scene_roundtrip_legacy_and_custom)
{
    TestEngine te;
    if (!te.init(321, 181)) return;
    auto &rs = te.engine.render();
    auto &s = rs.settings();
    s.vrs_enabled = s.dynamic_resolution = true;
    s.min_render_scale = .625f;
    s.render_scale = .75f;
    s.target_gpu_ms = 8.f;
    const auto text = Scene::saveToText(te.engine, GENESIS_ASSET_DIR);
    CHECK(Scene::loadFromText(te.engine, R"({"version":2,"entities":[]})", GENESIS_ASSET_DIR).ok);
    CHECK(!s.vrs_enabled && !s.dynamic_resolution && s.render_scale == 1.f);
    CHECK(Scene::loadFromText(te.engine, text, GENESIS_ASSET_DIR).ok);
    CHECK(s.vrs_enabled && s.dynamic_resolution && s.min_render_scale == .625f);
    CHECK(s.target_gpu_ms == 8.f && s.render_scale == .75f);
    auto held = rs.hdrTarget();
    CHECK(te.engine.tick());
    CHECK(held == rs.hdrTarget() && held->width() == 241 && held->height() == 136);
    CHECK(rs.logicalWidth() == 321 && rs.logicalHeight() == 181);
    auto gen = held->generation();
    rs.resize(321, 181);
    CHECK(te.engine.tick());
    CHECK_EQ(gen, held->generation());
    rs.resetResolution();
    Image held_size;
    CHECK(te.capture(held_size));
    for (int i = 0; i < 8; ++i) rs.sampleResolution(nullptr);
    CHECK(te.capture(held_size));
    CHECK_EQ(std::string(rs.stats().resolution_source), std::string("no_gpu_timing"));
    CHECK_EQ(gen, held->generation());
    s.pipeline_mode = Render::PipelineMode::Custom;
    CHECK(te.engine.tick());
    CHECK(!rs.stats().vrs.active && rs.hdrTarget()->width() == 321);
}

namespace
{
    void saveCapture(const Image &image, const std::string &mode)
    {
        if (const char *dir = std::getenv("GENESIS_P18_CAPTURE_DIR"))
        {
            std::filesystem::create_directories(dir);
            const auto name = std::string(dir) + "/" + RHI::backendTypeName(g_backend) + "_" + mode + ".png";
            CHECK(ResourceIO::writeImagePNG(name, image.width, image.height, image.rgba.data()));
        }
    }

    void click(Engine &engine, const char *id)
    {
        auto &world = engine.world();
        auto *l = world.getComponent<ECS::UILayoutComponent>(Game::findUIEntity(world, id));
        CHECK(l && l->clip_rect.z > 0 && l->clip_rect.w > 0);
        if (!l) return;
        float x = l->clip_rect.x + l->clip_rect.z * 0.5f, y = l->clip_rect.y + l->clip_rect.w * 0.5f;
        engine.input().injectMouseMove(x, y);
        engine.input().injectMouseButton(0, true, x, y);
        CHECK(engine.tick());
        engine.input().injectMouseButton(0, false, x, y);
        CHECK(engine.tick());
    }
}

TEST_GPU(p18_resolution, focus_lab_clicks_pixels_history_and_graph)
{
    TestEngine te;
    if (!te.init(960, 540, false, true)) return;
    auto &engine = te.engine;
    auto &rs = engine.render();
    auto &s = rs.settings();
    const auto &info = engine.device()->info();
    auto result = Scene::loadFromFile(engine, assetPath("scenes/p18_resolution.scene.json"), GENESIS_ASSET_DIR);
    CHECK_MSG(result.ok, result.error.c_str());
    if (!result.ok) return;
    for (int i = 0; i < 3; ++i) CHECK(engine.tick());
    Image on, off, half;
    CHECK(te.capture(on));
    saveCapture(on, "rate");
    CHECK(on.averageLuminance() > .08f && on.countAbove(.6f) > 1000);
    auto rate = rs.stats().vrs;
    CHECK(s.vrs_enabled && rs.stats().vrs_requested && rate.active == info.supports_vrs);
    if (g_backend == RHI::BackendType::Metal && info.supports_vrs)
    {
        CHECK(rate.physical_width > 0 && rate.physical_width < on.width);
        CHECK(rate.physical_height > 0 && rate.physical_height < on.height);
    }
    if (g_backend == RHI::BackendType::OpenGL || g_backend == RHI::BackendType::WebGPU)
        CHECK(!rate.active);
    std::printf("\n  %s %s raster=%ux%u (%s)\n", RHI::backendTypeName(g_backend), rate.path,
                rate.physical_width, rate.physical_height, info.probes.rate_map.evidence);
    click(engine, "p18_vrs");
    CHECK(!s.vrs_enabled && !rs.stats().vrs.active);
    CHECK(te.capture(off));
    saveCapture(off, "full");
    click(engine, "p18_half");
    CHECK(te.capture(half));
    saveCapture(half, "half");
    CHECK(half.width == 960 && half.height == 540 && rs.logicalWidth() == 960 && rs.logicalHeight() == 540);
    CHECK(rs.stats().scene_width == 480 && rs.stats().scene_height == 270);
    CHECK(rs.hdrTarget()->width() == 480 && rs.stats().shadow_cascades == 4);
    CHECK(half.meanAbsDifference(off) > .001 && half.meanAbsDifference(off) < .09);
    click(engine, "p18_full");
    CHECK_EQ(rs.hdrTarget()->width(), 960u);
    click(engine, "p18_tight");
    CHECK(s.dynamic_resolution && s.target_gpu_ms == .25f);
    int expensive = 0;
    for (int i = 0; i < 64; ++i)
    {
        CHECK(engine.tick());
        if (rs.stats().resolution_ms > .275) ++expensive;
    }
    std::printf("  Auto %.3f ms (%s) scale %.4f\n", rs.stats().resolution_ms,
                rs.stats().resolution_source, rs.stats().render_scale);
    if (g_backend == RHI::BackendType::Metal) CHECK(rs.stats().resolution_ms > 0);
    if (rs.stats().resolution_ms > 0)
    {
        if (expensive >= 60) CHECK(rs.stats().render_scale < 1.f);
        CHECK(te.capture(half));
        saveCapture(half, "auto");
    }
    const float reduced = rs.stats().render_scale;
    click(engine, "p18_relax");
    CHECK(s.dynamic_resolution && s.target_gpu_ms == 16);
    unsigned cheap = 0;
    for (int i = 0; i < 80; ++i)
    {
        CHECK(engine.tick());
        if (rs.stats().resolution_ms > 0 && rs.stats().resolution_ms < 8) ++cheap;
    }
    std::printf("  Recovery %.3f ms (%s) scale %.4f\n", rs.stats().resolution_ms,
                rs.stats().resolution_source, rs.stats().render_scale);
    if (reduced < 1 && cheap >= 76) CHECK(rs.stats().render_scale > reduced);
    click(engine, "p18_reset");
    CHECK(!s.vrs_enabled && !s.dynamic_resolution && s.render_scale == 1);
    CHECK(engine.collectScriptErrors().empty());

    // Freeze all UI and simulation. An unsupported request must reproduce
    // every pixel. A native path must change detail without moving geometry.
    engine.setSimulationSuspended(true);
    CHECK(te.capture(off));
    s.vrs_enabled = true;
    CHECK(te.capture(on));
    float diff = on.meanAbsDifference(off);
    std::printf("  VRS mean delta %.6f\n", diff);
    CHECK(info.supports_vrs ? diff > .00001f && diff < .035f : diff < .00001f);
    s.taa_enabled = true;
    for (int i = 0; i < 8; ++i)
    {
        s.framegraph = i < 4;
        s.render_scale = i % 4 < 2 ? .75f : 1.f;
        CHECK(engine.tick());
        CHECK(rs.stats().taa_active && rs.stats().taa_history_frames == uint32_t(i % 2 + 1));
        CHECK(rs.stats().vrs.active == info.supports_vrs);
    }
    s.taa_enabled = false;
    s.use_pipeline_graph = true;
    rs.pipelineGraph().loadPreset(Render::PipelinePreset::CinematicPbr);
    for (float scale : {.75f, .5f, 1.f})
    {
        s.render_scale = scale;
        CHECK(engine.tick());
        CHECK(rs.stats().pipeline_fallback.empty() && rs.stats().vrs.active == info.supports_vrs);
        CHECK_EQ(rs.stats().scene_width, uint32_t(scale * 960));
    }
    CHECK(!engine.device()->deviceLost());
}
