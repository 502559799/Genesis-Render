#include "test_gpu_utils.hpp"
#include "game/ui_layout.hpp"
#include "scene/scene_loader.hpp"
#include "renderer/hybrid_pipeline.hpp"
#include "rhi/hybrid_scheduler.hpp"
#include <filesystem>
#include <cstring>

using namespace Genesis;
using namespace gpu_test;

namespace
{
    void saveCapture(const Image &image, const std::string &mode)
    {
        if (const char *dir = std::getenv("GENESIS_P25_CAPTURE_DIR"))
        {
            std::filesystem::create_directories(dir);
            const auto name = std::string(dir) + "/" + RHI::backendTypeName(g_backend) + "_" + mode + ".png";
            CHECK(ResourceIO::writeImagePNG(name, image.width, image.height, image.rgba.data()));
        }
    }

    void click(Engine &engine, const char *id, bool quick = false)
    {
        auto &world = engine.world();
        auto *l = world.getComponent<ECS::UILayoutComponent>(Game::findUIEntity(world, id));
        CHECK(l && l->clip_rect.z > 0 && l->clip_rect.w > 0);
        if (!l)
            return;
        float x = l->clip_rect.x + l->clip_rect.z * 0.5f, y = l->clip_rect.y + l->clip_rect.w * 0.5f;
        engine.input().injectMouseMove(x, y);
        engine.input().injectMouseButton(0, true, x, y);
        if (!quick) CHECK(engine.tick());
        engine.input().injectMouseButton(0, false, x, y);
        CHECK(engine.tick());
    }
} // namespace

TEST(p25_prism, compute_queue_is_independent_of_native_trace)
{
    using namespace RHI;
    DeviceInfo info;
    info.supports_compute = true;
    RayTracingCapabilities portable;
    auto supportsQueue = [&] {
        for (const auto &row : capabilityMatrix(info, nullptr, &portable))
            if (!std::strcmp(row.id, "hybrid_ray_queue"))
                return row.support == Support::Full;
        CHECK(false);
        return false;
    };
    portable.portable_compute_dispatch = true;
    CHECK(!supportsQueue());
    portable.acceleration_structures = portable.software_fallback = true;
    CHECK(supportsQueue());
    CHECK(!portable.ray_queue);
    info.supports_compute = false;
    info.backend = BackendType::OpenGL;
    CHECK(!supportsQueue());
}

TEST_GPU(p25_prism, compact_queue_and_equivalent_shading)
{
    TestEngine te;
    if (!te.init(137, 83, false, false))
        return;
    auto *device = te.engine.device();
    using Cmd = RHI::RHICommandBuffer;
    using Usage = RHI::BufferUsageFlagBits;
    auto *args =
        device->createBuffer({16, uint32_t(Usage::Indirect), RHI::MemoryUsage::GpuOnly, nullptr, 0, "test.indirect"});
    CHECK(Cmd::validDispatchArgs(args, 4));
    CHECK(!Cmd::validDispatchArgs(args, 1));
    CHECK(!Cmd::validDispatchArgs(args, 8));
    CHECK(!Cmd::validDispatchArgs(args, UINT64_MAX - 3));
    CHECK(!Cmd::validDispatchArgs(nullptr, 0));
    RHI::DeferredRHICommandBuffer deferred;
    deferred.begin(RHI::CommandBufferUsage::RenderFrame);
    CHECK(!deferred.dispatchIndirect(args, 0));
    deferred.end();
    CHECK(!deferred.valid());
    if (args)
        device->destroyBuffer(args);
    Render::HybridPipeline p;
    const bool initialized = p.initialize(device, 137, 83);
    CHECK_MSG(initialized, p.lastError());
    if (!p.available())
        return;
    const bool compute = device->info().supports_compute;
    Render::HybridRenderSettings settings;
    Math::Vec3 eye(4.2f, 3, 6.2f), target(0, .65f, -.2f);
    auto draw = [&](bool queued) {
        settings.ray_queue = queued;
        const bool rendered = p.render(eye, target, 48.f, settings);
        CHECK_MSG(rendered, p.lastError());
        CHECK(p.stats().indirect == (queued && compute));
        CHECK_EQ(p.stats().cpu_readback_bytes, 0u);
        CHECK_EQ(p.stats().scheduler_passes, compute ? (queued ? 7u : 5u) : 4u);
        Image img;
        img.width = p.stats().width;
        img.height = p.stats().height;
        CHECK(p.capturePixels(img.rgba));
        CHECK(img.averageLuminance() > .04f && img.averageLuminance() < .96f);
        return img;
    };
    auto count = [&] {
        uint32_t tiles = 0;
        CHECK(p.captureTileCount(tiles) == compute);
        CHECK(tiles <= p.stats().tile_capacity);
        return tiles;
    };
    auto compare = [&] {
        auto direct = draw(false);
        auto indirect = draw(true);
        CHECK(direct.meanAbsDifference(indirect) < .0001f);
        return count();
    };
    CHECK(!Cmd::validDispatchArgs(p.sharedVertexBuffer(), 0));
    auto full = compare();
    CHECK(!compute || (full > 0 && full < 18 * 11));
    settings.compare_raster = true;
    auto split = compare();
    CHECK(!compute || (split > 0 && split < full));
    settings.compare_raster = false;
    settings.shadows = settings.ambient_occlusion = settings.diffuse_gi = false;
    auto reflection = compare();
    CHECK(!compute || (reflection > 0 && reflection <= full));
    settings.reflections = false;
    CHECK_EQ(compare(), 0u);
    std::printf("GPU queue tiles: full=%u split=%u reflection=%u off=0 capacity=%u\n", full, split, reflection,
                p.stats().tile_capacity);
    settings = {};
    CHECK_EQ(compare(), full);
    const auto keep = target;
    target = eye + Math::Vec3(.1f, 1.f, 0.f);
    CHECK_EQ(compare(), 0u);
    target = keep;
    CHECK(p.resize(112, 72));
    auto normal = draw(true);
    auto resized = count();
    settings.show_ray_tiles = true;
    auto overlay = draw(true);
    CHECK_EQ(count(), resized);
    CHECK((overlay.meanAbsDifference(normal) > .02f) == compute);
    CHECK(!device->deviceLost());
}

TEST_GPU(p25_prism, pipeline_controls_and_reload)
{
    TestEngine te;
    if (!te.init(960, 540, false, true))
        return;
    auto &engine = te.engine;
    auto &rs = engine.render();
    const bool compute = engine.device()->info().supports_compute;
    auto scene = Scene::loadFromFile(engine, assetPath("scenes/p25_prism.scene.json"), GENESIS_ASSET_DIR);
    CHECK_MSG(scene.ok, scene.error.c_str());
    if (!scene.ok)
        return;
    auto capture = [&](const char *name) {
        Image image;
        CHECK(engine.tick());
        CHECK(te.capture(image));
        saveCapture(image, name);
        if (image.valid())
            std::fill_n(image.rgba.begin(), image.width * 120 * 4, 0);
        CHECK(image.averageLuminance() > .035f && image.averageLuminance() < .92f);
        return image;
    };
    CHECK(engine.tick());
    auto start = capture("queue");
    CHECK_EQ(rs.stats().ray_queues, compute ? 1u : 0u);
    auto checkResolution = [&] {
        const auto &s = rs.stats();
        CHECK_EQ(s.hybrid_width, s.scene_width);
        CHECK_EQ(s.hybrid_height, s.scene_height);
        CHECK_EQ(s.ray_tile_capacity, compute ? ((s.hybrid_width + 7) / 8) * ((s.hybrid_height + 7) / 8) : 0u);
    };
    CHECK_EQ(rs.stats().hybrid_width, 960u);
    CHECK_EQ(rs.stats().hybrid_height, 540u);
    checkResolution();
    auto hud = [&] {
        auto &world = engine.world();
        const auto *widget = world.getComponent<ECS::UIWidgetComponent>(Game::findUIEntity(world, "prism_stats"));
        CHECK(widget);
        return widget ? widget->text : std::string{};
    };
    CHECK(hud().find("960 x 540 px") != std::string::npos);
    for (int i = 0; i < 3; ++i)
    {
        click(engine, "prism_queue", true);
        CHECK_EQ(rs.stats().ray_queues, 0u);
        CHECK(hud().find("Full-frame trace") != std::string::npos);
        click(engine, "prism_queue", true);
        CHECK_EQ(rs.stats().ray_queues, compute ? 1u : 0u);
        CHECK(hud().find("Queue requested") != std::string::npos);
    }
    CHECK(engine.tick());
    CHECK(hud().find(compute ? "GPU indirect" : "Full-frame fallback") != std::string::npos);
    for (float scale : {.75f, 1.f})
    {
        rs.settings().render_scale = scale;
        for (uint32_t i = 0; i <= engine.device()->info().frames_in_flight; ++i)
        {
            CHECK(engine.tick());
            CHECK_EQ(rs.stats().scene_width, uint32_t(960 * scale));
            checkResolution();
        }
    }
    click(engine, "prism_queue");
    auto direct = capture("direct");
    CHECK_EQ(rs.stats().ray_queues, 0u);
    CHECK(start.meanAbsDifference(direct) < .0001f);
    click(engine, "prism_tiles");
    auto tiles = capture("tiles");
    CHECK(rs.stats().ray_tile_overlay == compute);
    CHECK((tiles.meanAbsDifference(start) > .025f) == compute);
    click(engine, "prism_split");
    auto split = capture("split");
    CHECK(split.meanAbsDifference(tiles) > .002f);
    auto text = Scene::saveToText(engine, GENESIS_ASSET_DIR);
    click(engine, "prism_sky");
    auto sky = capture("sky");
    CHECK(sky.meanAbsDifference(split) > .03f);
    click(engine, "prism_sky");
    click(engine, "prism_tiles");
    click(engine, "prism_split");
    click(engine, "prism_gi");
    auto noGi = capture("no_gi");
    CHECK(noGi.meanAbsDifference(start) > .0005f);
    click(engine, "prism_gi");
    click(engine, "prism_near");
    CHECK(capture("near").meanAbsDifference(start) > .03f);
    click(engine, "prism_near");
    CHECK(capture("return").meanAbsDifference(start) < .0001f);
    CHECK(engine.collectScriptErrors().empty());
    engine.world().clear();
    CHECK(Scene::loadFromText(engine, text, GENESIS_ASSET_DIR).ok);
    CHECK(engine.tick());
    CHECK(rs.pipelineGraph().findNode(1) && rs.pipelineGraph().findNode(1)->mode == 15);
    CHECK(rs.stats().ray_tile_overlay == compute);
    CHECK(!engine.device()->deviceLost());
}
