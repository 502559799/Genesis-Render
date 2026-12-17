#include "test_gpu_utils.hpp"
#include "animation/animation_system.hpp"
#include "animation/skeleton.hpp"
#include "game/ui_layout.hpp"
#include "scene/scene_loader.hpp"
#include "scene/skeleton_json.hpp"
#include "renderer/shaders/generated/genesis_shaders_generated.h"
#if GENESIS_RHI_WEBGPU
#include "rhi/webgpu/webgpu_device.hpp"
#endif
#include <filesystem>
#include <cstring>

using namespace Genesis;
using namespace gpu_test;

TEST(p21_motion, two_bone_reach_limits_pole_and_pose_restore)
{
    ECS::World world;
    auto e = world.createEntity("arm");
    ECS::MeshComponent m;
    m.model = ResourceIO::loadGltfModel(assetPath("models/genesis_humanoid.glb"));
    world.addComponent<ECS::MeshComponent>(e, m);
    CHECK(Animation::SkeletonSystem::initializeSkeleton(world, e));
    auto *s = world.getComponent<ECS::SkeletonComponent>(e);
    if (!s) return;
    auto clone = *s;
    CHECK(!s->skinned_meshes.empty() &&
          clone.skinned_meshes.front().stream_id.value != s->skinned_meshes.front().stream_id.value);
    Animation::SkeletonSystem sys;
    auto p = [&](int i) { return s->global_poses[i].translation(); };
    const auto a = p(7), b = p(8), c = p(9);
    s->ik = {true, 9, a + Math::Vec3(.5f, 0, 0), a + Math::Vec3(0, 1, 0), 1};
    sys.update(world, 0);
    CHECK(s->ik_solved && p(8).y > a.y);
    CHECK_NEAR(Math::length(p(9) - s->ik.target), 0.f, 1e-5f);
    const auto rev = s->pose_revision;
    sys.update(world, 0);
    CHECK_EQ(s->pose_revision, rev);
    s->ik.pole = a - Math::Vec3(0, 1, 0);
    sys.update(world, 0);
    CHECK(p(8).y < a.y);
    s->ik.weight = .5f;
    sys.update(world, 0);
    CHECK_NEAR(Math::length(p(8) - a), Math::length(b - a), 1e-5f);
    CHECK_NEAR(Math::length(p(9) - p(8)), Math::length(c - b), 1e-5f);
    s->ik.weight = 1;
    s->ik.target = a - Math::Vec3(10, 0, 0);
    sys.update(world, 0);
    CHECK_NEAR(Math::length(p(9)-a), .74f, 1e-4f);
    s->ik.target = a;
    sys.update(world, 0);
    CHECK_NEAR(Math::length(p(9)-a), .06f, 1e-4f);
    s->ik.tip = 9000;
    sys.update(world, 0);
    CHECK(!s->ik_solved && Math::length(p(9) - c) < 1e-6f);
    s->ik.tip = 9;
    s->ik.enabled = false;
    sys.update(world, 0);
    CHECK_NEAR(Math::length(p(9)-c), 0.f, 1e-6f);
}

TEST(p21_motion, held_pose_advances_clock_and_delivers_events)
{
    auto model = ResourceIO::loadGltfModel(assetPath("models/genesis_humanoid.glb"));
    CHECK(model && !model->animations.empty());
    if (!model || model->animations.empty()) return;
    auto clip = model->animations.front();
    clip->events.push_back({.15f, "hit"});
    Animation::AnimationLibrary library;
    CHECK(library.add(clip));
    Animation::AnimationPlayer player(&library);
    CHECK(player.play(clip->name) && player.canHoldPose());
    auto held = player.advance(.2f, false);
    CHECK(held.nodes.empty() && held.events.size() == 1);
    CHECK_NEAR(player.currentTime(), .2f, 1e-5f);
    CHECK(!player.advance(.1f).nodes.empty());
    player.setRootMotion({0,true,true,true});
    CHECK(!player.canHoldPose());
}

namespace
{
    void saveCapture(const Image &image, const std::string &mode)
    {
        if (const char *dir = std::getenv("GENESIS_P21_CAPTURE_DIR"))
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

static void compareStream(Engine &engine, ECS::SkeletonComponent &sk)
{
    using namespace RHI;
    auto *dev = engine.device();
    auto &out = sk.skinned_meshes.front();
    auto *gpu = engine.render().skinning().output(out);
    CHECK(gpu && out.cpu_revision != sk.pose_revision);
    if (!gpu) return;
    std::vector<Vertex> expected;
    Math::AABB bounds;
    CHECK(Animation::skinMesh(sk.model->meshes[out.mesh_index], out.palette, expected, &bounds));
    for (int i = 0; i < 3; ++i)
    {
        CHECK(out.bounds.minPoint[i] <= bounds.minPoint[i] + .0001f);
        CHECK(out.bounds.maxPoint[i] >= bounds.maxPoint[i] - .0001f);
    }
    BufferDesc dst;
    dst.memory_usage = MemoryUsage::GpuToCpu;
    dst.usage = uint32_t(BufferUsageFlagBits::TransferDst);
    dst.size = expected.size() * sizeof(Vertex);
    auto *staging = dev->createBuffer(dst);
    CHECK(staging);
    if (!staging) return;
    auto *cmd = dev->createCommandBuffer(CommandBufferUsage::OneTimeSubmit);
    cmd->begin(CommandBufferUsage::OneTimeSubmit);
    cmd->bufferBarrier(gpu, BufferAccess::ShaderWrite, BufferAccess::TransferRead);
    cmd->copyBufferToBuffer(gpu, 0, staging, 0, dst.size);
    cmd->bufferBarrier(staging, BufferAccess::TransferWrite, BufferAccess::HostRead);
    cmd->end();
    dev->submitAndWait(cmd);
    dev->destroyCommandBuffer(cmd);
    auto *data = staging->map(0, dst.size);
    CHECK(data);
    if (data)
    {
        std::vector<float> actual(dst.size/4), reference(actual.size());
        std::memcpy(actual.data(), data, dst.size);
        std::memcpy(reference.data(), expected.data(), dst.size);
        staging->unmap();
        float max_error = 0;
        for (size_t i = 0; i < actual.size(); ++i)
        {
            if (!std::isfinite(actual[i])) { max_error = INFINITY; break; }
            max_error = std::max(max_error, std::abs(actual[i] - reference[i]));
        }
        std::printf("  %zu vertices: max CPU/GPU error %.8f\n", expected.size(), max_error);
        CHECK(max_error < .0002f);
    }
    dev->destroyBuffer(staging);
}

TEST_GPU(p21_motion, blended_weights_invalid_indices_and_nonuniform_scale)
{
    TestEngine te;
    if (!te.init(192, 128)) { CHECK(false); return; }
    te.addCamera(Math::Vec3(0, 2.2f, 5.5f), Math::Vec3(0, 1, 0), 48.f);
    auto model = ResourceIO::loadGltfModel(assetPath("models/genesis_humanoid.glb"));
    if (!model || model->skins.empty() || model->meshes.empty() ||
        model->skins[0].joints.size() < 4) { CHECK(false); return; }
    auto &vertices = model->meshes[0].vertices;
    for (size_t i = 0; i < vertices.size(); ++i)
    {
        auto &v = vertices[i];
        for (int k = 0; k < 4; ++k)
        {
            v.joints[k] = float(k);
            v.weights[k] = (k + 1) * .05f; // weights deliberately sum to 0.5
        }
        if (i % 3 == 0) v.joints[2] = 9000.f;
        if (i % 3 == 1) for (auto &w : v.weights) w = 0.f;
    }
    auto &world = te.engine.world();
    const auto entity = te.engine.spawnModel(model, "Blend", Math::Vec3(0.f), 1.f);
    auto *sk = world.getComponent<ECS::SkeletonComponent>(entity);
    auto *player = world.getComponent<ECS::AnimationPlayerComponent>(entity);
    if (!sk || !player || sk->skinned_meshes.empty()) { CHECK(false); return; }
    player->enabled = false;
    sk->gpu_skinning = true;
    sk->local_poses[model->skins[0].joints[2]].scale = Math::Vec3(.8f, 1.3f, .65f);
    sk->local_poses[model->skins[0].joints[1]].position.x += .5f;
    CHECK(te.engine.tick());
    if (te.engine.device()->info().supports_compute) compareStream(te.engine, *sk);
    CHECK(te.engine.tick());
    CHECK_EQ(te.engine.render().stats().skin_dispatches, 0u);
    auto &out = sk->skinned_meshes.front();
    Animation::ensureCpuSkin(*sk, out);
    CHECK_EQ(out.cpu_revision, sk->pose_revision);
    CHECK_EQ(out.vertices.size(), vertices.size());
    CHECK(std::memcmp(&out.vertices[1], &vertices[1], sizeof(Vertex)) == 0);
}

TEST_GPU(p21_motion, motion_lab_switches_lod_skinning_ik_and_shadows)
{
    TestEngine te;
    if (!te.init(960, 540, false, true)) { CHECK(false); return; }
    auto &engine = te.engine;
    auto &world = engine.world();
    auto &rs = engine.render();
    auto result = Scene::loadFromFile(engine, assetPath("scenes/p21_motion.scene.json"), GENESIS_ASSET_DIR);
    CHECK_MSG(result.ok, result.error.c_str());
    if (!result.ok) return;
    const bool gpu = engine.device()->info().supports_compute;
    auto rig = [&](const char *name) { return world.getComponent<ECS::SkeletonComponent>(world.findEntity(name)); };
    auto *runner = rig("Runner"), *arm = rig("Reach"), *walk = rig("Walk");
    CHECK(runner && arm && walk);
    if (!runner || !arm || !walk) return;
    for (int i = 0; i < 8; ++i) CHECK(engine.tick());
    const auto count = runner->sampled_frames, held = runner->held_frames;
    const auto rev = runner->pose_revision;
    uint32_t dispatches = 0;
    for (int i = 0; i < 16; ++i)
    {
        CHECK(engine.tick());
        dispatches += rs.stats().skin_dispatches;
    }
    std::printf("  16 frames: %u skin dispatches\n", dispatches);
    CHECK_EQ(dispatches, gpu ? 36u : 0u);
    CHECK_EQ(runner->sampled_frames - count, 4u);
    CHECK_EQ(runner->held_frames - held, 12u);
    CHECK_EQ(runner->pose_revision - rev, 4u);
    CHECK_EQ(rs.stats().shadow_cascades, 4u);
    CHECK_EQ(rs.stats().skin_gpu, gpu ? 3u : 0u);
    CHECK_EQ(rs.stats().skin_cpu, gpu ? 0u : 3u);
    CHECK(arm->ik_solved && runner->lod_stride == 4);
    CHECK_NEAR(Math::length(arm->global_poses[9].translation() - arm->ik.target), 0.f, .0001f);
    if (gpu)
    {
        CHECK(runner->skinned_meshes.front().vertices.empty());
        compareStream(engine, *runner);
        compareStream(engine, *arm);
    }
    Image active, cpu, ref;
    CHECK(te.capture(active));
    saveCapture(active, "active");
    CHECK(active.averageLuminance() > .05 && active.countAbove(.5f) > 300);
    click(engine, "motion_lod");
    dispatches = 0;
    for (int i = 0; i < 16; ++i)
    {
        CHECK(engine.tick());
        dispatches += rs.stats().skin_dispatches;
    }
    std::printf("  16 frames without LOD: %u skin dispatches\n", dispatches);
    CHECK_EQ(dispatches, gpu ? 48u : 0u);
    click(engine, "motion_lod");
    click(engine, "motion_target");
    const auto target = arm->ik.target;
    CHECK(engine.tick());
    CHECK_NEAR(Math::length(arm->ik.target-target), 0.f, .00001f);
    click(engine, "motion_ik");
    CHECK(!arm->ik.enabled && !arm->ik_solved);
    click(engine, "motion_ik");
    CHECK(arm->ik_solved);
    click(engine, "motion_distance");
    CHECK(engine.tick());
    CHECK_EQ(runner->lod_stride, 1u);
    click(engine, "motion_distance");
    CHECK(engine.tick());
    CHECK_EQ(runner->lod_stride, 4u);
    const auto farDistance = runner->lod_far;
    const auto *tr = world.getComponent<ECS::TransformComponent>(world.findEntity("Runner"));
    const float distance = Math::length(rs.camera().position - tr->world_matrix.translation());
    runner->lod_far = distance * 1.02f;
    CHECK(engine.tick());
    CHECK_EQ(runner->lod_stride, 4u); // inside return hysteresis
    runner->lod_far = distance * 1.1f;
    CHECK(engine.tick());
    CHECK_EQ(runner->lod_stride, 2u);
    const auto sampled = runner->sampled_frames;
    for (int i = 0; i < 8; ++i) CHECK(engine.tick());
    CHECK_EQ(runner->sampled_frames - sampled, 4u);
    runner->lod_far = farDistance;
    click(engine, "motion_lod");
    CHECK_EQ(runner->lod_stride, 1u);
    click(engine, "motion_skin");
    CHECK_EQ(rs.stats().skin_cpu, 3u);
    CHECK(!arm->gpu_skinning && !walk->gpu_skinning && !runner->gpu_skinning);
    click(engine, "motion_skin");
    CHECK(arm->gpu_skinning && walk->gpu_skinning && runner->gpu_skinning);
    CHECK(engine.collectScriptErrors().empty());
    engine.setSimulationSuspended(true);
    CHECK(te.capture(ref));
    CHECK_EQ(rs.stats().skin_dispatches, 0u);
    for (auto *s : {runner, arm, walk}) s->gpu_skinning = false;
    CHECK(te.capture(cpu));
    CHECK_EQ(rs.stats().skin_cpu, 3u);
    saveCapture(cpu, "cpu");
    std::printf("  Frozen skin delta %.7f\n", ref.meanAbsDifference(cpu));
    CHECK(ref.meanAbsDifference(cpu) < .001f);
    engine.setSimulationSuspended(false);
    for (int i = 0; i < 12; ++i)
    {
        arm->gpu_skinning = i % 3 != 0;
        rs.settings().framegraph = i % 2;
        CHECK(engine.tick());
        CHECK(rs.stats().skin_gpu == uint32_t(gpu && arm->gpu_skinning));
    }
    const auto settings = Scene::skeletonSettings(*arm);
    const auto text = Scene::saveToText(engine, GENESIS_ASSET_DIR);
    world.clear();
    CHECK(!rig("Reach"));
    CHECK(Scene::loadFromText(engine, text, GENESIS_ASSET_DIR).ok);
    CHECK(rig("Reach") && Scene::skeletonSettings(*rig("Reach")) == settings);
    CHECK(engine.tick());
    CHECK_EQ(rs.stats().skin_gpu + rs.stats().skin_cpu, 3u);
    world.clear();
    CHECK(Scene::loadFromText(engine, R"({"version":2,"entities":[]})", GENESIS_ASSET_DIR).ok);
    CHECK(engine.tick());
    CHECK_EQ(rs.stats().skin_gpu + rs.stats().skin_cpu, 0u);
    CHECK(!engine.device()->deviceLost());
}
#if defined(GENESIS_RHI_WEBGPU) && GENESIS_RHI_WEBGPU
TEST_GPU(p21_wgsl, wgsl_naga_validation)
{
    if (g_backend != RHI::BackendType::WebGPU) SKIP("WebGPU-only Naga WGSL validation");
    TestEngine te;
    if (!te.init(64, 64)) { CHECK(false); return; }
    auto *wgpu_dev = static_cast<RHI::WebGPUDevice *>(te.engine.render().device());
    CHECK(wgpu_dev != nullptr && wgpu_dev->wgDevice() != nullptr);
    if (!wgpu_dev || !wgpu_dev->wgDevice()) return;

    const char *names[] = {
        "anim/skinning.comp",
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
        if (!mod) continue;
        // Desktop normally consumes SPIR-V. Exercise the Web WGSL variant
        // against the same explicit compute layout, not just the parser.
        if (valid)
        {
            auto device = wgpu_dev->wgDevice();
            wgpu_dev->pushValidationScope();
            WGPUBindGroupLayoutEntry entries[3]{};
            for (uint32_t i = 0; i < 3; ++i)
            {
                entries[i].binding = i;
                entries[i].visibility = WGPUShaderStage_Compute;
                entries[i].buffer.type = WGPUBufferBindingType_Storage;
            }
            WGPUBindGroupLayoutDescriptor bg{};
            bg.entryCount = 3;
            bg.entries = entries;
            auto bindings = wgpuDeviceCreateBindGroupLayout(device, &bg);
            WGPUPipelineLayoutDescriptor pl{};
            pl.bindGroupLayoutCount = 1;
            pl.bindGroupLayouts = &bindings;
            auto layout = wgpuDeviceCreatePipelineLayout(device, &pl);
            WGPUComputePipelineDescriptor cp{};
            cp.layout = layout;
            cp.compute.module = mod;
            cp.compute.entryPoint = {"main", 4};
            auto pipeline = wgpuDeviceCreateComputePipeline(device, &cp);
            const bool ok = wgpu_dev->popValidationScope(name);
            CHECK(ok && pipeline);
            if (pipeline) wgpuComputePipelineRelease(pipeline);
            if (layout) wgpuPipelineLayoutRelease(layout);
            if (bindings) wgpuBindGroupLayoutRelease(bindings);
        }
        wgpuShaderModuleRelease(mod);
    }
}
#endif
