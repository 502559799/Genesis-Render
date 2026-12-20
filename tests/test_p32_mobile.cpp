#include "test_framework.hpp"
#include "test_gpu_utils.hpp"
#include "platform_layer/mobile_performance.hpp"
#include "../mobile/frame_window.hpp"
#include <limits>

using namespace Genesis;

TEST(p32_mobile, missing_hal_is_not_critical)
{
    using namespace Platform;
    for (int status : {std::numeric_limits<int>::min(), -1, 7})
        CHECK(androidThermalState(status) == ThermalState::Unknown);
    CHECK(androidThermalState(0) == ThermalState::Normal);
    CHECK(androidThermalState(2) == ThermalState::Warm);
    CHECK(androidThermalState(3) == ThermalState::Serious);
    CHECK(androidThermalState(4) == ThermalState::Critical);
    CHECK(androidThermalState(6) == ThermalState::Critical);

    ThermalPolicy policy;
    CHECK(policy.due(0));
    policy.update(0, ThermalState::Unknown);
    CHECK_EQ(policy.ceiling(), 1.f);
    CHECK(!policy.due(4999));
    CHECK(policy.due(5000));
    policy.update(5000, ThermalState::Serious);
    CHECK_EQ(policy.ceiling(), .75f);
    policy.update(10000, ThermalState::Critical);
    CHECK_EQ(policy.ceiling(), .5f);
    for (int i = 1; i <= 5; ++i) policy.update(10000 + 5000 * i, ThermalState::Normal);
    CHECK_EQ(policy.ceiling(), .5f);
    policy.update(40000, ThermalState::Unknown);
    policy.update(45000, ThermalState::Normal);
    CHECK_EQ(policy.ceiling(), .5f);
    for (int i = 1; i <= 5; ++i) policy.update(45000 + 5000 * i, ThermalState::Warm);
    CHECK_EQ(policy.ceiling(), 1.f);
    policy.update(75000, ThermalState::Serious);
    policy.update(100000, ThermalState::Unknown);
    CHECK_EQ(policy.ceiling(), .75f);
    policy.update(105000, ThermalState::Unknown);
    CHECK_EQ(policy.ceiling(), 1.f);
}

TEST(p32_mobile, cap_respects_authored_floor_and_pipeline)
{
    using namespace Render;
    RenderSettings settings;
    settings.setResolutionDefaults(ResolutionPreset::Adaptive, false);
    CHECK_EQ(settings.resolutionCeiling(.75f), .75f);
    settings.min_render_scale = .8125f;
    CHECK_EQ(settings.resolutionCeiling(.5f), .8125f);
    CHECK_EQ(settings.render_scale, 1.f);
    settings.resolution_authored = true;
    CHECK_EQ(settings.resolutionCeiling(.5f), 1.f);
    settings.setResolutionDefaults(ResolutionPreset::Adaptive, false);
    settings.render_scale = .875f;
    CHECK_EQ(settings.resolutionCeiling(.5f), .875f);
    settings.pipeline_mode = PipelineMode::Custom;
    CHECK_EQ(settings.resolutionCeiling(.5f), 1.f);
}

TEST(p32_mobile, pacing_counts_intervals_and_excludes_background)
{
    Mobile::FrameWindow window;
    Mobile::FrameSummary s{};
    CHECK(!window.submit(0, s));
    CHECK(!window.submit(7, s));
    window.reset();
    CHECK(!window.submit(60000, s));
    for (unsigned i = 1; i <= 98; ++i) CHECK(!window.submit(60000 + i * 20, s));
    CHECK(!window.submit(61995, s));
    CHECK(window.submit(62055, s));
    CHECK_EQ(s.intervals, 100u);
    CHECK_EQ(s.duration_ms, 2055.);
    CHECK_EQ(s.p50_ms, 20.);
    CHECK_EQ(s.p95_ms, 20.);
    CHECK_EQ(s.p99_ms, 35.);
    CHECK_EQ(s.max_ms, 60.);
    CHECK_EQ(s.over33, 2u);
    CHECK_EQ(s.over50, 1u);
    CHECK(window.submit(65055, s)); // a long foreground stall is not a suspension
    CHECK_EQ(s.intervals, 1u);
    CHECK_EQ(s.max_ms, 3000.);
    for (unsigned i = 1; i <= 512; ++i) CHECK(window.submit(65055 + i, s) == (i == 512));
    CHECK_EQ(s.intervals, 512u);
    CHECK_EQ(s.over33, 0u);
}

TEST_GPU(p32_mobile, thermal_cap_only_changes_inherited_scene_pixels)
{
    gpu_test::TestEngine te;
    if (!te.init(320, 180)) return;
    auto &rs = te.engine.render();
    rs.settings().setResolutionDefaults(Render::ResolutionPreset::Adaptive, false);
    rs.setAdaptiveCap(.75f);
    CHECK(te.engine.tick());
    CHECK_EQ(rs.stats().scene_width, 240u);
    CHECK_EQ(rs.stats().output_width, 320u);
    rs.setAdaptiveCap(.5f);
    CHECK(te.engine.tick());
    CHECK_EQ(rs.stats().scene_height, 90u);
    CHECK_EQ(rs.stats().output_height, 180u);
    rs.settings().setResolutionDefaults(Render::ResolutionPreset::Adaptive, true);
    CHECK(te.engine.tick());
    CHECK_EQ(rs.stats().scene_width, 320u);
}

TEST_GPU(p32_mobile, texture_bytes_follow_hits_invalidation_and_retirement)
{
    gpu_test::TestEngine te;
    if (!te.init(320, 180)) return;
    Render::TextureCache cache(te.engine.device());
    cache.blackCube();
    const auto base = cache.gpuBytes();
    CHECK_EQ(base, 24u);
    const std::string path = std::string(GENESIS_ASSET_DIR) + "/textures/uv_gradient.png";
    CHECK(cache.acquirePath(path, true).valid());
    const auto loaded = cache.gpuBytes();
    CHECK(loaded > base);
    CHECK(cache.acquirePath(path, true).valid());
    CHECK_EQ(cache.gpuBytes(), loaded);
    auto retired = cache.invalidatePath(path);
    CHECK_EQ(cache.gpuBytes(), base);
    for (auto *tex : retired) te.engine.device()->destroyTexture(tex);
    CHECK(cache.acquirePath(path, true).valid());
    CHECK_EQ(cache.gpuBytes(), loaded);
    CHECK(cache.evictUnusedToBudget(0, {}, 120).empty());
    CHECK_EQ(cache.gpuBytes(), loaded);
    cache.setFrameStamp(121);
    retired = cache.evictUnusedToBudget(0, {}, 120);
    CHECK_EQ(cache.gpuBytes(), base);
    for (auto *tex : retired) te.engine.device()->destroyTexture(tex);
    cache.clear();
    CHECK_EQ(cache.gpuBytes(), 0u);
}
