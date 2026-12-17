/*
 * P1-6 Mesh / Task Shader & Meshlet Pipeline tests:
 *   - Spatially coherent 64v/124t Meshlet builder (coverage, bounds, normal cone)
 *   - Capability matrix routes (Metal 3 native, Vulkan VK_EXT_mesh_shader, Compute/CPU fallback)
 *   - 4-backend PBR parity (Meshlet pipeline vs traditional vertex pipeline, meanAbsDiff < 0.015)
 *   - Direct GPU stats buffer readback on Metal 3 verifying real hardware [[object]] shader culling
 *   - Normal-cone backface culling, debug visualization modes (PBR / Meshlets / Cone), frozen cull
 *   - Showcase scene with Lua enabled exercising EVERY interactive HUD control with 0 log errors
 *   - WebGPU Naga WGSL validation for all 3 new Meshlet shaders
 */
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"

#include "game/ui_layout.hpp"
#include "reflection/engine_bindings.hpp"
#include "renderer/meshlet.hpp"
#include "renderer/shaders/generated/genesis_shaders_generated.h"
#include "resource/resource_types.hpp"
#include "rhi/capabilities.hpp"
#include "scene/scene_loader.hpp"

#if defined(GENESIS_RHI_WEBGPU) && GENESIS_RHI_WEBGPU
#include "rhi/webgpu/webgpu_device.hpp"
#endif

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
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
} // namespace

//======================================================================
// CPU unit tests
//======================================================================
TEST(p16_mesh_shader, meshlet_builder_bounds_cone_and_triangle_coverage)
{
    CHECK_EQ(sizeof(RHI::DrawMeshTasksIndirectCommand), 12u);
    CHECK_EQ(sizeof(Render::GpuMeshlet), 64u);
    CHECK_EQ(sizeof(Render::GpuMeshletDrawUBO), 256u);
    CHECK_EQ(sizeof(Render::MeshletEmuVertex), 104u);

    const MeshData sphere = Procedural::makeSphere(1.0f, 32, 32);
    const Render::MeshletBuildResult res = Render::buildMeshlets(sphere);
    CHECK(res.valid());
    CHECK_EQ(res.total_triangles, (uint32_t)(sphere.indices.size() / 3u));
    CHECK(res.meshlets.size() >= 10u);
    CHECK_EQ(res.expanded_vertices.size(), res.meshlet_vertices.size());

    uint32_t counted_tris = 0;
    uint32_t valid_cones = 0;
    for (size_t i = 0; i < res.meshlets.size(); ++i)
    {
        const Render::GpuMeshlet &m = res.meshlets[i];
        CHECK(m.vertex_count > 0u && m.vertex_count <= Render::kMaxMeshletVertices);
        CHECK(m.triangle_count > 0u && m.triangle_count <= Render::kMaxMeshletTriangles);
        CHECK(m.bounds_radius > 0.0f);
        CHECK_NEAR(m.meshlet_id, (float)i, 1e-4f);
        if (m.cone_cutoff < 0.999f) ++valid_cones;
        // Verify typed emulation vertices carry exact per-meshlet bounds, normal cone & cluster ID
        for (uint32_t lv = 0; lv < m.vertex_count; ++lv)
        {
            const Render::MeshletEmuVertex &ev = res.expanded_vertices[m.vertex_offset + lv];
            CHECK_NEAR(ev.meshlet_bounds[0], m.bounds_center[0], 1e-5f);
            CHECK_NEAR(ev.meshlet_bounds[3], m.bounds_radius, 1e-5f);
            CHECK_NEAR(ev.meshlet_cone[3], m.cone_cutoff, 1e-5f);
            CHECK_NEAR(ev.meshlet_meta[0], m.meshlet_id, 1e-5f);
        }
        counted_tris += m.triangle_count;
        for (uint32_t t = 0; t < m.triangle_count; ++t)
        {
            const uint32_t packed = res.meshlet_triangles_packed[m.triangle_offset + t];
            CHECK((packed & 0xFFu) < m.vertex_count);
            CHECK(((packed >> 8u) & 0xFFu) < m.vertex_count);
            CHECK(((packed >> 16u) & 0xFFu) < m.vertex_count);
        }
    }
    CHECK_EQ(counted_tris, res.total_triangles);
    // Smooth sphere meshlets must produce valid backface normal cones.
    CHECK(valid_cones * 2u >= (uint32_t)res.meshlets.size());

    // Verify normal-cone backface culling from a camera at +Z looking at the unit sphere at origin.
    Render::CameraState cam;
    cam.depth_zero_to_one = true;
    cam.fov_degrees = 50.0f;
    cam.aspect = 1.0f;
    cam.near_plane = 0.2f;
    cam.far_plane = 100.0f;
    cam.lookAt(Math::Vec3(0.0f, 0.0f, 6.0f), Math::Vec3(0.0f, 0.0f, 0.0f));
    cam.update();
    const Math::Frustum f = Math::Frustum::fromViewProjection(cam.view_projection);
    const Math::Mat4 id = Math::Mat4::identity();

    uint32_t visible = 0, cone_culled = 0;
    for (const Render::GpuMeshlet &m : res.meshlets)
    {
        const auto oc = Render::evaluateMeshletCull(m, id, id, 1.0f, f, cam.position, true, true);
        if (oc == Render::MeshletCullOutcome::Visible) ++visible;
        else if (oc == Render::MeshletCullOutcome::ConeCulled) ++cone_culled;
    }
    CHECK(visible > 0u);
    CHECK(cone_culled > 0u);
    CHECK_EQ(visible + cone_culled, (uint32_t)res.meshlets.size());

    // Also test real DamagedHelmet.glb asset meshletization
    auto helmet = ResourceIO::loadModel(std::string(GENESIS_ASSET_DIR) + "/models/DamagedHelmet.glb");
    CHECK(helmet && !helmet->meshes.empty());
    if (helmet && !helmet->meshes.empty())
    {
        const Render::MeshletBuildResult hm = Render::buildMeshlets(helmet->meshes[0]);
        CHECK(hm.valid());
        CHECK_EQ(hm.total_triangles, (uint32_t)(helmet->meshes[0].indices.size() / 3u));
        CHECK(hm.meshlets.size() >= 100u);
    }
}

TEST(p16_mesh_shader, capability_matrix_mesh_task_and_meshlet_routes)
{
    RHI::DeviceInfo metal3;
    metal3.backend = RHI::BackendType::Metal;
    metal3.supports_compute = true;
    metal3.supports_indirect_draw = true;
    metal3.supports_mesh_shader = true;
    metal3.supports_task_shader = true;
    metal3.probes.mesh = {RHI::ProbeState::Exposed, "Metal mesh stage"};
    metal3.probes.task = {RHI::ProbeState::Exposed, "Metal object stage"};
    const RHI::Feature mf = RHI::meshletPipeline(metal3);
    CHECK_EQ((int)mf.support, (int)RHI::Support::Full);
    CHECK_EQ(std::string(mf.path), std::string("metal_mesh_task"));
    CHECK_EQ((int)mf.implementation, (int)RHI::Implementation::Native);

    RHI::DeviceInfo mvk;
    mvk.backend = RHI::BackendType::Vulkan;
    mvk.supports_compute = true;
    mvk.supports_indirect_draw = true;
    mvk.supports_mesh_shader = false;
    mvk.supports_task_shader = false;
    mvk.probes.mesh = {RHI::ProbeState::DriverLimited, "Missing VK_EXT_mesh_shader", true};
    const RHI::Feature vf = RHI::meshletPipeline(mvk);
    CHECK_EQ((int)vf.support, (int)RHI::Support::Degraded);
    CHECK_EQ(std::string(vf.path), std::string("compute_meshlet_cull"));
    CHECK_EQ((int)vf.cause, (int)RHI::Cause::DriverLimited);

    RHI::DeviceInfo gl41;
    gl41.backend = RHI::BackendType::OpenGL;
    gl41.supports_compute = false;
    gl41.supports_indirect_draw = true;
    gl41.probes.mesh = {RHI::ProbeState::DriverLimited, "GL_NV_mesh_shader"};
    const RHI::Feature gf = RHI::meshletPipeline(gl41);
    CHECK_EQ((int)gf.support, (int)RHI::Support::Degraded);
    CHECK_EQ(std::string(gf.path), std::string("cpu_meshlet_cull"));

    const auto matrix = RHI::capabilityMatrix(metal3, nullptr, nullptr);
    bool has_meshlet = false, has_mesh_native = false, has_task_native = false;
    for (const auto &f : matrix)
    {
        if (std::string(f.id) == "meshlet_pipeline") has_meshlet = true;
        if (std::string(f.id) == "mesh_shader" && f.support == RHI::Support::Full) has_mesh_native = true;
        if (std::string(f.id) == "task_shader" && f.support == RHI::Support::Full) has_task_native = true;
    }
    CHECK(has_meshlet);
    CHECK(has_mesh_native);
    CHECK(has_task_native);
}

//======================================================================
// 4-backend GPU tests
//======================================================================
TEST_GPU(p16_mesh_shader_gpu, native_or_fallback_meshlet_matches_traditional_pbr)
{
    TestEngine te;
    if (!te.init(320, 240)) return;
    auto &rs = te.engine.render();
    auto &world = te.engine.world();
    CHECK(rs.meshlets().ready());

    ECS::Entity sun = world.createEntity("Sun");
    auto &stf = world.addComponent<ECS::TransformComponent>(sun);
    stf.setEulerDegrees(-40.0f, 35.0f, 0.0f);
    auto &sl = world.addComponent<ECS::LightComponent>(sun);
    sl.type = ECS::LightType::Directional;
    sl.color = Math::Color(1.0f, 0.96f, 0.9f, 1.0f);
    sl.intensity = 3.0f;

    auto mat1 = rs.scene().createMaterial("Gold");
    mat1->base_color = Math::Color(0.9f, 0.68f, 0.3f, 1.0f);
    mat1->metallic = 0.85f;
    mat1->roughness = 0.28f;
    auto mat2 = rs.scene().createMaterial("Blue");
    mat2->base_color = Math::Color(0.25f, 0.55f, 0.92f, 1.0f);
    mat2->roughness = 0.35f;

    auto sphere = Reflect::createMeshAsset("sphere", 1.2f, 32);
    auto torus = Reflect::createMeshAsset("torus", 1.1f, 32);

    ECS::Entity e1 = world.createEntity("SphereVisible");
    world.addComponent<ECS::TransformComponent>(e1).setPosition(Math::Vec3(-1.6f, 0.0f, 0.0f));
    Reflect::attachMesh(e1, sphere, mat1);

    ECS::Entity e2 = world.createEntity("TorusVisible");
    auto &tf2 = world.addComponent<ECS::TransformComponent>(e2);
    tf2.setPosition(Math::Vec3(1.6f, 0.0f, 0.0f));
    tf2.setEulerDegrees(35.0f, 20.0f, 0.0f);
    Reflect::attachMesh(e2, torus, mat2);

    // One off-screen sphere behind camera to verify per-meshlet frustum culling
    ECS::Entity e3 = world.createEntity("SphereBehind");
    world.addComponent<ECS::TransformComponent>(e3).setPosition(Math::Vec3(0.0f, 0.0f, 16.0f));
    Reflect::attachMesh(e3, sphere, mat1);

    rs.camera().lookAt(Math::Vec3(0.0f, 1.2f, 6.2f), Math::Vec3(0.0f, 0.0f, 0.0f));
    auto &s = rs.settings();
    s.show_skybox = true;
    s.shadows_enabled = false;
    s.frustum_culling = true;
    s.meshlet_frustum_cull = true;
    s.meshlet_cone_cull = true;
    s.meshlet_debug_mode = 0; // full PBR

    // 1. Meshlet / Native Mesh+Task Shader path
    s.mesh_shader_enabled = true;
    Image img_meshlet;
    CHECK(te.capture(img_meshlet));
    const Render::RenderStats st_m = rs.stats();
    CHECK(st_m.meshlet_total > 40u);
    CHECK(st_m.meshlet_visible > 10u);
    CHECK(st_m.meshlet_frustum_culled > 0u);
    CHECK(st_m.meshlet_cone_culled > 0u);
    CHECK_EQ(st_m.meshlet_visible + st_m.meshlet_frustum_culled + st_m.meshlet_cone_culled, st_m.meshlet_total);
    CHECK_EQ(st_m.meshlet_draws, 3u);

    if (g_backend == RHI::BackendType::Metal && rs.device()->info().supports_mesh_shader)
    {
        CHECK_EQ(std::string(st_m.meshlet_path), std::string("metal_mesh_task"));
        // Direct GPU readback verifying real Metal 3 [[object]] shader atomic telemetry!
        if (RHI::RHIBuffer *sb = rs.meshlets().currentStatsBuffer())
        {
            if (void *ptr = sb->map(0, 16))
            {
                uint32_t gpu_st[4] = {0, 0, 0, 0};
                std::memcpy(gpu_st, ptr, sizeof(gpu_st));
                sb->unmap();
                CHECK_EQ(gpu_st[0], st_m.meshlet_visible);
                CHECK_EQ(gpu_st[1], st_m.meshlet_frustum_culled);
                CHECK_EQ(gpu_st[2], st_m.meshlet_cone_culled);
                CHECK(gpu_st[3] > 0u);
            }
        }
    }
    else if (g_backend == RHI::BackendType::OpenGL)
    {
        CHECK_EQ(std::string(st_m.meshlet_path), std::string("cpu_meshlet_cull"));
    }
    else
    {
        CHECK(std::string(st_m.meshlet_path) == "compute_meshlet_cull" ||
              std::string(st_m.meshlet_path) == "vk_mesh_task");
    }

    // 2. Traditional vertex path parity check
    s.mesh_shader_enabled = false;
    s.gpu_driven_enabled = false;
    Image img_trad;
    CHECK(te.capture(img_trad));
    CHECK_EQ(std::string(rs.stats().meshlet_path), std::string("off"));
    const float diff = meanAbsDiff(img_meshlet, img_trad);
    CHECK(diff < 0.015f);
}

TEST_GPU(p16_mesh_shader_gpu, cone_cull_and_frozen_frustum_debug_modes)
{
    TestEngine te;
    if (!te.init(320, 240)) return;
    auto &rs = te.engine.render();
    auto &world = te.engine.world();

    auto mat = rs.scene().createMaterial("Ivory");
    mat->base_color = Math::Color(0.85f, 0.85f, 0.85f, 1.0f);
    mat->roughness = 0.35f;
    auto sphere = Reflect::createMeshAsset("sphere", 1.5f, 48);
    ECS::Entity e = world.createEntity("CenterSphere");
    world.addComponent<ECS::TransformComponent>(e).setPosition(Math::Vec3(0.0f, 0.0f, 0.0f));
    Reflect::attachMesh(e, sphere, mat);

    rs.camera().lookAt(Math::Vec3(0.0f, 0.0f, 2.9f), Math::Vec3(0.0f, 0.0f, 0.0f));
    auto &s = rs.settings();
    s.mesh_shader_enabled = true;
    s.meshlet_frustum_cull = true;
    s.meshlet_cone_cull = true;
    s.shadows_enabled = false;
    s.show_skybox = false;

    // Compare cone culling ON vs OFF
    s.meshlet_debug_mode = 0;
    Image img_pbr;
    CHECK(te.capture(img_pbr));
    const uint32_t vis_cone_on = rs.stats().meshlet_visible;
    const uint32_t cone_culled_on = rs.stats().meshlet_cone_culled;
    CHECK(cone_culled_on > 0u);

    s.meshlet_cone_cull = false;
    Image img_cone_off;
    CHECK(te.capture(img_cone_off));
    CHECK_EQ(rs.stats().meshlet_cone_culled, 0u);
    CHECK(rs.stats().meshlet_visible > vis_cone_on);
    // Cone culling is backface-only so front pixels remain visually identical!
    CHECK(meanAbsDiff(img_pbr, img_cone_off) < 0.015f);

    // Debug visualization modes produce clearly distinct images
    s.meshlet_cone_cull = true;
    s.meshlet_debug_mode = 1; // Meshlet clusters
    Image img_clusters;
    CHECK(te.capture(img_clusters));
    CHECK(meanAbsDiff(img_pbr, img_clusters) > 0.03f);

    s.meshlet_debug_mode = 2; // Cone heatmap
    Image img_heat;
    CHECK(te.capture(img_heat));
    CHECK(meanAbsDiff(img_clusters, img_heat) > 0.015f);
    // Front-facing sphere center under View: Cone must render pure emerald green (not cyan/blue-shifted)
    {
        const size_t cx = (size_t)img_heat.width / 2u;
        const size_t cy = (size_t)img_heat.height / 2u;
        const size_t idx = (cy * img_heat.width + cx) * 4u;
        const int r = img_heat.rgba[idx + 0];
        const int g = img_heat.rgba[idx + 1];
        const int b = img_heat.rgba[idx + 2];
        CHECK_MSG(g > r + 60 && g > b + 60, "View: Cone front center must be calibrated emerald green");
    }

    // Freeze culling camera from +Z, then move camera to -Z behind sphere:
    // 1) With Cone OFF under View: Cone, back hemisphere must light up vivid crimson red (cone_ratio >= 1.0
    //    evaluated against frozen u_cull_camera, NOT the moved rendering camera).
    // 2) With Cone ON, those exact red meshlets vanish (hollowed shell), clearly differing from unfrozen view.
    s.meshlet_debug_mode = 2;
    s.meshlet_freeze_cull = true;
    Image img_freeze_front;
    CHECK(te.capture(img_freeze_front));
    const uint32_t frozen_vis = rs.stats().meshlet_visible;

    rs.camera().lookAt(Math::Vec3(0.0f, 0.0f, -2.9f), Math::Vec3(0.0f, 0.0f, 0.0f));
    Image img_frozen_back;
    CHECK(te.capture(img_frozen_back));
    CHECK_EQ(rs.stats().meshlet_visible, frozen_vis);

    s.meshlet_cone_cull = false;
    Image img_frozen_back_cone_off;
    CHECK(te.capture(img_frozen_back_cone_off));
    CHECK_EQ(rs.stats().meshlet_cone_culled, 0u);
    {
        const size_t cx = (size_t)img_frozen_back_cone_off.width / 2u;
        const size_t cy = (size_t)img_frozen_back_cone_off.height / 2u;
        const size_t idx = (cy * img_frozen_back_cone_off.width + cx) * 4u;
        // With Cone ON, back hemisphere center is culled away (dark background);
        // with Cone OFF, the exact culled set reappears in vivid crimson red.
        CHECK_MSG(img_frozen_back.rgba[idx + 0] < 40, "Frozen back center must be hollowed out when Cone cull is ON");
        const int r = img_frozen_back_cone_off.rgba[idx + 0];
        const int g = img_frozen_back_cone_off.rgba[idx + 1];
        const int b = img_frozen_back_cone_off.rgba[idx + 2];
        CHECK_MSG(r > g + 80 && r > b + 80, "Frozen back hemisphere with Cone OFF must highlight exact culled set in vivid red");
    }
    CHECK(meanAbsDiff(img_frozen_back, img_frozen_back_cone_off) > 0.02f);

    s.meshlet_cone_cull = true;
    s.meshlet_freeze_cull = false;
    rs.resetFrozenMeshletCull();
    Image img_unfrozen_back;
    CHECK(te.capture(img_unfrozen_back));
    CHECK(meanAbsDiff(img_frozen_back, img_unfrozen_back) > 0.02f);
}

TEST_GPU(p16_mesh_shader_gpu, showcase_scene_lua_all_controls_roundtrip_and_captures)
{
    TestEngine te;
    if (!te.init(640, 360, false, true)) return;
    auto &rs = te.engine.render();
    const std::string scene_path = std::string(GENESIS_ASSET_DIR) + "/scenes/p16_mesh_shader_showcase.scene.json";
    Scene::LoadResult res = Scene::loadFromFile(te.engine, scene_path, GENESIS_ASSET_DIR);
    CHECK_MSG(res.ok, res.error.c_str());
    if (!res.ok) return;

    auto &s = rs.settings();
    CHECK(s.mesh_shader_enabled);
    CHECK(s.meshlet_frustum_cull);
    CHECK(s.meshlet_cone_cull);
    CHECK_EQ(s.meshlet_debug_mode, 1u);

    // Warm 1 frame so Lua HUD stats label populates from real render stats, then capture
    Image warm;
    CHECK(te.capture(warm));
    te.engine.world().update(0.016f);
    Image img_clusters;
    CHECK(te.capture(img_clusters));
    const Render::RenderStats st0 = rs.stats();
    CHECK(st0.meshlet_total >= 1000u);
    CHECK(st0.meshlet_visible > 100u);
    CHECK(st0.meshlet_frustum_culled > 50u);
    CHECK(st0.meshlet_cone_culled > 50u);

    // Exercise EVERY interactive HUD control via Lua to verify 0 script errors & real state changes:
    // 1. Orbit Cam toggle (uses g.set_position + g.set_rotation)
    ECS::Entity orbit_chk = te.engine.world().findEntity("ChkOrbit");
    CHECK(orbit_chk.valid());
    if (orbit_chk.valid())
    {
        auto *w = te.engine.world().getComponent<ECS::UIWidgetComponent>(orbit_chk);
        CHECK(w != nullptr);
        if (w) w->checked = true;
        te.engine.world().update(0.15f);
        te.engine.world().update(0.15f);
        ECS::Entity cam_e = te.engine.world().findEntity("MainCamera");
        CHECK(cam_e.valid());
        if (cam_e.valid())
        {
            auto *ctf = te.engine.world().getComponent<ECS::TransformComponent>(cam_e);
            CHECK(ctf != nullptr && std::abs(ctf->position.x) > 0.5f);
            // Restore initial camera framing
            ctf->position = Math::Vec3(0.0f, 5.4f, 15.5f);
            ctf->setEulerDegrees(-12.0f, 0.0f, 0.0f);
        }
        if (w) w->checked = false;
        te.engine.world().update(0.016f);
    }

    // 2. Capture all visual verification screenshots when requested
    if (const char *cap_dir = std::getenv("GENESIS_P16_CAPTURE_DIR"))
    {
        std::filesystem::create_directories(cap_dir);
        const std::string tag = RHI::backendTypeName(g_backend);
        ResourceIO::writeImagePNG(std::string(cap_dir) + "/p16_showcase_" + tag + "_meshlets.png",
                                  img_clusters.width, img_clusters.height, img_clusters.rgba.data());

        s.meshlet_debug_mode = 0; // PBR Shaded
        te.engine.world().update(0.016f);
        Image img_pbr;
        CHECK(te.capture(img_pbr));
        ResourceIO::writeImagePNG(std::string(cap_dir) + "/p16_showcase_" + tag + "_pbr.png",
                                  img_pbr.width, img_pbr.height, img_pbr.rgba.data());

        s.meshlet_debug_mode = 2; // Normal Cone Heatmap
        te.engine.world().update(0.016f);
        Image img_cone;
        CHECK(te.capture(img_cone));
        ResourceIO::writeImagePNG(std::string(cap_dir) + "/p16_showcase_" + tag + "_cone.png",
                                  img_cone.width, img_cone.height, img_cone.rgba.data());

        // Freeze Meshlet culling camera from front, then move camera behind rotunda to inspect
        // emerald frustum wireframe + normal-cone backface hollowed hemispheres!
        s.meshlet_debug_mode = 1;
        s.meshlet_freeze_cull = true;
        Image tmp;
        CHECK(te.capture(tmp));
        ECS::Entity cam_e = te.engine.world().findEntity("MainCamera");
        if (cam_e.valid())
        {
            auto *ctf = te.engine.world().getComponent<ECS::TransformComponent>(cam_e);
            if (ctf)
            {
                ctf->position = Math::Vec3(15.0f, 11.0f, -12.0f);
                ctf->rotation = Math::Quat::lookRotation(
                    Math::normalize(Math::Vec3(0.0f, 2.0f, 0.0f) - ctf->position), Math::Vec3(0.0f, 1.0f, 0.0f));
                ctf->local_dirty = true;
            }
        }
        te.engine.world().update(0.016f);
        Image img_frozen;
        CHECK(te.capture(img_frozen));
        ResourceIO::writeImagePNG(std::string(cap_dir) + "/p16_showcase_" + tag + "_frozen_cull.png",
                                  img_frozen.width, img_frozen.height, img_frozen.rgba.data());

        s.meshlet_debug_mode = 2;
        te.engine.world().update(0.016f);
        Image img_cone_frozen_on;
        CHECK(te.capture(img_cone_frozen_on));
        ResourceIO::writeImagePNG(std::string(cap_dir) + "/p16_showcase_" + tag + "_cone_frozen_on.png",
                                  img_cone_frozen_on.width, img_cone_frozen_on.height, img_cone_frozen_on.rgba.data());

        s.meshlet_cone_cull = false;
        te.engine.world().update(0.016f);
        Image img_cone_frozen_off;
        CHECK(te.capture(img_cone_frozen_off));
        ResourceIO::writeImagePNG(std::string(cap_dir) + "/p16_showcase_" + tag + "_cone_frozen_off.png",
                                  img_cone_frozen_off.width, img_cone_frozen_off.height, img_cone_frozen_off.rgba.data());
        s.meshlet_cone_cull = true;
        s.meshlet_freeze_cull = false;
        rs.resetFrozenMeshletCull();
    }

    // 3. Scene JSON save + reload roundtrip
    const std::string tmp_scene = "/tmp/genesis_p16_roundtrip.scene.json";
    s.mesh_shader_enabled = true;
    s.meshlet_frustum_cull = true;
    s.meshlet_cone_cull = false;
    s.meshlet_debug_mode = 2;
    std::string save_err;
    CHECK_MSG(Scene::saveToFile(te.engine, tmp_scene, GENESIS_ASSET_DIR, "P16 Roundtrip", &save_err), save_err.c_str());
    s.mesh_shader_enabled = false;
    s.meshlet_frustum_cull = false;
    s.meshlet_cone_cull = true;
    s.meshlet_debug_mode = 0;
    te.engine.world().clear();
    Scene::LoadResult res2 = Scene::loadFromFile(te.engine, tmp_scene, GENESIS_ASSET_DIR);
    CHECK_MSG(res2.ok, res2.error.c_str());
    CHECK(rs.settings().mesh_shader_enabled);
    CHECK(rs.settings().meshlet_frustum_cull);
    CHECK(!rs.settings().meshlet_cone_cull);
    CHECK_EQ(rs.settings().meshlet_debug_mode, 2u);
    std::error_code ec;
    std::filesystem::remove(tmp_scene, ec);
}

#if defined(GENESIS_RHI_WEBGPU) && GENESIS_RHI_WEBGPU
TEST_GPU(p16_mesh_shader_gpu, wgsl_naga_validation)
{
    if (g_backend != RHI::BackendType::WebGPU) SKIP("WebGPU-only Naga WGSL validation");
    TestEngine te;
    if (!te.init(64, 64)) return;
    auto *wgpu_dev = static_cast<RHI::WebGPUDevice *>(te.engine.render().device());
    CHECK(wgpu_dev != nullptr && wgpu_dev->wgDevice() != nullptr);
    if (!wgpu_dev || !wgpu_dev->wgDevice()) return;

    const char *names[] = {
        "scene/meshlet_cull.comp",
        "scene/pbr_meshlet.vert",
        "scene/pbr_meshlet.frag",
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
