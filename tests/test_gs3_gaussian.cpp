// GS-3: surviving instances, stable compaction, indirect draws and GPU cache admission.
#include "test_gpu_utils.hpp"
#include "renderer/gaussian_splat.hpp"

using namespace Genesis;

namespace
{
    bool setupGaussian(gpu_test::TestEngine &te)
    {
        if (!te.init(128, 96, false, false)) return false;
        te.addCamera({0, 0, 5}, {0, 0, 0});
        auto &s = te.engine.render().settings();
        s.show_skybox = s.use_ibl = s.framegraph = false;
        s.tonemap_mode = Render::TonemapMode::None;
        s.exposure = s.gamma = 1;
        return true;
    }
}

TEST(gaussian, lod_bands_respect_limit_pivot_and_orthographic_views)
{
    Render::CameraState view;
    auto s = Gaussian::SplatSettings::gsplatExact();
    view.position = {0, 0, 10};
    CHECK(s.inputCount(81, view) == 81);
    s.max_splats = 33;
    CHECK(s.inputCount(81, view) == 33);
    s.lod_distance = 2;
    s.model_matrix = Math::Mat4::translate({0, 0, 8.001f});
    CHECK(s.inputCount(81, view) == 33);
    s.model_matrix = Math::Mat4::translate({0, 0, 8});
    CHECK(s.inputCount(81, view) == 17);
    s.model_matrix = Math::Mat4::translate({0, 0, 6});
    CHECK(s.inputCount(81, view) == 9);
    s.model_matrix = Math::Mat4::identity();
    CHECK(s.inputCount(81, view) == 5);
    CHECK(s.inputCount(1, view) == 1 && s.inputCount(0, view) == 0);
    s.max_splats = 0;
    CHECK(s.inputCount(81, view) == 11);
    view.orthographic = true;
    CHECK(s.inputCount(81, view) == 81);
}

TEST(gaussian, large_splat_tail_preserves_core_and_thin_axes)
{
    Render::CameraState cam;
    cam.orthographic = true;
    cam.ortho_size = 2.f;
    cam.aspect = 2.f;
    cam.lookAt({0, 0, 5}, {0, 0, 0});
    cam.update();
    Gaussian::GaussianSplatCloud cloud;
    Gaussian::GaussianSplatRenderer cpu;
    Gaussian::Splat wide, small, thin, edge;
    wide.scale = {.4f, .2f, .01f};
    small.scale = Math::Vec3(.02f);
    thin.scale = {.4f, .012f, .01f};
    edge.scale = {.4f, .05f, .01f};
    CHECK(cloud.setSplats({wide, small, thin, edge}));
    auto s = Gaussian::SplatSettings::gsplatExact();
    CHECK(s.large_splat_sigma == 3.33f);
    s.sort = false;
    s.max_screen_radius = 80.f; // Cap just the major axis of the wide splat.
    std::vector<Gaussian::ProjectedSplat> full, trimmed;
    CHECK(cpu.projectAndSort(cam, 400, 200, cloud, s, full) == 4);
    s.large_splat_sigma = 2.f;
    CHECK(cpu.projectAndSort(cam, 400, 200, cloud, s, trimmed) == 4);
    if (full.size() != 4 || trimmed.size() != 4) return;
    const auto &a = full.front(), &b = trimmed.front();
    CHECK(a.sigma_k > 3.f && std::abs(b.sigma_k - 2.f) < 1e-5f);
    CHECK(std::abs(b.alpha_cutoff - std::exp(-2.f)) < 1e-5f);
    CHECK(std::abs(a.axis1_x / a.sigma_k - b.axis1_x / b.sigma_k) < 1e-5f);
    CHECK(std::abs(a.axis2_y / a.sigma_k - b.axis2_y / b.sigma_k) < 1e-5f);
    for (size_t i : {1u, 2u})
    {
        CHECK(full[i].sigma_k == trimmed[i].sigma_k && full[i].alpha_cutoff == trimmed[i].alpha_cutoff);
        CHECK(full[i].axis1_x == trimmed[i].axis1_x && full[i].axis2_y == trimmed[i].axis2_y);
    }
    CHECK(std::abs(std::abs(trimmed[3].axis2_y) * 100.f - 12.f) < 1e-4f);
    CHECK(trimmed[3].sigma_k > 2.f && trimmed[3].sigma_k < full[3].sigma_k);
}

TEST_GPU(gaussian, large_splat_low_cap_and_offscreen_axes)
{
    gpu_test::TestEngine te;
    if (!setupGaussian(te)) return;
    auto &rs = te.engine.render();
    Gaussian::GaussianSplatCloud cloud;
    Gaussian::Splat wide, vertical, horizontal;
    wide.scale = Math::Vec3(.6f);
    vertical.position = horizontal.position = {3.7f, 0, 0};
    vertical.scale = {.02f, .7f, .02f};
    horizontal.scale = {.7f, .02f, .02f};
    CHECK(cloud.setSplats({wide, vertical, horizontal}));
    auto s = Gaussian::SplatSettings::gsplatExact();
    s.max_alpha = .08f; // Below exp(-2), but above the authored cutoff.
    gpu_test::Image cpu;
    for (bool use_gpu : {false, true})
    {
        if (use_gpu && !rs.supportsGaussianGpuCompute()) continue;
        rs.settings().gaussian_compute_mode = use_gpu ? Render::GaussianComputeMode::Gpu : Render::GaussianComputeMode::Cpu;
        gpu_test::Image full, trimmed;
        s.large_splat_sigma = 3.33f;
        rs.submitGaussianCloud(&cloud, s);
        CHECK(te.capture(full));
        CHECK(rs.lastGaussianStats().drawn == 2); // Only the horizontal point reaches the right edge.
        s.large_splat_sigma = 2.f;
        rs.submitGaussianCloud(&cloud, s);
        CHECK(te.capture(trimmed));
        const auto &stats = rs.lastGaussianStats();
        CHECK(!stats.failed && stats.used_gpu_compute == use_gpu && stats.drawn == 2);
        if (!full.valid() || !trimmed.valid()) return;
        CHECK(trimmed.luminance(64, 48) > .04f && trimmed.luminance(127, 48) > .01f);
        CHECK(trimmed.luminance(64, 48) == full.luminance(64, 48));
        CHECK(trimmed.luminance(86, 70) < .005f && full.luminance(86, 70) > .01f);
        if (use_gpu) CHECK(trimmed.meanAbsDifference(cpu) < .001f);
        else cpu = trimmed;
    }
}

TEST_GPU(gaussian, lod_shared_cloud_per_instance_admission_and_fallback)
{
    gpu_test::TestEngine te;
    if (!setupGaussian(te)) return;
    auto &rs = te.engine.render();
    Gaussian::GaussianSplatCloud cloud;
    CHECK(cloud.setSplats(std::vector<Gaussian::Splat>(4096)));
    auto s = Gaussian::SplatSettings::gsplatExact();
    gpu_test::Image frame;
    const bool gpu = rs.supportsGaussianGpuCompute();
    auto check = [&](size_t count, bool use_gpu) {
        CHECK(te.capture(frame));
        const auto &stats = rs.lastGaussianStats();
        CHECK(!stats.failed && stats.used_gpu_compute == use_gpu);
        CHECK(stats.selected == count && stats.visible_known && stats.drawn == count);
    };
    s.lod_distance = 1.f;
    rs.settings().gaussian_gpu_budget_bytes = 512 * 1024;
    rs.settings().gaussian_compute_mode = Render::GaussianComputeMode::Auto;
    rs.submitGaussianCloud(&cloud, s);
    check(512, gpu);
    CHECK(rs.lastGaussianStats().total == 4096);
    s.lod_distance = 0;
    rs.submitGaussianCloud(&cloud, s);
    check(4096, false); // Full input exceeds the budget.
    rs.settings().gaussian_gpu_budget_bytes = 0;
    for (bool use_gpu : {false, true})
    {
        if (use_gpu && !gpu) continue;
        rs.settings().gaussian_compute_mode = use_gpu ? Render::GaussianComputeMode::Gpu : Render::GaussianComputeMode::Cpu;
        s.lod_distance = 2.f;
        rs.submitGaussianCloud(&cloud, s); // distance 5, 1/4
        s.model_matrix = Math::Mat4::translate({0, 0, 2});
        rs.submitGaussianCloud(&cloud, s); // distance 3, 1/2
        check(3072, use_gpu);
        CHECK(rs.lastGaussianStats().total == 8192);
        s.model_matrix = Math::Mat4::identity();
        rs.submitGaussianCloud(&cloud, s);
        check(1024, use_gpu);
    }
}

TEST_GPU(gaussian, stable_compaction_scan_boundaries_and_empty_reuse)
{
    gpu_test::TestEngine te;
    if (!setupGaussian(te)) return;
    auto &rs = te.engine.render();
    const bool gpu = rs.supportsGaussianGpuCompute();
    Gaussian::GaussianSplatCloud cloud;
    Gaussian::Splat off, red, blue;
    off.position.x = 40;
    red.scale = blue.scale = Math::Vec3(0.3f);
    red.opacity = blue.opacity = 0.85f;
    red.color = {1, 0, 0, 1};
    blue.color = {0, 0, 1, 1};
    auto s = Gaussian::SplatSettings::gsplatExact();
    auto compare = [&](size_t input, size_t visible) {
        gpu_test::Image cpu, result;
        rs.settings().gaussian_compute_mode = Render::GaussianComputeMode::Cpu;
        rs.submitGaussianCloud(&cloud, s);
        CHECK(te.capture(cpu));
        CHECK(rs.lastGaussianStats().visible == visible);
        rs.settings().gaussian_compute_mode = gpu ? Render::GaussianComputeMode::Gpu : Render::GaussianComputeMode::Auto;
        rs.submitGaussianCloud(&cloud, s);
        CHECK(te.capture(result));
        const auto &stats = rs.lastGaussianStats();
        CHECK(stats.used_gpu_compute == gpu && stats.indirect_draws == (gpu ? 1u : 0u));
        CHECK(stats.visible_known && stats.visible == visible && stats.drawn == visible);
        CHECK(stats.total == input && !stats.failed);
        CHECK(result.maxAbsDifference(cpu) < 0.02f);
        if (!visible) CHECK(result.averageLuminance() < 0.001f);
    };

    // 8 tiles have exactly 512 histogram entries. The sentinel alone must
    // trigger a second scan level. Reuse the same scratch as the live count drops.
    std::vector<Gaussian::Splat> points(8193, red);
    for (size_t i = 0; i < points.size(); ++i)
    {
        points[i].scale = Math::Vec3(0.01f);
        points[i].position.x = (int(i % 81) - 40) * 0.04f;
    }
    CHECK(cloud.setSplats(points));
    compare(8193, 8193);
    points.assign(2048, off);
    points[0] = red;
    points[255] = blue;
    points[256] = red;
    points[2047] = blue;
    CHECK(cloud.setSplats(points));
    compare(2048, 4);
    points[2047].position.z = -1;
    CHECK(cloud.setSplats(points));
    compare(2048, 4);
    // Straddle the high digit boundary at z = 2. The farther blue point
    // is submitted last, so skipping the fourth pass would invert blending.
    points[256].position.z = 3.1f;
    points[2047].position.z = 2.9f;
    CHECK(cloud.setSplats(points));
    compare(2048, 4);
    s.sort = false;
    compare(2048, 4);
    points.assign(8192, off);
    points[33] = red;
    points[33].opacity = 0;
    points[256].position = {0, 0, 10};
    CHECK(cloud.setSplats(points));
    compare(8192, 0);
    s.sort = true;
    compare(8192, 0);
    points[511] = blue;
    CHECK(cloud.setSplats(points));
    compare(8192, 1);
}

TEST_GPU(gaussian, budget_fallback_prefix_and_shared_upload)
{
    gpu_test::TestEngine te;
    if (!setupGaussian(te)) return;
    auto &rs = te.engine.render();
    auto &settings = rs.settings();
    const bool gpu = rs.supportsGaussianGpuCompute();
    Gaussian::GaussianSplatCloud cloud;
    constexpr uint32_t n = 4096;
    std::vector<Gaussian::Splat> points(n);
    for (auto &p : points) p.scale = Math::Vec3(0.015f);
    CHECK(cloud.setSplats(std::move(points), 3, std::vector<float>(n * 45, 0.01f)));
    auto s = Gaussian::SplatSettings::gsplatExact();
    gpu_test::Image result;
    settings.gaussian_gpu_budget_bytes = 1024;
    settings.gaussian_compute_mode = Render::GaussianComputeMode::Auto;
    rs.submitGaussianCloud(&cloud, s);
    CHECK(te.capture(result));
    CHECK(!rs.lastGaussianStats().used_gpu_compute && rs.lastGaussianStats().visible_known);
    CHECK(rs.lastGaussianStats().drawn == n && !rs.lastGaussianStats().failed);
    CHECK(rs.lastGaussianStats().diagnostic.find("CPU fallback") != std::string::npos);
    settings.gaussian_compute_mode = Render::GaussianComputeMode::Gpu;
    rs.submitGaussianCloud(&cloud, s);
    CHECK(!te.capture(result));
    CHECK(rs.lastGaussianStats().failed && !result.valid());
    if (!gpu) return;
    CHECK(rs.lastGaussianStats().diagnostic.find("budget") != std::string::npos);
    CHECK(rs.lastGaussianStats().gpu_buffer_bytes <= 1024);
    settings.gaussian_gpu_budget_bytes = 256 * 1024;
    s.max_splats = 128;
    s.evaluate_sh = false;
    auto capture = [&]() {
        rs.submitGaussianCloud(&cloud, s);
        CHECK(te.capture(result));
        const auto &st = rs.lastGaussianStats();
        CHECK(st.used_gpu_compute && st.visible_known && st.total == n);
        CHECK(st.visible == s.max_splats && st.drawn == st.visible);
        CHECK(st.gpu_buffer_bytes <= st.gpu_budget_bytes && st.gpu_budget_bytes == settings.gaussian_gpu_budget_bytes);
        return st.gpu_buffer_bytes;
    };
    const uint64_t prefix = capture();
    s.evaluate_sh = true;
    CHECK(capture() == prefix + 128 * 45 * sizeof(float));
    auto other = s;
    other.max_splats = 64;
    s.depth_test = true;
    rs.submitGaussianCloud(&cloud, other);
    rs.submitGaussianCloud(&cloud, s);
    CHECK(te.capture(result));
    const auto &both = rs.lastGaussianStats();
    CHECK(both.total == n * 2 && both.indirect_draws == 2);
    CHECK(both.visible_known && both.drawn == 192 && both.visible == 192);
    CHECK(both.gpu_buffer_bytes <= settings.gaussian_gpu_budget_bytes);
    // The second depth group adds scratch, but no second copy of the source.
    CHECK(both.gpu_buffer_bytes < prefix + 128 * 45 * sizeof(float) + 2 * 128 * sizeof(Gaussian::ProjectedSplat));
    s.evaluate_sh = false;
    s.max_splats = 16;
    settings.gaussian_gpu_budget_bytes = 16 * 1024;
    CHECK(capture() < prefix);
    // Lowering the budget below an already cached, matching prefix retires it.
    settings.gaussian_gpu_budget_bytes = 1024;
    settings.gaussian_compute_mode = Render::GaussianComputeMode::Auto;
    rs.submitGaussianCloud(&cloud, s);
    CHECK(te.capture(result));
    CHECK(rs.lastGaussianStats().gpu_buffer_bytes <= settings.gaussian_gpu_budget_bytes);
    CHECK(!rs.lastGaussianStats().used_gpu_compute && rs.lastGaussianStats().drawn == 16);
    settings.gaussian_gpu_budget_bytes = 16 * 1024;
    CHECK(capture() < prefix);
}
