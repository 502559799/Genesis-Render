/*
 * P1-5 GPU Driven indirect rendering & GPU frustum culling tests:
 *   - Indirect command / std430 / std140 struct layouts & GpuDrivenPlan batching
 *   - Sphere-frustum & max-distance culling + frustum corner reconstruction
 *   - RHI capabilityMatrix `gpu_driven` native vs OpenGL 4.1 fallback classification
 *   - Low-level 4-backend RHI `drawIndexedIndirect` rendering verification
 *   - GPU Compute culling + indirect PBR/shadow rendering parity vs traditional per-draw
 *   - Direct GPU indirect-buffer readback verifying compute atomicAdd counts
 *   - Frozen cull frustum wireframe + max-distance culling + showcase scene & JSON roundtrip
 *   - WebGPU Naga WGSL validation for all 3 new P1-5 shaders
 */
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"

#include "renderer/gpu_driven.hpp"
#include "game/ui_layout.hpp"
#include "reflection/engine_bindings.hpp"
#include "renderer/shaders/generated/genesis_shaders_generated.h"
#include "rhi/capabilities.hpp"
#include "resource/resource_types.hpp"
#include "scene/scene_loader.hpp"

#if defined(GENESIS_RHI_WEBGPU) && GENESIS_RHI_WEBGPU
#include "rhi/webgpu/webgpu_device.hpp"
#include "rhi/webgpu/webgpu_wgsl_reflect.h"
#endif

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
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

    bool hasNonBlackPixels(const Image &img, float min_mean_luma = 0.02f)
    {
        if (!img.valid()) return false;
        double sum = 0.0;
        const size_t n = (size_t)img.width * img.height;
        for (size_t i = 0; i < n; ++i)
        {
            const float r = img.rgba[i * 4 + 0] / 255.0f;
            const float g = img.rgba[i * 4 + 1] / 255.0f;
            const float b = img.rgba[i * 4 + 2] / 255.0f;
            sum += 0.2126 * r + 0.7152 * g + 0.0722 * b;
        }
        return (sum / (double)n) >= min_mean_luma;
    }
} // namespace

//======================================================================
// CPU unit tests
//======================================================================
TEST(p15_gpu_driven, indirect_struct_layouts_and_batch_planning)
{
    CHECK_EQ(sizeof(RHI::DrawIndirectCommand), 16u);
    CHECK_EQ(sizeof(RHI::DrawIndexedIndirectCommand), 20u);
    CHECK_EQ(sizeof(Render::GpuInstanceData), 160u);
    CHECK_EQ(sizeof(Render::GpuBatchInfo), 16u);
    CHECK_EQ(sizeof(Render::GpuCullParamsUBO), 144u);
    CHECK_EQ(sizeof(Render::GpuInstancedChunkUBO), 16384u);

    // Dummy pointers (never dereferenced for GPU calls during plan build).
    Render::GpuMesh mesh_a{}, mesh_b{}, mesh_anim{};
    mesh_a.vertex_buffer = reinterpret_cast<RHI::RHIBuffer *>(0x1000);
    mesh_a.index_buffer = reinterpret_cast<RHI::RHIBuffer *>(0x1008);
    mesh_a.index_count = 36;
    mesh_b.vertex_buffer = reinterpret_cast<RHI::RHIBuffer *>(0x2000);
    mesh_b.index_buffer = reinterpret_cast<RHI::RHIBuffer *>(0x2008);
    mesh_b.index_count = 72;
    mesh_anim = mesh_a;
    mesh_anim.animated_vertex_buffer = reinterpret_cast<RHI::RHIBuffer *>(0x3000);
    mesh_anim.use_animated_vertex_buffer = true;

    Render::Material mat_opaque{}, mat_trans{};
    mat_opaque.blend = Render::MaterialBlend::Opaque;
    mat_trans.blend = Render::MaterialBlend::Transparent;

    auto makeItem = [&](Render::GpuMesh *m, Render::Material *mat, float x) {
        Render::RenderItem it;
        it.mesh = m;
        it.material = mat;
        it.model = Math::Mat4::translate(Math::Vec3(x, 0.0f, 0.0f));
        it.normal_matrix = Math::Mat4::identity();
        it.world_bounds.minPoint = Math::Vec3(x - 0.5f, -0.5f, -0.5f);
        it.world_bounds.maxPoint = Math::Vec3(x + 0.5f, 0.5f, 0.5f);
        it.world_bounds.valid = true;
        return it;
    };

    std::vector<Render::RenderItem> items;
    // 5 instances of (mesh_a, mat_opaque) -> batch 0
    for (int i = 0; i < 5; ++i) items.push_back(makeItem(&mesh_a, &mat_opaque, (float)i * 2.0f));
    // 3 instances of (mesh_b, mat_opaque) -> batch 1
    for (int i = 0; i < 3; ++i) items.push_back(makeItem(&mesh_b, &mat_opaque, 20.0f + (float)i * 2.0f));
    // 1 single instance (below min_batch=2) -> fallback
    Render::GpuMesh mesh_single = mesh_a;
    items.push_back(makeItem(&mesh_single, &mat_opaque, -10.0f));
    // 1 transparent item -> fallback
    items.push_back(makeItem(&mesh_a, &mat_trans, -15.0f));
    // 1 animated vertex buffer item -> fallback
    items.push_back(makeItem(&mesh_anim, &mat_opaque, -20.0f));

    const Render::GpuDrivenPlan plan = Render::GpuDrivenPlan::build(items, 2);
    CHECK_EQ(plan.batches.size(), 2u);
    CHECK_EQ(plan.instances.size(), 8u);
    CHECK_EQ(plan.batch_infos.size(), 2u);
    CHECK_EQ(plan.fallback_items.size(), 3u);

    CHECK_EQ(plan.batches[0].instance_count, 5u);
    CHECK_EQ(plan.batches[0].first_visible_offset, 0u);
    CHECK_EQ(plan.batches[1].instance_count, 3u);
    CHECK_EQ(plan.batches[1].first_visible_offset, 5u);

    // Check sphere bounds radius for unit cube (extent=(0.5,0.5,0.5), radius=sqrt(0.75)~0.866).
    CHECK_NEAR(plan.instances[0].bounds_sphere.x, 0.0f, 1e-4f);
    CHECK_NEAR(plan.instances[0].bounds_sphere.w, std::sqrt(0.75f), 1e-3f);
}

TEST(p15_gpu_driven, frustum_sphere_and_distance_culling_and_corners)
{
    Render::CameraState cam;
    cam.depth_zero_to_one = true;
    cam.fov_degrees = 60.0f;
    cam.aspect = 16.0f / 9.0f;
    cam.near_plane = 0.5f;
    cam.far_plane = 100.0f;
    cam.lookAt(Math::Vec3(0.0f, 0.0f, 0.0f), Math::Vec3(0.0f, 0.0f, -10.0f));
    cam.update();

    const Math::Frustum f = Math::Frustum::fromViewProjection(cam.view_projection);
    CHECK(Render::sphereIntersectsCullVolume(f, Math::Vec3(0.0f, 0.0f, -10.0f), 1.0f, cam.position, 0.0f));
    CHECK(!Render::sphereIntersectsCullVolume(f, Math::Vec3(0.0f, 0.0f, 10.0f), 1.0f, cam.position, 0.0f));  // behind
    CHECK(!Render::sphereIntersectsCullVolume(f, Math::Vec3(60.0f, 0.0f, -10.0f), 1.0f, cam.position, 0.0f)); // right outside
    CHECK(!Render::sphereIntersectsCullVolume(f, Math::Vec3(0.0f, 0.0f, -150.0f), 1.0f, cam.position, 0.0f)); // beyond far
    // Max distance cutoff
    CHECK(Render::sphereIntersectsCullVolume(f, Math::Vec3(0.0f, 0.0f, -20.0f), 1.0f, cam.position, 25.0f));
    CHECK(!Render::sphereIntersectsCullVolume(f, Math::Vec3(0.0f, 0.0f, -40.0f), 1.0f, cam.position, 25.0f));

    Math::Vec3 corners[8];
    Render::computeFrustumCorners(cam.inv_view_projection, true, corners);
    for (int i = 0; i < 4; ++i) CHECK_NEAR(corners[i].z, -0.5f, 1e-2f);
    for (int i = 4; i < 8; ++i) CHECK_NEAR(corners[i].z, -100.0f, 5e-2f);
}

TEST(p15_gpu_driven, capability_matrix_gpu_driven_routes)
{
    RHI::DeviceInfo compute_dev;
    compute_dev.backend = RHI::BackendType::Metal;
    compute_dev.supports_compute = true;
    compute_dev.supports_indirect_draw = true;
    compute_dev.probes.compute = {RHI::ProbeState::Exposed, "Metal compute"};
    compute_dev.probes.indirect_draw = {RHI::ProbeState::Exposed, "Metal indirect"};
    const RHI::Feature native_f = RHI::gpuDriven(compute_dev);
    CHECK_EQ((int)native_f.support, (int)RHI::Support::Full);
    CHECK_EQ(std::string(native_f.path), std::string("gpu_compute_indirect"));
    CHECK_EQ((int)native_f.implementation, (int)RHI::Implementation::Native);

    RHI::DeviceInfo gl41_dev;
    gl41_dev.backend = RHI::BackendType::OpenGL;
    gl41_dev.supports_compute = false;
    gl41_dev.supports_indirect_draw = true;
    gl41_dev.probes.compute = {RHI::ProbeState::ApiLimited, "Compute requires OpenGL 4.3"};
    gl41_dev.probes.indirect_draw = {RHI::ProbeState::Exposed, "OpenGL 4.0 glDrawElementsIndirect"};
    const RHI::Feature gl_f = RHI::gpuDriven(gl41_dev);
    CHECK_EQ((int)gl_f.support, (int)RHI::Support::Degraded);
    CHECK_EQ(std::string(gl_f.path), std::string("cpu_cull_indirect"));
    CHECK_EQ((int)gl_f.implementation, (int)RHI::Implementation::Fallback);
    CHECK_EQ((int)gl_f.cause, (int)RHI::Cause::ApiLimited);

    const auto matrix = RHI::capabilityMatrix(compute_dev, nullptr, nullptr);
    bool found = false;
    for (const auto &f : matrix)
        if (std::string(f.id) == "gpu_driven") found = true;
    CHECK(found);
}

//======================================================================
// 4-backend GPU tests
//======================================================================
TEST_GPU(p15_gpu_driven_gpu, rhi_draw_indirect_and_indexed_indirect_primitives)
{
    TestEngine te;
    if (!te.init(160, 120)) return;
    auto *dev = te.engine.render().device();
    CHECK(dev->info().supports_indirect_draw);
    CHECK(te.engine.render().gpuDriven().ready());

    // Spawn 2 shared boxes so GPU Driven issues a real RHICommandBuffer::drawIndexedIndirect.
    auto mat = te.engine.render().scene().createMaterial("indirect_test_mat");
    mat->base_color = Math::Color(0.2f, 0.75f, 0.95f, 1.0f);
    mat->emissive = Math::Color(0.15f, 0.45f, 0.65f, 1.0f);
    mat->emissive_strength = 1.0f;
    mat->roughness = 0.4f;

    auto mesh_asset = Reflect::createMeshAsset("box", 1.2f, 1);
    for (int i = 0; i < 4; ++i)
    {
        ECS::Entity e = te.engine.world().createEntity("IndBox_" + std::to_string(i));
        auto &tf = te.engine.world().addComponent<ECS::TransformComponent>(e);
        tf.setPosition(Math::Vec3((i - 1.5f) * 2.0f, 0.0f, 0.0f));
        Reflect::attachMesh(e, mesh_asset, mat);
    }
    te.engine.render().camera().lookAt(Math::Vec3(0.0f, 1.5f, 7.0f), Math::Vec3(0.0f, 0.0f, 0.0f));
    auto &s = te.engine.render().settings();
    s.gpu_driven_enabled = true;
    s.gpu_cull_enabled = true;
    s.show_skybox = false;
    s.shadows_enabled = false;

    Image img;
    CHECK(te.capture(img));
    CHECK(img.valid());
    CHECK(hasNonBlackPixels(img, 0.04f));
    const auto &st = te.engine.render().stats();
    CHECK_EQ(st.gpu_driven_batches, 1u);
    CHECK_EQ(st.gpu_driven_submitted_instances, 4u);
    CHECK_EQ(st.gpu_driven_visible_instances, 4u);
    CHECK_EQ(st.gpu_driven_indirect_draws, 1u);
}

TEST_GPU(p15_gpu_driven_gpu, compute_cull_matches_traditional_and_reduces_draw_calls)
{
    TestEngine te;
    if (!te.init(320, 240)) return;
    auto &rs = te.engine.render();
    auto &world = te.engine.world();

    // Directional light
    ECS::Entity sun = world.createEntity("Sun");
    auto &stf = world.addComponent<ECS::TransformComponent>(sun);
    stf.setEulerDegrees(-45.0f, 30.0f, 0.0f);
    auto &sl = world.addComponent<ECS::LightComponent>(sun);
    sl.type = ECS::LightType::Directional;
    sl.color = Math::Color(1.0f, 0.96f, 0.9f, 1.0f);
    sl.intensity = 2.8f;

    auto mat1 = rs.scene().createMaterial("MatA");
    mat1->base_color = Math::Color(0.85f, 0.35f, 0.25f, 1.0f);
    mat1->roughness = 0.45f;
    auto mat2 = rs.scene().createMaterial("MatB");
    mat2->base_color = Math::Color(0.25f, 0.55f, 0.9f, 1.0f);
    mat2->metallic = 0.6f;
    mat2->roughness = 0.32f;

    auto box = Reflect::createMeshAsset("box", 0.9f, 1);
    auto cyl = Reflect::createMeshAsset("cylinder", 0.8f, 12);

    // 64 visible objects in front of camera (z in [-28, -4]), 64 behind camera (z in [+14, +38]).
    for (int i = 0; i < 64; ++i)
    {
        const int gx = i % 8;
        const int gz = i / 8;
        ECS::Entity e = world.createEntity("Vis_" + std::to_string(i));
        auto &tf = world.addComponent<ECS::TransformComponent>(e);
        tf.setPosition(Math::Vec3((gx - 3.5f) * 2.1f, 0.5f + (i % 3) * 0.4f, -4.5f - gz * 2.4f));
        Reflect::attachMesh(e, (i % 2 == 0) ? box : cyl, ((i / 2) % 2 == 0) ? mat1 : mat2);
    }
    for (int i = 0; i < 64; ++i)
    {
        const int gx = i % 8;
        const int gz = i / 8;
        ECS::Entity e = world.createEntity("Behind_" + std::to_string(i));
        auto &tf = world.addComponent<ECS::TransformComponent>(e);
        tf.setPosition(Math::Vec3((gx - 3.5f) * 2.1f, 0.5f, 14.0f + gz * 2.5f));
        Reflect::attachMesh(e, (i % 2 == 0) ? box : cyl, ((i / 2) % 2 == 0) ? mat1 : mat2);
    }

    rs.camera().lookAt(Math::Vec3(0.0f, 5.5f, 4.0f), Math::Vec3(0.0f, 0.5f, -14.0f));
    auto &s = rs.settings();
    s.show_skybox = true;
    s.shadows_enabled = true;
    s.shadow_cascades = 2;
    s.frustum_culling = true;
    s.gpu_cull_enabled = true;
    s.gpu_driven_min_batch = 2;

    // 1. GPU Driven ON
    s.gpu_driven_enabled = true;
    Image img_gpu;
    CHECK(te.capture(img_gpu));
    const Render::RenderStats st_gpu = rs.stats();

    // Verify GPU-written indirect command instance counts via buffer readback on host-visible compute backends.
    if (rs.gpuDriven().usesComputePath())
    {
        CHECK_EQ(std::string(st_gpu.gpu_driven_path), std::string("gpu_compute_indirect"));
        if (RHI::RHIBuffer *ind_buf = rs.gpuDriven().currentIndirectBuffer())
        {
            if (void *mapped = ind_buf->map(0, 4 * sizeof(RHI::DrawIndexedIndirectCommand)))
            {
                RHI::DrawIndexedIndirectCommand cmds[4]{};
                std::memcpy(cmds, mapped, sizeof(cmds));
                ind_buf->unmap();
                uint32_t gpu_total = 0;
                for (int b = 0; b < 4; ++b) gpu_total += cmds[b].instance_count;
                CHECK_EQ(gpu_total, st_gpu.gpu_driven_visible_instances);
            }
        }
    }
    else
    {
        CHECK_EQ(std::string(st_gpu.gpu_driven_path), std::string("cpu_cull_indirect"));
    }

    CHECK_EQ(st_gpu.gpu_driven_batches, 4u);
    CHECK_EQ(st_gpu.gpu_driven_submitted_instances, 128u);
    CHECK(st_gpu.gpu_driven_visible_instances > 30u);
    CHECK(st_gpu.gpu_driven_culled_instances >= 64u);
    CHECK_EQ(st_gpu.gpu_driven_visible_instances + st_gpu.gpu_driven_culled_instances, 128u);
    CHECK_EQ(st_gpu.gpu_driven_indirect_draws, 4u);

    // 2. Traditional per-draw path
    s.gpu_driven_enabled = false;
    Image img_trad;
    CHECK(te.capture(img_trad));
    const Render::RenderStats st_trad = rs.stats();
    CHECK_EQ(std::string(st_trad.gpu_driven_path), std::string("off"));

    // Huge draw-call reduction & pixel parity
    CHECK(st_gpu.draw_calls * 5u < st_trad.draw_calls);
    const float diff = meanAbsDiff(img_gpu, img_trad);
    CHECK(diff < 0.015f);
}

TEST_GPU(p15_gpu_driven_gpu, frozen_frustum_and_max_distance_culling)
{
    TestEngine te;
    if (!te.init(320, 240)) return;
    auto &rs = te.engine.render();
    auto &world = te.engine.world();

    auto mat = rs.scene().createMaterial("TowerMat");
    mat->base_color = Math::Color(0.85f, 0.72f, 0.45f, 1.0f);
    mat->emissive = Math::Color(0.18f, 0.14f, 0.08f, 1.0f);
    mat->emissive_strength = 0.6f;
    auto box = Reflect::createMeshAsset("box", 1.2f, 1);

    // 2 rings of towers: near ring (radius 10m) and far ring (radius 32m) around origin.
    for (int i = 0; i < 24; ++i)
    {
        const float a = (float)i * (6.2831853f / 24.0f);
        ECS::Entity e1 = world.createEntity("Near_" + std::to_string(i));
        auto &t1 = world.addComponent<ECS::TransformComponent>(e1);
        t1.setPosition(Math::Vec3(std::cos(a) * 10.0f, 1.5f, std::sin(a) * 10.0f));
        t1.scale = Math::Vec3(1.0f, 3.0f, 1.0f);
        Reflect::attachMesh(e1, box, mat);

        ECS::Entity e2 = world.createEntity("Far_" + std::to_string(i));
        auto &t2 = world.addComponent<ECS::TransformComponent>(e2);
        t2.setPosition(Math::Vec3(std::cos(a) * 32.0f, 2.5f, std::sin(a) * 32.0f));
        t2.scale = Math::Vec3(1.2f, 5.0f, 1.2f);
        Reflect::attachMesh(e2, box, mat);
    }

    auto &s = rs.settings();
    s.gpu_driven_enabled = true;
    s.gpu_cull_enabled = true;
    s.gpu_cull_max_distance = 0.0f;
    s.gpu_cull_freeze_camera = false;
    s.shadows_enabled = false;

    // Frame 1: look toward -Z, freeze frustum
    rs.camera().lookAt(Math::Vec3(0.0f, 4.0f, 0.0f), Math::Vec3(0.0f, 2.0f, -15.0f));
    s.gpu_cull_freeze_camera = true;
    Image img_a;
    CHECK(te.capture(img_a));
    const uint32_t vis_frozen_a = rs.stats().gpu_driven_visible_instances;
    CHECK(vis_frozen_a > 0u);
    CHECK(vis_frozen_a < 48u);

    // Frame 2: rotate camera 90 degrees (+X) while frozen frustum remains locked to -Z
    rs.camera().lookAt(Math::Vec3(-16.0f, 10.0f, 0.0f), Math::Vec3(0.0f, 2.0f, -10.0f));
    Image img_frozen_side;
    CHECK(te.capture(img_frozen_side));
    CHECK_EQ(rs.stats().gpu_driven_visible_instances, vis_frozen_a);
    CHECK(hasNonBlackPixels(img_frozen_side, 0.02f));

    // Unfreeze from the same side view: should reveal different visible instances
    s.gpu_cull_freeze_camera = false;
    rs.resetFrozenCullFrustum();
    Image img_unfrozen_side;
    CHECK(te.capture(img_unfrozen_side));
    CHECK(meanAbsDiff(img_frozen_side, img_unfrozen_side) > 0.01f);

    // Max distance culling: 18m excludes the 32m far ring
    rs.camera().lookAt(Math::Vec3(0.0f, 4.0f, 0.0f), Math::Vec3(0.0f, 2.0f, -15.0f));
    s.gpu_cull_max_distance = 0.0f;
    Image tmp_img;
    CHECK(te.capture(tmp_img));
    const uint32_t vis_full = rs.stats().gpu_driven_visible_instances;
    s.gpu_cull_max_distance = 18.0f;
    CHECK(te.capture(tmp_img));
    const uint32_t vis_near_only = rs.stats().gpu_driven_visible_instances;
    CHECK(vis_near_only < vis_full);
}

TEST_GPU(p15_gpu_driven_gpu, showcase_scene_load_roundtrip_and_captures)
{
    TestEngine te;
    if (!te.init(640, 360, false, true)) return;
    auto &rs = te.engine.render();
    const std::string scene_path = std::string(GENESIS_ASSET_DIR) + "/scenes/p15_gpu_driven_showcase.scene.json";
    Scene::LoadResult res = Scene::loadFromFile(te.engine, scene_path, GENESIS_ASSET_DIR);
    CHECK_MSG(res.ok, res.error.c_str());
    if (!res.ok) return;

    auto &s = rs.settings();
    CHECK(s.gpu_driven_enabled);
    CHECK(s.gpu_cull_enabled);
    CHECK_EQ(s.gpu_driven_min_batch, 2u);

    // Run 1 frame with GPU Driven ON
    te.engine.world().update(0.016f);
    Image img_on;
    CHECK(te.capture(img_on));
    CHECK(img_on.valid());
    CHECK(hasNonBlackPixels(img_on, 0.05f));
    const Render::RenderStats st_on = rs.stats();
    CHECK(st_on.gpu_driven_submitted_instances >= 1200u);
    CHECK(st_on.gpu_driven_batches <= 12u);
    CHECK(st_on.gpu_driven_visible_instances > 200u);
    CHECK(st_on.gpu_driven_culled_instances > 200u);
    CHECK(st_on.gpu_driven_indirect_draws <= 24u);

    // Exercise Lua Orbit Cam toggle path directly to catch any nil API calls in showcase script.
    ECS::Entity orbit_chk = te.engine.world().findEntity("ChkOrbit");
    CHECK(orbit_chk.valid());
    if (orbit_chk.valid())
    {
        if (auto *w = te.engine.world().getComponent<ECS::UIWidgetComponent>(orbit_chk))
        {
            w->checked = true;
            w->changed = true;
        }
        te.engine.world().update(0.1f);
        te.engine.world().update(0.1f);
        ECS::Entity cam_e = te.engine.world().findEntity("MainCamera");
        CHECK(cam_e.valid());
        if (cam_e.valid())
        {
            auto *ctf = te.engine.world().getComponent<ECS::TransformComponent>(cam_e);
            CHECK(ctf != nullptr && std::abs(ctf->position.x) > 0.5f);
            // Restore camera & disable orbit before capture/roundtrip checks
            ctf->position = Math::Vec3(0.0f, 14.5f, 40.0f);
            ctf->setEulerDegrees(-18.5f, 0.0f, 0.0f);
        }
        if (auto *w = te.engine.world().getComponent<ECS::UIWidgetComponent>(orbit_chk))
        {
            w->checked = false;
            w->changed = true;
        }
        te.engine.world().update(0.016f);
    }

    // Run 1 frame with GPU Driven OFF to confirm dramatic draw call reduction
    s.gpu_driven_enabled = false;
    Image img_off;
    CHECK(te.capture(img_off));
    const Render::RenderStats st_off = rs.stats();
    CHECK(st_off.draw_calls > st_on.draw_calls * 8u);
    s.gpu_driven_enabled = true;

    // Optional visual verification captures
    if (const char *cap_dir = std::getenv("GENESIS_P15_CAPTURE_DIR"))
    {
        std::filesystem::create_directories(cap_dir);
        const std::string tag = RHI::backendTypeName(g_backend);
        ResourceIO::writeImagePNG(std::string(cap_dir) + "/p15_showcase_" + tag + "_gpu_driven.png",
                                  img_on.width, img_on.height, img_on.rgba.data());

        // Freeze frustum from main camera, then swing camera to side-elevated vantage point
        s.gpu_cull_freeze_camera = true;
        Image tmp;
        CHECK(te.capture(tmp));
        ECS::Entity main_cam = te.engine.world().findEntity("MainCamera");
        Math::Vec3 orig_pos(0.0f, 14.5f, 40.0f);
        Math::Quat orig_rot = Math::Quat::identity();
        if (main_cam.valid())
        {
            if (auto *ctf = te.engine.world().getComponent<ECS::TransformComponent>(main_cam))
            {
                orig_pos = ctf->position;
                orig_rot = ctf->rotation;
                ctf->position = Math::Vec3(46.0f, 38.0f, 32.0f);
                ctf->rotation = Math::Quat::lookRotation(
                    Math::normalize(Math::Vec3(0.0f, 3.0f, -2.0f) - ctf->position), Math::Vec3(0.0f, 1.0f, 0.0f));
                ctf->local_dirty = true;
            }
        }
        te.engine.world().update(0.016f);
        Image img_frozen;
        CHECK(te.capture(img_frozen));
        ResourceIO::writeImagePNG(std::string(cap_dir) + "/p15_showcase_" + tag + "_frozen_frustum.png",
                                  img_frozen.width, img_frozen.height, img_frozen.rgba.data());

        s.gpu_cull_freeze_camera = false;
        rs.resetFrozenCullFrustum();
        if (main_cam.valid())
        {
            if (auto *ctf = te.engine.world().getComponent<ECS::TransformComponent>(main_cam))
            {
                ctf->position = orig_pos;
                ctf->rotation = orig_rot;
                ctf->local_dirty = true;
            }
        }
        te.engine.world().update(0.016f);
        s.gpu_cull_max_distance = 38.0f;
        Image img_dist;
        CHECK(te.capture(img_dist));
        ResourceIO::writeImagePNG(std::string(cap_dir) + "/p15_showcase_" + tag + "_maxdist.png",
                                  img_dist.width, img_dist.height, img_dist.rgba.data());
        s.gpu_cull_max_distance = 0.0f;
    }

    // Scene JSON save + reload roundtrip
    const std::string tmp_scene = "/tmp/genesis_p15_roundtrip.scene.json";
    s.gpu_driven_enabled = true;
    s.gpu_cull_enabled = true;
    s.gpu_cull_max_distance = 45.0f;
    s.gpu_driven_min_batch = 4;
    std::string save_err;
    CHECK_MSG(Scene::saveToFile(te.engine, tmp_scene, GENESIS_ASSET_DIR, "P15 Roundtrip", &save_err), save_err.c_str());
    s.gpu_driven_enabled = false;
    s.gpu_cull_enabled = false;
    s.gpu_cull_max_distance = 0.0f;
    s.gpu_driven_min_batch = 1;
    te.engine.world().clear();
    Scene::LoadResult res2 = Scene::loadFromFile(te.engine, tmp_scene, GENESIS_ASSET_DIR);
    CHECK_MSG(res2.ok, res2.error.c_str());
    CHECK(rs.settings().gpu_driven_enabled);
    CHECK(rs.settings().gpu_cull_enabled);
    CHECK_NEAR(rs.settings().gpu_cull_max_distance, 45.0f, 1e-3f);
    CHECK_EQ(rs.settings().gpu_driven_min_batch, 4u);
    std::error_code ec;
    std::filesystem::remove(tmp_scene, ec);
}

#if defined(GENESIS_RHI_WEBGPU) && GENESIS_RHI_WEBGPU
TEST(p15_gpu_driven, web_pbr_fragments_share_only_scene_and_material_bindings)
{
    // Native WebGPU normally consumes SPIR-V. Browser WGSL must also pair
    // with vertex paths that replace PerDraw with their own group 2.
    for (const char *name : {"scene/pbr_mesh.frag", "scene/pbr_meshlet.frag"})
    {
        const auto *bin = Shaders::findShader(name);
        CHECK_MSG(bin && bin->wgsl && bin->wgsl_size, name);
        if (!bin || !bin->wgsl) continue;
        CHECK_MSG(std::strlen(bin->wgsl) == bin->wgsl_size, name);
        bool scene = false, material = false;
        for (const auto &resource : RHI::parseWgslBindings(bin->wgsl))
        {
            CHECK_MSG(resource.group < 2, name);
            scene |= resource.group == 0;
            material |= resource.group == 1;
        }
        CHECK_MSG(scene && material, name);
    }
}

TEST_GPU(p15_gpu_driven_gpu, wgsl_naga_validation)
{
    if (g_backend != RHI::BackendType::WebGPU) SKIP("WebGPU-only Naga WGSL validation");
    TestEngine te;
    if (!te.init(64, 64)) return;
    auto *wgpu_dev = static_cast<RHI::WebGPUDevice *>(te.engine.render().device());
    CHECK(wgpu_dev != nullptr && wgpu_dev->wgDevice() != nullptr);
    if (!wgpu_dev || !wgpu_dev->wgDevice()) return;

    const char *names[] = {
        "scene/gpu_cull.comp",
        "scene/pbr_mesh_instanced.vert",
        "scene/pbr_mesh.frag",
        "scene/pbr_meshlet.frag",
        "scene/shadow_depth_instanced.vert",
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
