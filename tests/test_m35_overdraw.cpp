#include "test_gpu_utils.hpp"
#include "particles/particle_system.hpp"
#include "renderer/transparent_overdraw.hpp"
#include "scene/scene_loader.hpp"
#include "script/script_system.hpp"

#include <cmath>

using namespace Genesis;
using namespace Genesis::Render;
using namespace gpu_test;

namespace
{
    Image captureFrame(Engine &engine, float dt = 0.0f)
    {
        Image img;
        CHECK(engine.render().renderAndCapture(engine.world(), dt, img.rgba, img.width, img.height));
        CHECK(img.valid());
        return img;
    }

    uint32_t countHotHeatmapPixels(const Image &img, uint32_t x0, uint32_t x1)
    {
        // Orange / red / magenta / white pixels (>= 6x effective cost) have high red channel.
        if (!img.valid()) return 0u;
        x1 = std::min(x1, img.width);
        uint32_t n = 0;
        for (uint32_t y = 0; y < img.height; ++y)
            for (uint32_t x = x0; x < x1; ++x)
            {
                uint8_t r, g, b, a;
                img.at(x, y, r, g, b, a);
                if (r >= 200) ++n;
            }
        return n;
    }

    uint32_t countColoredHeatmapPixels(const Image &img, uint32_t x0, uint32_t x1)
    {
        // Dimmed opaque background is monochrome (R == G == B). Any transparent overdraw
        // adds chromatic heat (blue/cyan/green/orange/red/magenta).
        if (!img.valid()) return 0u;
        x1 = std::min(x1, img.width);
        uint32_t n = 0;
        for (uint32_t y = 0; y < img.height; ++y)
        {
            for (uint32_t x = x0; x < x1; ++x)
            {
                uint8_t r, g, b, a;
                img.at(x, y, r, g, b, a);
                const int spread = std::max({int(r), int(g), int(b)}) - std::min({int(r), int(g), int(b)});
                if (spread >= 14 || (r > 180 && g > 180 && b > 180)) ++n;
            }
        }
        return n;
    }
}

TEST(m35, alpha_hull_and_analyzer_unit_invariants)
{
    // 1. Solid opaque square keeps full quad with no chamfer.
    std::vector<uint8_t> solid(64u * 64u * 4u, 255u);
    const auto h_solid = TextureAlphaHull::analyzeRGBA8(solid.data(), 64, 64);
    CHECK(!h_solid.tight());
    CHECK_NEAR(h_solid.area_ratio, 1.0f, 1e-4f);
    CHECK_NEAR(h_solid.core_alpha, 1.0f, 1e-4f);

    // 2. Radial disc has a positive safe corner chamfer and opaque inner core.
    std::vector<uint8_t> disc(64u * 64u * 4u, 255u);
    for (uint32_t y = 0; y < 64; ++y)
    {
        for (uint32_t x = 0; x < 64; ++x)
        {
            const float dx = (float(x) + 0.5f) / 32.0f - 1.0f;
            const float dy = (float(y) + 0.5f) / 32.0f - 1.0f;
            const float r = std::sqrt(dx * dx + dy * dy);
            const float a = Math::saturate(1.0f - r);
            disc[(y * 64u + x) * 4u + 3u] = uint8_t(std::round(a * 255.0f));
        }
    }
    const auto h_disc = TextureAlphaHull::analyzeRGBA8(disc.data(), 64, 64);
    CHECK(h_disc.tight() && h_disc.chamfer > 0.18f && h_disc.area_ratio < 0.90f);
    CHECK(h_disc.core_alpha > 0.5f);

    // 3. Narrow vertical spark trims horizontal empty space aggressively.
    std::vector<uint8_t> spark(64u * 64u * 4u, 255u);
    for (uint32_t y = 0; y < 64; ++y)
    {
        for (uint32_t x = 0; x < 64; ++x)
        {
            const float dx = (float(x) + 0.5f) / 32.0f - 1.0f;
            const float dy = (float(y) + 0.5f) / 32.0f - 1.0f;
            const float a = (std::fabs(dx) < 0.28f && std::fabs(dy) < 0.85f) ? 1.0f : 0.0f;
            spark[(y * 64u + x) * 4u + 3u] = uint8_t(a * 255.0f);
        }
    }
    const auto h_spark = TextureAlphaHull::analyzeRGBA8(spark.data(), 64, 64);
    CHECK(h_spark.tight() && h_spark.u0 > 0.28f && h_spark.u1 < 0.72f && h_spark.area_ratio < 0.45f);

    // 4. Hollow ring has zero core alpha so transmittance culling never occludes through its center.
    std::vector<uint8_t> ring(64u * 64u * 4u, 255u);
    for (uint32_t y = 0; y < 64; ++y)
    {
        for (uint32_t x = 0; x < 64; ++x)
        {
            const float dx = (float(x) + 0.5f) / 32.0f - 1.0f;
            const float dy = (float(y) + 0.5f) / 32.0f - 1.0f;
            const float r = std::sqrt(dx * dx + dy * dy);
            const float a = (r > 0.55f && r < 0.90f) ? 1.0f : 0.0f;
            ring[(y * 64u + x) * 4u + 3u] = uint8_t(a * 255.0f);
        }
    }
    const auto h_ring = TextureAlphaHull::analyzeRGBA8(ring.data(), 64, 64);
    CHECK(h_ring.core_alpha == 0.0f);

    // 5. ScreenOverdrawAnalyzer transmittance & budget culling + contributor ranking.
    ScreenOverdrawAnalyzer az;
    az.reset(960, 540);
    const ScreenOverdrawAnalyzer::ScreenRect big{0.1f, 0.1f, 0.9f, 0.9f, true};
    const ScreenOverdrawAnalyzer::ScreenRect center{0.44f, 0.44f, 0.56f, 0.56f, true};
    CHECK(!az.occludedByTransmittance(center));
    for (int i = 0; i < 8; ++i) az.markFrontToBack(big, 0.6f, true);
    CHECK(az.occludedByTransmittance(center));
    CHECK(!az.occludedByTransmittance(big)); // outer rim stays unoccluded (conservative core)
    CHECK(az.exceedsLayerBudget(center, 6));
    CHECK(!az.exceedsLayerBudget(center, 9));

    az.addRawFill(1.2f, true);
    az.addSubmitted(big, 0.8f, 0.25f, 6, 10, "Smoke", TransparentKind::Particle, false, true, false, true);
    az.addSubmitted(center, 1.0f, 1.0f, 1, 20, "Glass", TransparentKind::Mesh, false, false, true, false);
    TransparentOverdrawStats st{};
    az.finalize(st);
    CHECK_EQ(st.max_layers, 7u);
    CHECK_EQ(st.top_contributors.size(), 2u);
    CHECK(st.top_contributors[0].name == "Smoke" && st.top_contributors[0].half_res);
}

TEST_GPU(m35, overdraw_heatmap_and_optimizations_all_backends)
{
    TestEngine te;
    if (!te.init(480, 270, false, true)) return;
    auto &engine = te.engine;
    auto &rs = engine.render();
    auto &s = rs.settings();
    CHECK(Scene::loadFromFile(engine, assetPath("scenes/overdraw_lab.scene.json"), GENESIS_ASSET_DIR).ok);

    // Verify Lua reflection for M3-5 settings.
    CHECK(engine.script().executeString(R"LUA(
        local rs = renderer.settings
        assert(rs.transparent_tight_billboards == true)
        assert(rs.transparent_alpha_discard == true)
        assert(rs.transparent_particle_resolution == "full")
        rs.transparent_particle_resolution = "auto"
        assert(rs.transparent_particle_resolution == "auto")
        rs.transparent_particle_resolution = "full"
        rs.transparent_overdraw_budget = 12
        assert(rs.transparent_overdraw_budget == 12)
        rs.transparent_overdraw_budget = 0
    )LUA", "=m35"));

    engine.world().update(1.0f / 60.0f);

    // Baseline: tight billboards + alpha discard OFF, full-res, no culling.
    s.transparent_batch_coalescing = false;
    s.transparent_tight_billboards = false;
    s.transparent_alpha_discard = false;
    s.transparent_particle_resolution = TransparentResolution::Full;
    s.transparent_transmittance_cull = false;
    s.transparent_overdraw_budget = 0;
    s.transparent_overdraw_view = false;
    const Image baseline_color = captureFrame(engine);
    const auto baseline_od = rs.stats().overdraw;
    CHECK(baseline_od.raw_fill_ratio > 1.5f);
    CHECK(baseline_od.max_layers >= 4u);
    CHECK(baseline_od.transparent_draws > 20u); // uncoalesced interleaved columns split into many draws
    CHECK(!baseline_od.top_contributors.empty());
    CHECK_EQ(baseline_od.tight_cutout_particles, 0u);
    CHECK_EQ(baseline_od.half_res_passes, 0u);

    // 0. Screen-disjoint & commutative-additive coalescing collapses draw calls with identical pixels.
    s.transparent_batch_coalescing = true;
    const Image coalesced_color = captureFrame(engine);
    const auto coalesced_od = rs.stats().overdraw;
    std::printf("  Batch coalescing: draws %u -> %u (merged %u), MAE %.6f\n",
                baseline_od.transparent_draws, coalesced_od.transparent_draws,
                coalesced_od.additive_merged, baseline_color.meanAbsDifference(coalesced_color));
    CHECK(coalesced_od.additive_merged > 20u);
    CHECK(coalesced_od.transparent_draws <= 10u);
    CHECK(baseline_color.meanAbsDifference(coalesced_color) < 0.0005f);

    // 1. Tight billboards + alpha discard must keep shaded image visually lossless while reducing fill & heatmap waste.
    s.transparent_overdraw_view = true;
    const Image heat_raw = captureFrame(engine);
    const uint32_t raw_heat_px = countColoredHeatmapPixels(heat_raw, 0, heat_raw.width);
    CHECK(raw_heat_px > 4000u);
    CHECK(rs.stats().overdraw.heatmap_active);
    CHECK_EQ(rs.stats().background_captures, 0u); // debug heatmap must not pollute background capture stats

    s.transparent_tight_billboards = true;
    s.transparent_alpha_discard = true;
    const Image heat_tight = captureFrame(engine);
    const auto tight_od = rs.stats().overdraw;
    const uint32_t tight_heat_px = countColoredHeatmapPixels(heat_tight, 0, heat_tight.width);
    CHECK(tight_od.tight_cutout_particles > 100u);
    CHECK(tight_od.effective_fill_ratio < baseline_od.effective_fill_ratio * 0.85f);
    CHECK(tight_heat_px < raw_heat_px); // empty transparent billboard corners removed on GPU

    s.transparent_overdraw_view = false;
    const Image tight_color = captureFrame(engine);
    const float tight_mae = baseline_color.meanAbsDifference(tight_color);
    std::printf("  Tight cutout + alpha discard MAE %.6f (heat px %u -> %u)\n",
                tight_mae, raw_heat_px, tight_heat_px);
    CHECK(tight_mae < 0.002f);

    // 2. Half-resolution particles cut GPU heatmap cost & effective fill dramatically while preserving shaded image.
    s.transparent_particle_resolution = TransparentResolution::Half;
    s.transparent_overdraw_view = true;
    const Image heat_half = captureFrame(engine);
    const auto half_od = rs.stats().overdraw;
    const uint32_t full_hot_px = countHotHeatmapPixels(heat_tight, 0, heat_tight.width * 2 / 3);
    const uint32_t half_hot_px = countHotHeatmapPixels(heat_half, 0, heat_half.width * 2 / 3);
    std::printf("  Half-res hot(>=6x) px %u -> %u (eff fill %.2fx -> %.2fx)\n",
                full_hot_px, half_hot_px, tight_od.effective_fill_ratio, half_od.effective_fill_ratio);
    CHECK(half_od.half_res_active && half_od.half_res_passes >= 1u && half_od.half_res_particles > 100u);
    CHECK(half_od.effective_fill_ratio < tight_od.effective_fill_ratio * 0.45f);
    CHECK(full_hot_px > 4000u && half_hot_px < full_hot_px * 0.65f);

    s.transparent_overdraw_view = false;
    const Image half_color = captureFrame(engine);
    const float half_mae = tight_color.meanAbsDifference(half_color);
    std::printf("  Half-res bilateral shaded MAE %.6f\n", half_mae);
    CHECK(half_mae < 0.015f);

    // 3. Auto half-res policy switches based on threshold.
    s.transparent_particle_resolution = TransparentResolution::Auto;
    s.transparent_auto_half_res_fill = 0.5f;
    captureFrame(engine);
    CHECK(rs.stats().overdraw.half_res_active);
    s.transparent_auto_half_res_fill = 32.0f;
    captureFrame(engine);
    CHECK(!rs.stats().overdraw.half_res_active);

    // 4. Transmittance occlusion culling & layer budget reduce CPU particle submissions on dense smoke.
    s.transparent_particle_resolution = TransparentResolution::Full;
    s.transparent_transmittance_cull = true;
    const Image tcull_color = captureFrame(engine);
    const auto tcull_od = rs.stats().overdraw;
    std::printf("  Transmittance cull: occluded=%u, MAE=%.6f\n",
                tcull_od.culled_occluded, tight_color.meanAbsDifference(tcull_color));
    CHECK(tcull_od.culled_occluded >= 5u);
    CHECK(tight_color.meanAbsDifference(tcull_color) < 0.012f);

    s.transparent_transmittance_cull = false;
    s.transparent_overdraw_budget = 4;
    captureFrame(engine);
    CHECK(rs.stats().overdraw.culled_budget > 0u);
    s.transparent_overdraw_budget = 0;

    // 5. Max particle screen size fades/culls oversized near-camera particles.
    s.transparent_max_particle_screen_size = 0.08f;
    captureFrame(engine);
    CHECK(rs.stats().overdraw.culled_near_size > 0u);
    s.transparent_max_particle_screen_size = 0.0f;

    // 6. FrameGraph + resize + scene JSON roundtrip + pipeline warmup with half-res enabled.
    s.transparent_particle_resolution = TransparentResolution::Half;
    s.transparent_transmittance_cull = true;
    s.framegraph = true;
    rs.resize(361, 215);
    const Image fg_img = captureFrame(engine);
    CHECK(fg_img.width == 361 && fg_img.height == 215 && rs.stats().overdraw.half_res_active);
    CHECK(fg_img.maxAbsDifference(captureFrame(engine)) < 0.005f);

    const std::string saved = Scene::saveToText(engine, GENESIS_ASSET_DIR);
    CHECK(Scene::loadFromText(engine, saved, GENESIS_ASSET_DIR).ok);
    CHECK(s.transparent_particle_resolution == TransparentResolution::Half);
    CHECK(s.transparent_transmittance_cull);
    CHECK(rs.pipelineWarmup().requested && !rs.pipelineWarmup().warm.failed);
    engine.world().update(1.0f / 60.0f);
    captureFrame(engine);
    CHECK_EQ(rs.pipelineWarmup().first.created, 0u);
}

TEST_GPU(m35, trail_coalescing_and_dissolve_overdraw_accuracy)
{
    TestEngine te;
    if (!te.init(320, 180)) return;
    auto &engine = te.engine;
    auto &rs = engine.render();
    auto &world = engine.world();
    rs.settings().show_skybox = rs.settings().use_ibl = false;
    te.addCamera({0, 0, 6}, {0, 0, 0});
    te.addDirectionalLight({-0.4f, -0.8f, -0.5f}, Math::Color::white(), 2.5f);

    // Two soft emitters at z=-1 and z=+1 with a TrailRenderer strictly between them at z=0.
    auto makeSoft = [&](const char *name, float z) {
        auto e = world.createEntity(name);
        auto &t = world.addComponent<ECS::TransformComponent>(e);
        t.position = {0, 0, z};
        auto &p = world.addComponent<ECS::ParticleEmitterComponent>(e);
        p.texture = "builtin:soft";
        p.soft_distance = 0.5f;
        p.emission_rate = 0;
        p.speed_min = p.speed_max = 0;
        p.base_size = 1.2f;
        engine.particles().burst(world, e, 4);
    };
    makeSoft("BackSoft", -1.0f);
    makeSoft("FrontSoft", 1.0f);

    auto tr_ent = world.createEntity("MidTrail");
    auto &tr_t = world.addComponent<ECS::TransformComponent>(tr_ent);
    tr_t.position = {0, 0, 0};
    auto &tr = world.addComponent<ECS::TrailRendererComponent>(tr_ent);
    tr.enabled = true;
    tr.emitting = false;
    tr.width_start = tr.width_end = 0.6f;
    tr.points = {{{-1.2f, 0, 0}, {0, 1, 0}, 0.0f, 0.0f},
                 {{0.0f, 0.1f, 0}, {0, 1, 0}, 0.2f, 1.2f},
                 {{1.2f, 0, 0}, {0, 1, 0}, 0.4f, 2.4f}};

    world.update(1.0f / 60.0f);
    captureFrame(engine);
    // Coalescing keeps the interleaved trail in the same detached-depth pass -> only 1 split!
    CHECK_EQ(rs.stats().overdraw.depth_pass_splits, 1u);
    CHECK_EQ(rs.stats().particle_depth_passes, 1u);

    // Dissolved Surface FX mesh must drop to zero heatmap pixels when dissolve == 1.
    auto box = Procedural::wrapMesh(Procedural::makeBox(2.0f, 2.0f, 0.1f), MaterialData{}, "shield");
    te.addMesh(box, {0, 0, 2.0f}, 1.0f, "shield");
    auto mat = rs.scene().createMaterial("DissolveCheck");
    mat->shading = MaterialShading::SurfaceFx;
    mat->fx.dissolve = 0.0f;
    mat->fx.noise_scale = 5.0f;
    world.getComponent<ECS::MeshComponent>(world.findEntity("shield"))->material_overrides = {mat->index};
    for (const char *n : {"BackSoft", "FrontSoft", "MidTrail"})
    {
        auto e = world.findEntity(n);
        if (auto *p = world.getComponent<ECS::ParticleEmitterComponent>(e)) p->enabled = false;
        if (auto *t = world.getComponent<ECS::TrailRendererComponent>(e)) t->enabled = false;
    }
    rs.settings().transparent_overdraw_view = true;
    world.update(1.0f / 60.0f);
    const uint32_t intact_px = countColoredHeatmapPixels(captureFrame(engine), 0, 320);
    mat->fx.dissolve = 0.55f;
    const uint32_t mid_px = countColoredHeatmapPixels(captureFrame(engine), 0, 320);
    mat->fx.dissolve = 1.0f;
    const uint32_t gone_px = countColoredHeatmapPixels(captureFrame(engine), 0, 320);
    std::printf("  Dissolve heatmap px: intact=%u mid=%u gone=%u\n", intact_px, mid_px, gone_px);
    CHECK(intact_px > 2000u && mid_px > 200u && mid_px < intact_px - 300u && gone_px == 0u);
}
