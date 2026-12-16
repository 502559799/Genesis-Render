/*
 * P1-3 Rendering Upgrade tests:
 *   - Cascaded Shadow Maps (CSM: PSSM splits, texel snapping, 2x2 atlas, 1..4 cascades)
 *   - Forward+ Tiled Lighting (up to 128 lights, frustum-sphere tile culling, parity vs brute-force)
 *   - Temporal Anti-Aliasing (Halton jitter, depth-dilated reprojection, variance clipping, cut reset)
 *   - Visual Pipeline Graph TAA node + scene JSON roundtrip + showcase scene verification
 *   - WebGPU Naga WGSL validation for modified/added shaders
 */
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"

#include "renderer/forward_plus.hpp"
#include "renderer/pipeline_graph.hpp"
#include "renderer/shadow_csm.hpp"
#include "renderer/taa.hpp"
#include "renderer/shaders/generated/genesis_shaders_generated.h"
#include "resource/resource_types.hpp"
#include "scene/scene_loader.hpp"

#if defined(GENESIS_RHI_WEBGPU) && GENESIS_RHI_WEBGPU
#include "rhi/webgpu/webgpu_device.hpp"
#endif

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <vector>

using namespace Genesis;
using namespace gpu_test;

namespace
{
    float meanAbsDiff(const Image &a, const Image &b)
    {
        if (!a.valid() || !b.valid() || a.width != b.width || a.height != b.height) return 1.0f;
        double sum = 0.0;
        const size_t n = (size_t)a.width * a.height;
        for (size_t i = 0; i < n; ++i)
        {
            for (int c = 0; c < 3; ++c)
                sum += std::abs((int)a.rgba[i * 4 + c] - (int)b.rgba[i * 4 + c]) / 255.0;
        }
        return (float)(sum / (double)(n * 3));
    }

    float regionLuminance(const Image &img, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
    {
        if (!img.valid()) return 0.0f;
        x0 = std::min(x0, img.width);
        x1 = std::min(x1, img.width);
        y0 = std::min(y0, img.height);
        y1 = std::min(y1, img.height);
        double sum = 0.0;
        size_t count = 0;
        for (uint32_t y = y0; y < y1; ++y)
        {
            for (uint32_t x = x0; x < x1; ++x)
            {
                uint8_t r, g, b, a;
                img.at(x, y, r, g, b, a);
                sum += (0.2126 * r + 0.7152 * g + 0.0722 * b) / 255.0;
                ++count;
            }
        }
        return count ? (float)(sum / (double)count) : 0.0f;
    }

    ECS::Entity addLocalLight(ECS::World &world, ECS::LightType type,
                              const Math::Vec3 &pos, const Math::Vec3 &euler_deg,
                              const Math::Color &color, float intensity, float range)
    {
        ECS::Entity e = world.createEntity(type == ECS::LightType::Spot ? "spot" : "point");
        auto &tf = world.addComponent<ECS::TransformComponent>(e);
        tf.setPosition(pos);
        tf.setEulerDegrees(euler_deg.x, euler_deg.y, euler_deg.z);
        auto &lc = world.addComponent<ECS::LightComponent>(e);
        lc.type = type;
        lc.color = color;
        lc.intensity = intensity;
        lc.range = range;
        lc.spot_inner_degrees = 18.0f;
        lc.spot_outer_degrees = 36.0f;
        lc.active = true;
        return e;
    }
} // namespace

//======================================================================
// CPU unit tests
//======================================================================
TEST(p13_rendering, csm_splits_and_texel_snapping)
{
    float splits[Render::kMaxShadowCascades] = {};
    Render::computeCascadeSplits(0.1f, 80.0f, 4, 0.65f, splits);
    CHECK(splits[0] > 0.1f && splits[0] < splits[1]);
    CHECK(splits[1] < splits[2] && splits[2] < splits[3]);
    CHECK_NEAR(splits[3], 80.0f, 0.01f);

    float uni[Render::kMaxShadowCascades] = {};
    Render::computeCascadeSplits(0.1f, 80.0f, 4, 0.0f, uni);
    CHECK_NEAR(uni[1], 40.05f, 0.1f);

    float log_s[Render::kMaxShadowCascades] = {};
    Render::computeCascadeSplits(0.1f, 80.0f, 4, 1.0f, log_s);
    CHECK(log_s[0] < splits[0] && splits[0] < uni[0]);

    const Math::Vec3 fwd(0.0f, 0.0f, -1.0f);
    const Math::Vec3 right(1.0f, 0.0f, 0.0f);
    const Math::Vec3 up(0.0f, 1.0f, 0.0f);
    const Math::Vec3 sun = Math::normalize(Math::Vec3(-0.5f, -0.8f, -0.35f));
    const uint32_t atlas = 2048;

    auto csm_a = Render::computeCascadedShadows(
        Math::Vec3(0.0f, 3.0f, 8.0f), fwd, right, up, 50.0f, 16.0f / 9.0f,
        0.1f, 200.0f, false, 10.0f, sun, atlas, 4, 80.0f, 0.65f, true);
    CHECK_EQ(csm_a.cascade_count, 4u);
    CHECK_NEAR(csm_a.texel_scales[0], 1.0f, 1e-4f);
    CHECK(csm_a.texel_scales[1] >= csm_a.texel_scales[0]);
    CHECK(csm_a.texel_scales[2] >= csm_a.texel_scales[1]);
    CHECK(csm_a.texel_scales[3] >= csm_a.texel_scales[2]);

    // Verify 2x2 atlas quadrant layout.
    CHECK_NEAR(csm_a.atlas_viewports[0].x, 0.0f, 0.1f);
    CHECK_NEAR(csm_a.atlas_viewports[0].y, 0.0f, 0.1f);
    CHECK_NEAR(csm_a.atlas_viewports[1].x, 1024.0f, 0.1f);
    CHECK_NEAR(csm_a.atlas_viewports[2].y, 1024.0f, 0.1f);
    CHECK_NEAR(csm_a.atlas_viewports[3].x, 1024.0f, 0.1f);
    CHECK_NEAR(csm_a.atlas_viewports[3].y, 1024.0f, 0.1f);

    // Texel snapping: world origin projected into shadow space must land on integer texel increments.
    const float half_tile = 512.0f;
    for (uint32_t c = 0; c < 4; ++c)
    {
        const Math::Vec4 o = csm_a.matrices[c] * Math::Vec4(0.0f, 0.0f, 0.0f, 1.0f);
        const float tx = o.x * half_tile;
        const float ty = o.y * half_tile;
        CHECK_NEAR(tx, std::round(tx), 1e-3f);
        CHECK_NEAR(ty, std::round(ty), 1e-3f);
    }
}

TEST(p13_rendering, forward_plus_culling_accuracy_and_128_lights)
{
    Render::CameraState cam;
    cam.depth_zero_to_one = true;
    cam.lookAt(Math::Vec3(0.0f, 2.0f, 10.0f), Math::Vec3(0.0f, 2.0f, 0.0f));
    cam.fov_degrees = 60.0f;
    cam.aspect = 16.0f / 9.0f;
    cam.near_plane = 0.1f;
    cam.far_plane = 100.0f;
    cam.update();

    std::vector<Render::GpuLight> lights;
    // Index 0: directional light (must NOT enter tile lists).
    {
        Render::GpuLight sun{};
        sun.direction_cone = Render::GpuVec4(0.0f, -1.0f, 0.0f, 0.0f);
        sun.color_intensity = Render::GpuVec4(1.0f, 1.0f, 1.0f, 2.0f);
        sun.type_params = Render::GpuVec4(0.0f, 1.0f, 1.0f, 1.0f);
        lights.push_back(sun);
    }
    // Index 1: left-side localized point light
    {
        Render::GpuLight l{};
        l.position_range = Render::GpuVec4(-6.5f, 2.0f, 0.0f, 2.2f);
        l.color_intensity = Render::GpuVec4(1.0f, 0.2f, 0.2f, 8.0f);
        l.type_params = Render::GpuVec4(1.0f, 1.0f, 1.0f, 1.0f);
        lights.push_back(l);
    }
    // Index 2: right-side localized point light
    {
        Render::GpuLight r{};
        r.position_range = Render::GpuVec4(6.5f, 2.0f, 0.0f, 2.2f);
        r.color_intensity = Render::GpuVec4(0.2f, 0.6f, 1.0f, 8.0f);
        r.type_params = Render::GpuVec4(1.0f, 1.0f, 1.0f, 1.0f);
        lights.push_back(r);
    }
    // Index 3: behind-camera light (must be culled everywhere)
    {
        Render::GpuLight behind{};
        behind.position_range = Render::GpuVec4(0.0f, 2.0f, 25.0f, 3.0f);
        behind.color_intensity = Render::GpuVec4(0.0f, 1.0f, 0.0f, 8.0f);
        behind.type_params = Render::GpuVec4(1.0f, 1.0f, 1.0f, 1.0f);
        lights.push_back(behind);
    }
    // Add 96 more scattered lights to reach 100 total lights (> old limit 8).
    for (int i = 0; i < 96; ++i)
    {
        Render::GpuLight p{};
        const float gx = -12.0f + float(i % 12) * 2.2f;
        const float gz = -2.0f - float(i / 12) * 4.0f;
        p.position_range = Render::GpuVec4(gx, 1.5f, gz, 2.0f);
        p.direction_cone = Render::GpuVec4(0.0f, -1.0f, 0.0f, 0.0f);
        p.color_intensity = Render::GpuVec4(0.8f, 0.8f, 0.8f, 5.0f);
        const bool spot = (i % 5 == 0);
        p.type_params = Render::GpuVec4(spot ? 2.0f : 1.0f, std::cos(Math::toRadians(15.0f)),
                                        std::cos(Math::toRadians(30.0f)), 1.0f);
        lights.push_back(p);
    }

    Render::ForwardPlusCuller culler;
    culler.cull(cam.view, cam.projection, cam.near_plane, cam.far_plane,
                640, 360, 16, lights.data(), (uint32_t)lights.size());
    const auto &st = culler.stats();
    CHECK_EQ(st.tiles_x, 40u);
    CHECK_EQ(st.tiles_y, 23u);
    CHECK_EQ(st.directional_lights, 1u);
    CHECK_EQ(st.local_lights, 99u);
    CHECK(st.avg_lights_per_tile < 15.0f); // real spatial culling vs 99 brute-force
    CHECK_EQ(culler.rgbaData().size(), (size_t)st.tiles_x * st.tiles_y * Render::kForwardPlusTexelsPerTile * 4u);

    // Verify spatial separation: index 1 never on rightmost tiles, index 2 never on leftmost tiles,
    // index 0 (dir) and index 3 (behind camera) never in any tile.
    bool saw_left_light = false, saw_right_light = false;
    for (uint32_t ty = 0; ty < st.tiles_y; ++ty)
    {
        for (uint32_t tx = 0; tx < st.tiles_x; ++tx)
        {
            const uint32_t cnt = culler.tileLightCount(tx, ty);
            for (uint32_t k = 0; k < cnt; ++k)
            {
                const uint32_t idx = culler.tileLightIndex(tx, ty, k);
                CHECK(idx != 0u);
                CHECK(idx != 3u);
                if (idx == 1u) { saw_left_light = true; CHECK(tx < st.tiles_x / 2); }
                if (idx == 2u) { saw_right_light = true; CHECK(tx >= st.tiles_x / 2); }
            }
        }
    }
    CHECK(saw_left_light && saw_right_light);
}

TEST(p13_rendering, taa_halton_jitter_and_projection_offset)
{
    Math::Vec2 sum(0.0f);
    for (uint64_t f = 0; f < 16; ++f)
    {
        const Math::Vec2 j = Render::taaJitterPixels(f);
        CHECK(j.x >= -0.5f && j.x <= 0.5f);
        CHECK(j.y >= -0.5f && j.y <= 0.5f);
        sum += j;
    }
    CHECK(std::abs(sum.x / 16.0f) < 0.1f);
    CHECK(std::abs(sum.y / 16.0f) < 0.1f);

    const Math::Mat4 persp = Math::Mat4::perspective(Math::toRadians(50.0f), 16.0f / 9.0f, 0.1f, 100.0f, true);
    Math::Vec2 jit_uv(0.0f);
    const Math::Mat4 jittered = Render::applyProjectionJitter(persp, 3, 640, 360, jit_uv);
    const Math::Vec4 pt_view(1.2f, -0.7f, -5.0f, 1.0f);
    const Math::Vec4 c0 = persp * pt_view;
    const Math::Vec4 c1 = jittered * pt_view;
    CHECK_NEAR(c1.x / c1.w - c0.x / c0.w, jit_uv.x * 2.0f, 1e-5f);
    CHECK_NEAR(c1.y / c1.w - c0.y / c0.w, jit_uv.y * 2.0f, 1e-5f);

    const Math::Mat4 ortho = Math::Mat4::ortho(-10.0f, 10.0f, -6.0f, 6.0f, 0.1f, 100.0f, true);
    Math::Vec2 jit_ortho(0.0f);
    const Math::Mat4 ortho_j = Render::applyProjectionJitter(ortho, 5, 640, 360, jit_ortho);
    const Math::Vec4 o0 = ortho * pt_view;
    const Math::Vec4 o1 = ortho_j * pt_view;
    CHECK_NEAR(o1.x - o0.x, jit_ortho.x * 2.0f, 1e-5f);
    CHECK_NEAR(o1.y - o0.y, jit_ortho.y * 2.0f, 1e-5f);
}

TEST(p13_rendering, pipeline_graph_taa_node_and_roundtrip)
{
    Render::PipelineGraph pg;
    pg.clear();
    const uint32_t n_scn = pg.addNode(Render::GraphNodeKind::ScenePass, Math::Vec2(50, 80));
    const uint32_t n_taa = pg.addNode(Render::GraphNodeKind::TAA, Math::Vec2(280, 80));
    const uint32_t n_cmp = pg.addNode(Render::GraphNodeKind::HdrComposite, Math::Vec2(520, 80));
    const uint32_t n_out = pg.addNode(Render::GraphNodeKind::ViewportOutput, Math::Vec2(760, 80));

    if (auto *tn = pg.findNode(n_taa)) tn->params = Math::Vec4(0.90f, 1.40f, 0.20f, 0.0f);
    CHECK(pg.addLink(n_scn, 0, n_taa, 0));
    CHECK(pg.addLink(n_scn, 1, n_taa, 1));
    CHECK(pg.addLink(n_taa, 0, n_cmp, 0));
    CHECK(pg.addLink(n_cmp, 0, n_out, 0));

    std::string err;
    CHECK(pg.compile(&err));
    const auto *taa_node = pg.findNode(n_taa);
    const auto *scn_node = pg.findNode(n_scn);
    const auto *cmp_node = pg.findNode(n_cmp);
    CHECK(taa_node && taa_node->live);
    CHECK(scn_node->execution_order < taa_node->execution_order);
    CHECK(taa_node->execution_order < cmp_node->execution_order);

    const std::string json = pg.saveToJson(2);
    Render::PipelineGraph reloaded;
    CHECK(reloaded.loadFromJson(json, &err));
    const auto *rt = reloaded.findNode(n_taa);
    CHECK(rt && rt->kind == Render::GraphNodeKind::TAA && rt->live);
    CHECK_NEAR(rt->params.x, 0.90f, 1e-4f);
    CHECK_NEAR(rt->params.y, 1.40f, 1e-4f);
    CHECK_NEAR(rt->params.z, 0.20f, 1e-4f);
}

//======================================================================
// 4-Backend GPU tests (OpenGL / Vulkan / Metal / WebGPU)
//======================================================================
TEST_GPU(p13_rendering_gpu, csm_4_cascades_near_mid_far_shadows_and_debug)
{
    if (!g_available) return;
    TestEngine te;
    if (!te.init(320, 200)) return;
    auto &rs = te.engine.render();
    auto &s = rs.settings();
    s.show_skybox = false;
    s.use_ibl = false;
    s.ambient_color = Math::Color(0.06f, 0.06f, 0.08f, 1.0f);
    s.ambient_intensity = 0.6f;
    s.shadow_map_size = 1024;
    s.shadow_cascades = 4;
    s.shadow_max_distance = 70.0f;
    s.shadow_strength = 0.95f;
    s.forward_plus_enabled = true;
    s.taa_enabled = false;

    rs.camera().lookAt(Math::Vec3(0.0f, 6.0f, 10.0f), Math::Vec3(0.0f, 0.5f, -25.0f));
    rs.camera().fov_degrees = 50.0f;
    rs.camera().near_plane = 0.1f;
    rs.camera().far_plane = 150.0f;

    te.addDirectionalLight(Math::Vec3(-0.6f, -0.8f, -0.25f), Math::Color::white(), 3.2f);
    MaterialData matte;
    matte.name = "csm_matte";
    matte.base_color_factor = Math::Color(0.75f, 0.75f, 0.75f, 1.0f);
    matte.metallic_factor = 0.0f;
    matte.roughness_factor = 0.85f;
    te.addMesh(Procedural::wrapMesh(Procedural::makePlane(120.0f, 120.0f), matte, "floor"),
               Math::Vec3(0.0f, 0.0f, -25.0f), 1.0f, "floor");
    // Casters positioned across near, mid, and far CSM cascades.
    te.addMesh(Procedural::wrapMesh(Procedural::makeBox(2.2f, 4.5f, 2.2f), matte, "near_pillar"),
               Math::Vec3(1.5f, 2.25f, 1.0f), 1.0f, "near_pillar");
    te.addMesh(Procedural::wrapMesh(Procedural::makeBox(3.0f, 6.0f, 3.0f), matte, "mid_pillar"),
               Math::Vec3(2.0f, 3.0f, -18.0f), 1.0f, "mid_pillar");
    te.addMesh(Procedural::wrapMesh(Procedural::makeBox(4.0f, 8.0f, 4.0f), matte, "far_pillar"),
               Math::Vec3(3.0f, 4.0f, -42.0f), 1.0f, "far_pillar");

    s.shadows_enabled = false;
    Image unshadowed;
    CHECK(te.capture(unshadowed));

    s.shadows_enabled = true;
    s.framegraph = false;
    Image csm_forward;
    CHECK(te.capture(csm_forward));
    CHECK_EQ(rs.stats().shadow_cascades, 4u);
    CHECK_MSG(unshadowed.averageLuminance() > csm_forward.averageLuminance() + 0.015f,
              "4-cascade CSM casts shadows across the scene in Forward mode");

    // Check both lower half (near cascade) and upper-mid band (mid/far cascades) receive shadows.
    const float near_unsh = regionLuminance(unshadowed, 40, 120, 260, 195);
    const float near_sh   = regionLuminance(csm_forward, 40, 120, 260, 195);
    const float far_unsh  = regionLuminance(unshadowed, 40, 65, 260, 120);
    const float far_sh    = regionLuminance(csm_forward, 40, 65, 260, 120);
    CHECK_MSG(near_unsh > near_sh + 0.01f, "near cascade casts shadow");
    CHECK_MSG(far_unsh > far_sh + 0.005f, "mid/far cascades cast shadow");

    // FrameGraph mode with 4-cascade CSM also works cleanly.
    s.framegraph = true;
    s.fg_shadows = true;
    s.fg_ssao = false;
    s.fg_bloom = false;
    Image csm_fg;
    CHECK(te.capture(csm_fg));
    CHECK_EQ(rs.stats().shadow_cascades, 4u);
    CHECK(csm_fg.averageLuminance() > 0.05f);

    // Cascade debug visualization tints the scene distinctly.
    s.shadow_debug_cascades = true;
    Image csm_debug;
    CHECK(te.capture(csm_debug));
    CHECK(meanAbsDiff(csm_fg, csm_debug) > 0.03f);
}

TEST_GPU(p13_rendering_gpu, forward_plus_32_lights_matches_bruteforce_and_heatmap)
{
    if (!g_available) return;
    TestEngine te;
    if (!te.init(320, 200)) return;
    auto &rs = te.engine.render();
    auto &s = rs.settings();
    s.show_skybox = false;
    s.use_ibl = false;
    s.shadows_enabled = false;
    s.ambient_color = Math::Color(0.01f, 0.01f, 0.015f, 1.0f);
    s.ambient_intensity = 0.5f;
    s.taa_enabled = false;

    rs.camera().lookAt(Math::Vec3(0.0f, 8.5f, 16.0f), Math::Vec3(0.0f, 0.0f, -6.0f));
    rs.camera().fov_degrees = 52.0f;
    rs.camera().near_plane = 0.1f;
    rs.camera().far_plane = 120.0f;

    MaterialData floor_mat;
    floor_mat.name = "fp_floor";
    floor_mat.base_color_factor = Math::Color(0.85f, 0.85f, 0.85f, 1.0f);
    floor_mat.metallic_factor = 0.05f;
    floor_mat.roughness_factor = 0.65f;
    te.addMesh(Procedural::wrapMesh(Procedural::makePlane(48.0f, 48.0f), floor_mat, "floor"),
               Math::Vec3(0.0f, 0.0f, -6.0f), 1.0f, "floor");

    const Math::Color colors[6] = {
        {1.0f, 0.35f, 0.15f, 1.0f}, {0.15f, 0.85f, 1.0f, 1.0f}, {1.0f, 0.2f, 0.55f, 1.0f},
        {0.2f, 0.95f, 0.45f, 1.0f}, {0.65f, 0.3f, 1.0f, 1.0f},  {1.0f, 0.85f, 0.2f, 1.0f},
    };
    // 32 local lights (26 point + 6 spot) — 4x the legacy 8-light ceiling.
    for (int i = 0; i < 32; ++i)
    {
        const float gx = -12.0f + float(i % 8) * 3.4f;
        const float gz = 4.0f - float(i / 8) * 6.5f;
        const bool is_spot = (i >= 26);
        addLocalLight(te.engine.world(),
                      is_spot ? ECS::LightType::Spot : ECS::LightType::Point,
                      Math::Vec3(gx, is_spot ? 4.2f : 1.8f, gz),
                      Math::Vec3(-90.0f, 0.0f, 0.0f),
                      colors[i % 6], is_spot ? 24.0f : 10.0f, 7.5f);
    }

    s.forward_plus_enabled = true;
    s.forward_plus_tile_size = 16;
    s.forward_plus_debug_heatmap = false;
    Image fp_img;
    CHECK(te.capture(fp_img));
    CHECK_EQ(rs.stats().active_lights, 32u);
    CHECK_EQ(rs.stats().fp_local_lights, 32u);
    CHECK(rs.stats().fp_tiles_x > 0u && rs.stats().fp_tiles_y > 0u);
    CHECK(rs.stats().fp_avg_lights_per_tile < 32.0f);
    CHECK(fp_img.averageLuminance() > 0.06f);

    // Compare Forward+ tiled output against brute-force 32-light loop.
    s.forward_plus_enabled = false;
    Image brute_img;
    CHECK(te.capture(brute_img));
    const float mean_diff = meanAbsDiff(fp_img, brute_img);
    const float max_diff = fp_img.maxAbsDifference(brute_img);
    CHECK_MSG(mean_diff < 0.005f, "Forward+ matches brute-force 32-light evaluation");
    CHECK_MSG(max_diff < 0.03f, "Forward+ has no missing tile-boundary lights");

    // Heatmap visualization works and visibly overlays density.
    s.forward_plus_enabled = true;
    s.forward_plus_debug_heatmap = true;
    Image heat_img;
    CHECK(te.capture(heat_img));
    CHECK(meanAbsDiff(fp_img, heat_img) > 0.04f);
}

TEST_GPU(p13_rendering_gpu, taa_convergence_reprojection_and_cut_reset)
{
    if (!g_available) return;
    TestEngine te;
    if (!te.init(256, 160)) return;
    auto &rs = te.engine.render();
    auto &s = rs.settings();
    s.show_skybox = false;
    s.use_ibl = false;
    s.shadows_enabled = false;
    s.ambient_color = Math::Color(0.08f, 0.08f, 0.1f, 1.0f);
    s.ambient_intensity = 1.0f;

    rs.camera().lookAt(Math::Vec3(0.0f, 1.5f, 7.0f), Math::Vec3(0.0f, 1.0f, 0.0f));
    rs.camera().fov_degrees = 45.0f;
    te.addDirectionalLight(Math::Vec3(-0.4f, -0.8f, -0.5f), Math::Color::white(), 3.0f);

    MaterialData bright;
    bright.name = "rib";
    bright.base_color_factor = Math::Color(0.95f, 0.95f, 0.95f, 1.0f);
    bright.metallic_factor = 0.2f;
    bright.roughness_factor = 0.35f;
    MaterialData backdrop;
    backdrop.name = "backdrop";
    backdrop.base_color_factor = Math::Color(0.22f, 0.24f, 0.28f, 1.0f);
    backdrop.metallic_factor = 0.0f;
    backdrop.roughness_factor = 0.85f;
    te.addMesh(Procedural::wrapMesh(Procedural::makeBox(12.0f, 8.0f, 0.2f), backdrop, "backdrop"),
               Math::Vec3(0.0f, 1.0f, -2.0f), 1.0f, "backdrop");
    for (int i = -4; i <= 4; ++i)
    {
        const std::string rname = "rib_" + std::to_string(i + 4);
        te.addMesh(Procedural::wrapMesh(Procedural::makeBox(0.07f, 2.8f, 0.07f), bright, rname),
                   Math::Vec3(float(i) * 0.36f, 1.1f, 0.0f), 1.0f, rname);
        if (!te.engine.world().entities().empty())
        {
            ECS::Entity e = te.engine.world().entities().back();
            if (auto *tf = te.engine.world().getComponent<ECS::TransformComponent>(e))
                tf->setEulerDegrees(0.0f, 0.0f, 11.0f);
        }
    }

    // Forward mode TAA accumulation + convergence
    s.framegraph = false;
    s.use_pipeline_graph = false;
    s.taa_enabled = true;
    s.taa_blend = 0.88f;
    s.taa_variance_gamma = 1.25f;
    s.taa_sharpen = 0.15f;

    Image f1, f7, f8;
    for (int f = 1; f <= 8; ++f)
    {
        Image cur;
        CHECK(te.capture(cur));
        CHECK(rs.stats().taa_active);
        CHECK_EQ(rs.stats().taa_history_frames, (uint32_t)f);
        if (f == 1) f1 = cur;
        if (f == 7) f7 = cur;
        if (f == 8) f8 = cur;
    }
    CHECK(f8.averageLuminance() > 0.03f);
    CHECK_MSG(meanAbsDiff(f7, f8) < 0.02f, "TAA stabilizes cleanly across static frames");

    // Camera teleport (> 8m) automatically resets TAA history to prevent ghosting.
    rs.camera().lookAt(Math::Vec3(18.0f, 1.5f, 7.0f), Math::Vec3(18.0f, 1.0f, 0.0f));
    Image after_cut;
    CHECK(te.capture(after_cut));
    CHECK_EQ(rs.stats().taa_history_frames, 1u);

    // FrameGraph mode TAA
    rs.camera().lookAt(Math::Vec3(0.0f, 1.5f, 7.0f), Math::Vec3(0.0f, 1.0f, 0.0f));
    s.framegraph = true;
    s.fg_ssao = false;
    s.fg_bloom = false;
    rs.resetTaaHistory();
    Image fg1, fg2;
    CHECK(te.capture(fg1));
    CHECK(te.capture(fg2));
    CHECK(rs.stats().taa_active);
    CHECK_EQ(rs.stats().taa_history_frames, 2u);
    CHECK(fg2.averageLuminance() > 0.03f);

    // Visual Pipeline Graph with explicit GraphNodeKind::TAA node
    s.framegraph = false;
    s.use_pipeline_graph = true;
    s.taa_enabled = false; // driven explicitly by GraphNodeKind::TAA
    auto &pg = rs.pipelineGraph();
    pg.clear();
    const uint32_t n_scn = pg.addNode(Render::GraphNodeKind::ScenePass, Math::Vec2(40, 80));
    const uint32_t n_taa = pg.addNode(Render::GraphNodeKind::TAA, Math::Vec2(260, 80));
    const uint32_t n_cmp = pg.addNode(Render::GraphNodeKind::HdrComposite, Math::Vec2(480, 80));
    const uint32_t n_out = pg.addNode(Render::GraphNodeKind::ViewportOutput, Math::Vec2(700, 80));
    pg.addLink(n_scn, 0, n_taa, 0);
    pg.addLink(n_scn, 1, n_taa, 1);
    pg.addLink(n_taa, 0, n_cmp, 0);
    pg.addLink(n_cmp, 0, n_out, 0);
    CHECK(pg.compile());
    rs.resetTaaHistory();
    Image pg1, pg2;
    CHECK(te.capture(pg1));
    CHECK(te.capture(pg2));
    CHECK(rs.stats().taa_active);
    CHECK_EQ(rs.stats().taa_history_frames, 2u);
    CHECK(pg2.averageLuminance() > 0.03f);
}

TEST_GPU(p13_rendering_gpu, showcase_scene_load_roundtrip_and_captures)
{
    if (!g_available) return;
    const char *cap_dir = std::getenv("GENESIS_P13_CAPTURE_DIR");
    const uint32_t w = cap_dir ? 960u : 320u;
    const uint32_t h = cap_dir ? 540u : 180u;

    TestEngine te;
    if (!te.init(w, h, false, true)) return;
    const std::string scene_path = std::string(GENESIS_ASSET_DIR) + "/scenes/p13_lighting_showcase.scene.json";
    Scene::LoadResult res = Scene::loadFromFile(te.engine, scene_path, GENESIS_ASSET_DIR);
    CHECK_MSG(res.ok, res.error.c_str());
    if (!res.ok) return;

    auto &rs = te.engine.render();
    auto &s = rs.settings();
    CHECK(s.shadows_enabled);
    CHECK_EQ(s.shadow_cascades, 4u);
    CHECK(s.forward_plus_enabled);
    CHECK(s.taa_enabled);

    Image normal;
    for (int f = 0; f < 6; ++f)
        CHECK(te.capture(normal, 1.0f / 60.0f));
    CHECK_EQ(rs.stats().active_lights, 33u);
    CHECK_EQ(rs.stats().fp_local_lights, 32u);
    CHECK_EQ(rs.stats().shadow_cascades, 4u);
    CHECK(rs.stats().taa_active);
    CHECK(rs.stats().taa_history_frames >= 6u);
    CHECK(normal.averageLuminance() > 0.08f);

    if (cap_dir && *cap_dir)
    {
        std::filesystem::create_directories(cap_dir);
        const std::string prefix = std::string(cap_dir) + "/" + RHI::backendTypeName(g_backend);
        ResourceIO::writeImagePNG(prefix + "_p13_normal.png", normal.width, normal.height, normal.rgba.data());

        s.shadow_debug_cascades = true;
        Image csm_dbg;
        CHECK(te.capture(csm_dbg, 1.0f / 60.0f));
        ResourceIO::writeImagePNG(prefix + "_p13_csm_debug.png", csm_dbg.width, csm_dbg.height, csm_dbg.rgba.data());
        s.shadow_debug_cascades = false;

        s.forward_plus_debug_heatmap = true;
        Image fp_dbg;
        CHECK(te.capture(fp_dbg, 1.0f / 60.0f));
        ResourceIO::writeImagePNG(prefix + "_p13_fp_heatmap.png", fp_dbg.width, fp_dbg.height, fp_dbg.rgba.data());
        s.forward_plus_debug_heatmap = false;

        s.taa_enabled = false;
        Image no_taa;
        CHECK(te.capture(no_taa, 1.0f / 60.0f));
        CHECK(te.capture(no_taa, 1.0f / 60.0f));
        ResourceIO::writeImagePNG(prefix + "_p13_no_taa.png", no_taa.width, no_taa.height, no_taa.rgba.data());
        s.taa_enabled = true;
    }

    // Roundtrip save/load preserves all P1-3 render settings.
    const std::string tmp_scene = (std::filesystem::temp_directory_path() / "genesis_p13_roundtrip.scene.json").string();
    std::string save_err;
    CHECK(Scene::saveToFile(te.engine, tmp_scene, GENESIS_ASSET_DIR, "P13 Roundtrip", &save_err));
    s.shadow_cascades = 1;
    s.forward_plus_enabled = false;
    s.taa_enabled = false;
    te.engine.world().clear();
    Scene::LoadResult res2 = Scene::loadFromFile(te.engine, tmp_scene, GENESIS_ASSET_DIR);
    CHECK_MSG(res2.ok, res2.error.c_str());
    CHECK_EQ(rs.settings().shadow_cascades, 4u);
    CHECK(rs.settings().forward_plus_enabled);
    CHECK(rs.settings().taa_enabled);
    CHECK_EQ(rs.settings().shadow_map_size, 2048u);
    std::error_code ec;
    std::filesystem::remove(tmp_scene, ec);
}

#if defined(GENESIS_RHI_WEBGPU) && GENESIS_RHI_WEBGPU
TEST_GPU(p13_rendering_gpu, wgsl_naga_validation)
{
    if (g_backend != RHI::BackendType::WebGPU) SKIP("WebGPU-only Naga WGSL validation");
    TestEngine te;
    if (!te.init(64, 64)) return;
    auto *wgpu_dev = static_cast<RHI::WebGPUDevice *>(te.engine.render().device());
    CHECK(wgpu_dev != nullptr && wgpu_dev->wgDevice() != nullptr);
    if (!wgpu_dev || !wgpu_dev->wgDevice()) return;

    const char *names[] = {
        "scene/pbr_mesh.vert",
        "scene/pbr_mesh.frag",
        "scene/skybox.frag",
        "post/taa.frag",
    };
    for (const char *name : names)
    {
        const Shaders::ShaderBinary *bin = Shaders::findShader(name);
        CHECK_MSG(bin != nullptr && bin->wgsl != nullptr && bin->wgsl_size > 0, name);
        if (!bin || !bin->wgsl) continue;

        wgpu_dev->pushValidationScope();
        WGPUShaderSourceWGSL wgsl{};
        wgsl.chain.sType = WGPUSType_ShaderSourceWGSL;
        wgsl.code = {bin->wgsl, bin->wgsl_size};
        WGPUShaderModuleDescriptor md{};
        md.nextInChain = reinterpret_cast<WGPUChainedStruct *>(&wgsl);
        WGPUShaderModule mod = wgpuDeviceCreateShaderModule(wgpu_dev->wgDevice(), &md);
        const bool valid = wgpu_dev->popValidationScope(name);
        CHECK_MSG(mod != nullptr, name);
        CHECK_MSG(valid, name);
        if (mod) wgpuShaderModuleRelease(mod);
    }
}
#endif
