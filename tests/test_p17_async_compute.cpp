#include "test_gpu_utils.hpp"
#include "game/ui_layout.hpp"
#include "renderer/render_internal.hpp"
#include "rhi/hybrid_scheduler.hpp"
#include "scene/scene_loader.hpp"
#if GENESIS_RHI_VULKAN
#include "rhi/vulkan/vk_compute_queue.hpp"
#endif
#include <chrono>
#include <filesystem>

using namespace Genesis;
using namespace gpu_test;

TEST(p17_async_compute, distinguish_queue_support_from_shader_support)
{
    RHI::DeviceInfo d;
    d.backend = RHI::BackendType::WebGPU;
    d.supports_compute = true;
    d.probes.async_compute = {RHI::ProbeState::ApiLimited, "one queue"};
    auto route = RHI::computeQueues(d);
    CHECK(route.support == RHI::Support::Degraded && route.cause == RHI::Cause::ApiLimited);
    CHECK_EQ(std::string(route.path), std::string("serial_replay"));
    d.backend = RHI::BackendType::Vulkan;
    d.probes.async_compute = {RHI::ProbeState::Exposed, "second queue"};
    CHECK(RHI::computeQueues(d).cause == RHI::Cause::RuntimeFailure);
    d.supports_async_compute = true;
    CHECK_EQ(std::string(RHI::computeQueues(d).path), std::string("vk_second_queue"));
    d.dedicated_compute_family = true;
    CHECK_EQ(std::string(RHI::computeQueues(d).path), std::string("vk_compute_family"));
    CHECK(!Render::RenderSettings{}.async_compute);
}

#if GENESIS_RHI_VULKAN
TEST(p17_async_compute, vulkan_selects_distinct_queue_and_reserves_present)
{
    std::vector<VkQueueFamilyProperties> f(3);
    f[0].queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    f[0].queueCount = 1;
    CHECK(!RHI::selectComputeQueue(f, 0, 0).available());
    f[1].queueFlags = VK_QUEUE_COMPUTE_BIT;
    f[1].queueCount = 1;
    CHECK(!RHI::selectComputeQueue(f, 0, 1).available());
    f[0].queueCount = 2;
    auto q = RHI::selectComputeQueue(f, 0, 1);
    CHECK(q.family == 0 && q.index == 1 && !q.dedicated);
    q = RHI::selectComputeQueue(f, 0, 0);
    CHECK(q.family == 1 && q.index == 0 && q.dedicated);
    f[1].queueCount = 2;
    q = RHI::selectComputeQueue(f, 0, 1);
    CHECK(q.family == 1 && q.index == 1 && q.dedicated);
    f[0].queueFlags = VK_QUEUE_GRAPHICS_BIT;
    CHECK(!RHI::selectComputeQueue(f, 0, 1).available());
}
#endif

namespace
{
    void saveCapture(const Image &image, const std::string &mode)
    {
        if (const char *dir = std::getenv("GENESIS_P17_CAPTURE_DIR"))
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

TEST_GPU(p17_async_compute, citadel_hud_queue_switching_and_inflight_reuse)
{
    TestEngine te;
    if (!te.init(960, 540, false, true)) return;
    auto &engine = te.engine;
    auto &rs = engine.render();
    auto &s = rs.settings();
    auto *dev = engine.device();
    const auto &info = dev->info();
    const auto feature = RHI::computeQueues(info);
    const bool native = info.supports_async_compute;
    if (g_backend == RHI::BackendType::Metal) CHECK(native);
    if (g_backend == RHI::BackendType::WebGPU || g_backend == RHI::BackendType::OpenGL) CHECK(!native);
    auto scene = Scene::loadFromFile(engine, assetPath("scenes/p15_gpu_driven_showcase.scene.json"), GENESIS_ASSET_DIR);
    CHECK_MSG(scene.ok, scene.error.c_str());
    if (!scene.ok) return;
    CHECK(s.async_compute);
    const bool compute = rs.gpuDriven().usesComputePath();
    auto checkRoute = [&](bool requested) {
        const auto &st = rs.stats();
        const auto &q = st.cull_queue;
        CHECK(st.gpu_driven_batches > 0 && st.gpu_driven_shadow_indirect_draws > 0);
        CHECK_EQ(st.shadow_cascades, 4u);
        CHECK_EQ(q.cpu_views, compute ? 0u : 5u);
        CHECK_EQ(q.dispatches, compute ? 5u : 0u);
        CHECK_EQ(q.async_dispatches, requested && native ? 5u : 0u);
        CHECK_EQ(q.submissions, requested && native ? 1u : 0u);
        CHECK_EQ(std::string(q.path), std::string(requested && native ? feature.path : compute ? "graphics" : "cpu_cull"));
    };
    for (int i = 0; i < 3; ++i) CHECK(engine.tick());
    Image on, off;
    CHECK(te.capture(on));
    CHECK(on.averageLuminance() > 0.06f && on.countAbove(0.55f) > 500);
    checkRoute(true);
    std::printf("\n  %s: %s (%s), dispatches=%u async=%u submissions=%u\n", RHI::backendTypeName(g_backend),
        rs.stats().cull_queue.path, feature.prerequisite.evidence, rs.stats().cull_queue.dispatches,
        rs.stats().cull_queue.async_dispatches, rs.stats().cull_queue.submissions);
    saveCapture(on, "requested");
    auto *label = engine.world().getComponent<ECS::UIWidgetComponent>(Game::findUIEntity(engine.world(), "cull_queue_stats"));
    CHECK(label && label->text.find(native ? "Async 5/5" : compute ? "Serial fallback" : "CPU culling") != std::string::npos);
    click(engine, "async_compute_toggle");
    CHECK(!s.async_compute);
    CHECK(engine.tick());
    CHECK(te.capture(off));
    checkRoute(false);
    saveCapture(off, "serial");
    CHECK(label && label->text.find(compute ? "Disabled" : "CPU culling") != std::string::npos);
    click(engine, "async_compute_toggle");
    CHECK(s.async_compute);
    click(engine, "p15_orbit_toggle");
    for (uint32_t i = 0; i < info.frames_in_flight * 4 + 1; ++i)
    {
        s.async_compute = i % 3 != 0;
        s.gpu_cull_max_distance = (i % 2) ? 0.0f : 24.0f;
        CHECK(engine.tick());
        checkRoute(s.async_compute);
    }
    click(engine, "p15_orbit_toggle");
    CHECK(engine.collectScriptErrors().empty());
    CHECK(!dev->deviceLost());

    // Freeze simulation so lighting, HUD and camera are identical. Compare the
    // rendered pixels, not just the CPU estimate of the visibility count.
    engine.setSimulationSuspended(true);
    s.gpu_cull_max_distance = 0.0f;
    s.async_compute = false;
    CHECK(te.capture(off));
    s.async_compute = true;
    CHECK(te.capture(on));
    checkRoute(true);
    const float difference = on.meanAbsDifference(off);
    std::printf("  Serial/async mean absolute difference %.7f\n", difference);
    CHECK(difference < 0.0005f);
    // Exercise two producers and one graphics submission. Rotate through
    // every in-flight slot twice, including a serial interval between uses.
    auto hdr = rs.createRenderTexture("p17.editor.hdr", 192, 128, true, true);
    auto view = rs.createRenderTexture("p17.editor.output", 192, 128, false, false);
    auto commands = std::make_shared<Render::CommandBuffer>("editor view");
    commands->setRenderTarget(hdr);
    commands->clearRenderTarget(true, Math::Color::black(), true);
    commands->setViewProjection(Math::Mat4::lookAt({30, 18, 6}, {0, 1, 0}, {0, 1, 0}),
        Math::Mat4::perspective(Math::toRadians(55), 1.5f, 0.1f, 150, info.clip_depth_zero_to_one));
    commands->drawScene();
    commands->blit(Render::RenderTargetId::of(hdr), Render::RenderTargetId::of(view),
                   Render::PostEffect::None, Math::Vec4(1), Math::Color::white(), true);
    rs.setEditorViewCommands(commands);
    for (uint32_t i = 0; i < 3 * info.frames_in_flight; ++i)
    {
        s.async_compute = (i / info.frames_in_flight) != 1;
        rs.setEditorViewportOutput(view, false);
        CHECK(engine.tick());
        const auto &q = rs.stats().cull_queue;
        CHECK_EQ(q.dispatches, compute ? 10u : 0u);
        CHECK_EQ(q.async_dispatches, native && s.async_compute ? 10u : 0u);
        CHECK_EQ(q.submissions, native && s.async_compute ? 2u : 0u);
    }
    dev->waitIdle();
    rs.setEditorViewCommands({});
    if (native && std::getenv("GENESIS_P17_BENCH"))
    {
        // Measure end-to-end throughput, not graphics-only GPU timestamps.
        for (bool enable : {false, true, true, false})
        {
            s.async_compute = enable;
            for (int i = 0; i < 8; ++i) CHECK(engine.tick());
            dev->waitIdle();
            auto start = std::chrono::steady_clock::now();
            constexpr int frames = 60;
            for (int i = 0; i < frames; ++i) CHECK(engine.tick());
            dev->waitIdle();
            auto elapsed = std::chrono::steady_clock::now() - start;
            std::printf("  %s: %.3f ms/frame (%d frames)\n", rs.stats().cull_queue.path,
                std::chrono::duration<double, std::milli>(elapsed).count() / frames, frames);
        }
    }
    s.async_compute = true;
    const auto visible = rs.stats().gpu_driven_visible_instances;
    s.gpu_cull_max_distance = 20.0f;
    Image near;
    CHECK(te.capture(near));
    CHECK(rs.stats().gpu_driven_visible_instances < visible);
    CHECK(on.meanAbsDifference(near) > 0.005f);
    s.gpu_driven_enabled = false;
    CHECK(engine.tick());
    CHECK_EQ(rs.stats().cull_queue.submissions, 0u);
    CHECK_EQ(std::string(rs.stats().cull_queue.path), std::string("idle"));
    dev->waitIdle();
}

TEST_GPU(p17_async_compute, scene_roundtrip_and_reset_for_legacy_assets)
{
    TestEngine te;
    if (!te.init(96, 64)) return;
    auto &s = te.engine.render().settings();
    s.async_compute = true;
    const auto text = Scene::saveToText(te.engine, GENESIS_ASSET_DIR);
    s.async_compute = false;
    CHECK(Scene::loadFromText(te.engine, text, GENESIS_ASSET_DIR).ok);
    CHECK(s.async_compute);
    CHECK(Scene::loadFromText(te.engine, R"({"version":2,"entities":[]})", GENESIS_ASSET_DIR).ok);
    CHECK(!s.async_compute);
}

// Exercise the generic scheduler independently of the renderer's fast path.
// A real compute dispatch increments one indirect counter. The graphics stream
// copies it back. Replaying the schedule must respect the previous accesses.
TEST_GPU(p17_async_compute, hybrid_compute_to_graphics_copy_and_replay)
{
    TestEngine te;
    if (!te.init(80, 60)) return;
    auto *dev = te.engine.device();
    if (!dev->info().supports_compute) SKIP("No compute shader API on this context");
    using namespace RHI;
    PipelineDesc pd;
    pd.name = "test.p17";
    pd.is_compute = true;
    pd.compute_workgroup_x = 64;
    ShaderStageDesc cs;
    CHECK(Render::detail::fillShaderStage("scene/gpu_cull.comp", g_backend, ShaderStageFlagBits::Compute, cs));
    pd.shaders = {cs};
    const char *names[] = {"GpuCullParams", "GpuInstances", "GpuBatches", "GpuIndirectCommands", "GpuVisibleIndices"};
    for (uint32_t i = 0; i < 5; ++i)
    {
        ResourceBinding b;
        b.binding = i;
        b.name = names[i];
        b.type = i ? ResourceType::StorageBuffer : ResourceType::UniformBuffer;
        b.stages = uint32_t(ShaderStageFlagBits::Compute);
        pd.resource_layout.bindings.push_back(b);
    }
    auto *layout = dev->createResourceLayout(pd.resource_layout);
    auto *pipeline = dev->createPipeline(pd);
    CHECK(layout && pipeline);
    if (!layout || !pipeline) return;
    auto *set = dev->createDescriptorSet(layout, 0);
    CHECK(set);
    if (!set) return;

    Render::GpuCullParamsUBO params{};
    params.counts[0] = params.counts[1] = 1;
    Render::GpuInstanceData instance{};
    Render::GpuBatchInfo batch{};
    batch.max_instances = 1;
    DrawIndexedIndirectCommand indirect{};
    indirect.index_count = 36;
    uint32_t visible = 0;
    const void *data[] = {&params, &instance, &batch, &indirect, &visible};
    const uint64_t sizes[] = {sizeof(params), sizeof(instance), sizeof(batch), sizeof(indirect), sizeof(visible)};
    RHIBuffer *resources[5]{};
    DescriptorBufferInfo buffers[5]{};
    WriteDescriptorSet writes[5]{};
    PassDesc produce;
    produce.name = "compact";
    produce.queue = RHIQueueClass::Compute;
    produce.independent_compute = true;
    for (uint32_t i = 0; i < 5; ++i)
    {
        BufferDesc d;
        d.allow_async_compute = true;
        d.name = names[i];
        d.size = d.initial_data_size = sizes[i];
        d.initial_data = data[i];
        d.memory_usage = MemoryUsage::CpuToGpu;
        d.usage = uint32_t(i ? BufferUsageFlagBits::Storage : BufferUsageFlagBits::Uniform);
        if (i == 3) d.usage |= uint32_t(BufferUsageFlagBits::TransferSrc);
        auto *buffer = dev->createBuffer(d);
        CHECK(buffer);
        if (!buffer) return;
        resources[i] = buffer;
        buffers[i] = {buffer, 0, d.size};
        writes[i].binding = i;
        writes[i].type = pd.resource_layout.bindings[i].type;
        writes[i].buffer_info = &buffers[i];
        if (i <= 3) produce.read_buffers.push_back({buffer, BufferAccess::ShaderRead});
        if (i >= 3) produce.write_buffers.push_back({buffer, BufferAccess::ShaderWrite});
    }
    set->write(writes, 5);
    BufferDesc dst;
    dst.name = "counter.readback";
    dst.size = sizeof(indirect);
    dst.memory_usage = MemoryUsage::GpuToCpu;
    dst.usage = uint32_t(BufferUsageFlagBits::TransferDst) | uint32_t(BufferUsageFlagBits::TransferSrc);
    auto *staging = dev->createBuffer(dst);
    CHECK(staging);
    if (!staging) return;
    HybridScheduler scheduler;
    auto *producer = scheduler.addPass(produce);
    producer->begin(CommandBufferUsage::RenderFrame);
    producer->bindPipeline(pipeline);
    producer->bindDescriptorSets(pipeline, &set, 1, nullptr, 0);
    producer->dispatch(1);
    producer->end();
    PassDesc consume;
    consume.name = "copy";
    consume.read_buffers = {{resources[3], BufferAccess::TransferRead}};
    consume.write_buffers = {{staging, BufferAccess::TransferWrite}};
    auto *consumer = scheduler.addPass(consume);
    consumer->begin(CommandBufferUsage::RenderFrame);
    consumer->copyBufferToBuffer(resources[3], 0, staging, 0, dst.size);
    consumer->bufferBarrier(staging, BufferAccess::TransferWrite, BufferAccess::HostRead);
    consumer->end();
    for (uint32_t iteration = 1; iteration <= 2; ++iteration)
    {
        auto *cmd = dev->createCommandBuffer(CommandBufferUsage::OneTimeSubmit);
        cmd->begin(CommandBufferUsage::OneTimeSubmit);
        CHECK_MSG(scheduler.execute(cmd), scheduler.lastError());
        cmd->end();
        dev->submitAndWait(cmd);
        const bool expect_async = dev->info().supports_async_compute && iteration == 1;
        CHECK_EQ(scheduler.stats().async_submissions, expect_async ? 1u : 0u);
        CHECK_EQ(scheduler.stats().async_dispatches, expect_async ? 1u : 0u);
        CHECK(scheduler.serialPhysicalQueueFallback() == !expect_async);
        CHECK(scheduler.stats().automatic_dependency_count > 0);
        auto *result = static_cast<const DrawIndexedIndirectCommand *>(staging->map(0, dst.size));
        CHECK(result);
        if (result)
        {
            CHECK_EQ(result->index_count, 36u);
            CHECK_EQ(result->instance_count, iteration);
            staging->unmap();
        }
        dev->destroyCommandBuffer(cmd);
    }
    scheduler.clear();
    dev->destroyBuffer(staging);
    dev->destroyDescriptorSet(set);
    for (auto *buffer : resources) dev->destroyBuffer(buffer);
    dev->destroyPipeline(pipeline);
    dev->destroyResourceLayout(layout);
}
