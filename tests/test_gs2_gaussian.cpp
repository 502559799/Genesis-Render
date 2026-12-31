// GS-2 scene assets and independent views. Exercise real draws, including CPU fallback.
#include "test_gpu_utils.hpp"
#include "assets/asset_pipeline.hpp"
#include "scene/gaussian_splat_json.hpp"
#include "scene/scene_loader.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>

using namespace Genesis;

namespace
{
    using Json = nlohmann::json;
    namespace fs = std::filesystem;

    struct CloudFiles
    {
        fs::path dir = fs::temp_directory_path() / ("gs2_" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::path file = dir / "dot.splat";

        CloudFiles() { fs::create_directories(dir); write(false); }
        ~CloudFiles() { std::error_code ec; fs::remove_all(dir, ec); }

        void write(bool blue)
        {
            const float xyz_scale[] = {0.f, 0.f, 0.f, .4f, .35f, .1f};
            const uint8_t rgba_rot[] = {uint8_t(blue ? 0 : 255), 0, uint8_t(blue ? 255 : 0), 255, 255, 128, 128, 128};
            std::ofstream out(file, std::ios::binary);
            out.write(reinterpret_cast<const char *>(xyz_scale), sizeof(xyz_scale));
            out.write(reinterpret_cast<const char *>(rgba_rot), sizeof(rgba_rot));
        }
    };

    void simpleView(gpu_test::TestEngine &te)
    {
        te.addCamera({0, 0, 5}, {0, 0, 0});
        auto &s = te.engine.render().settings();
        s.show_skybox = s.use_ibl = s.framegraph = false;
        s.tonemap_mode = Render::TonemapMode::None;
        s.exposure = s.gamma = 1;
    }
}

TEST(gaussian, component_aliases_parameters_and_validation)
{
    for (const auto &file : {"a.PLY", "abc.splat", "demo.SpZ"})
        CHECK(Assets::defaultImportTypeForPath(file) == Assets::ImportResourceType::GaussianSplat);
    Json source = {{"source_path", "res://splats/a.spz"}, {"max_splats", 19}, {"tint", {.4f, .3f, .2f}},
                   {"depth_test", false}, {"evaluate_sh", false}, {"opacity_scale", 0.5f}, {"lod_distance", 2.5f},
                   {"large_splat_sigma", 2.2}};
    auto gs = source.get<ECS::GaussianSplatComponent>();
    CHECK(gs.source_path == "res://splats/a.spz" && gs.max_splats == 19);
    CHECK(gs.lod_distance == 2.5f);
    CHECK(Json::object().get<ECS::GaussianSplatComponent>().lod_distance == 0.f);
    CHECK(gs.large_splat_sigma == 2.2f);
    CHECK(Json::object().get<ECS::GaussianSplatComponent>().large_splat_sigma == 3.33f);
    const Json full = {{"large_splat_sigma", 3.33}};
    CHECK(!Json(full.get<ECS::GaussianSplatComponent>()).contains("large_splat_sigma"));
    CHECK(!gs.depth_test && !gs.evaluate_sh && gs.srgb_to_linear && gs.tint.a == 1);
    gs.tree_visible = false;
    Json saved = gs;
    CHECK(saved.at("path") == gs.source_path && !saved.contains("tree_visible"));
    CHECK(saved.get<ECS::GaussianSplatComponent>().tree_visible);
    CHECK(saved.get<ECS::GaussianSplatComponent>().large_splat_sigma == 2.2f);
    CHECK(Json(saved.get<ECS::GaussianSplatComponent>()) == saved);
    for (const Json &invalid : {Json{{"max_splats", -1}}, Json{{"max_splats", 4294967296ull}},
                                Json{{"lod_distance", -1}}, Json{{"lod_distance", "1"}}, Json{{"lod_distance", 1000001}},
                                Json{{"large_splat_sigma", 1.49}}, Json{{"large_splat_sigma", 3.331}},
                                Json{{"large_splat_sigma", true}}, Json{{"large_splat_sigma", "2"}},
                                Json{{"alpha_cutoff", -1}}, Json{{"tint", {1, 0}}}})
    {
        bool rejected = false;
        try { (void)invalid.get<ECS::GaussianSplatComponent>(); }
        catch (const std::exception &) { rejected = true; }
        CHECK(rejected);
    }
}

TEST_GPU(gaussian, scene_roundtrip_transforms_and_hot_reload)
{
    CloudFiles files;
    gpu_test::TestEngine te;
    if (!te.init(192, 128, false, false)) return;
    auto &engine = te.engine;
    auto &world = engine.world();
    auto &rs = engine.render();
    const std::string scene = R"({"version":2,"entities":[
        {"name":"Left","transform":{"position":[-1,0,0]},"components":{"gaussian":{"source_path":"res://dot.splat"}}},
        {"name":"Right","transform":{"position":[1,0,0]},"components":{"gaussian_splat":{"path":"dot.splat"}}}
    ]})";
    CHECK(Scene::loadFromText(engine, scene, files.dir.string()).ok);
    simpleView(te);
    const auto left = world.findEntity("Left");
    auto *a = world.getComponent<ECS::GaussianSplatComponent>(left);
    auto *b = world.getComponent<ECS::GaussianSplatComponent>(world.findEntity("Right"));
    CHECK(a && b && a->source_path == b->source_path);
    if (!a || !b) return;
    const auto saved = Scene::saveToText(engine, files.dir.string());
    CHECK(saved.find(files.dir.string()) == std::string::npos && saved.find("dot.splat") != std::string::npos);
    bool replaced = false;
    CHECK(!Scene::loadFromText(engine, R"({"entities":[{"components":{"gaussian_splat":{"max_splats":-1}}}]})",
                               "", "bad", [&] { replaced = true; }).ok);
    CHECK(!replaced && world.isAlive(left));
    gpu_test::Image both, one, hidden, refreshed;
    CHECK(te.capture(both));
    CHECK(rs.lastGaussianStats().total == 2 && rs.lastGaussianStats().drawn == 2);
    CHECK(both.luminance(68, 64) > .1f && both.luminance(124, 64) > .1f);
    b->tree_visible = false;
    rs.settings().framegraph = true;
    CHECK(te.capture(one));
    CHECK(rs.lastGaussianStats().total == 1 && one.luminance(68, 64) > .1f && one.luminance(124, 64) < .01f);
    a->visible = false;
    CHECK(te.capture(hidden));
    CHECK(rs.lastGaussianStats().drawn == 0 && hidden.averageChannel(0) < .001f);
    a->visible = true;

    const auto *cloud = rs.getOrLoadGaussianCloud(files.file.string());
    CHECK(cloud);
    if (!cloud) return;
    const auto generation = cloud->generation();
    std::ofstream(files.file, std::ios::binary) << "incomplete";
    std::string error;
    CHECK(!rs.reloadGaussianCloud(files.file.string(), &error) && !error.empty());
    CHECK(te.capture(refreshed));
    CHECK(cloud->generation() == generation && one.maxAbsDifference(refreshed) < .005f);
    CHECK(rs.lastGaussianStats().diagnostic.find("dot.splat") != std::string::npos);
    files.write(true);
    CHECK(engine.assets().reimport(files.file.string(), &error));
    CHECK(te.capture(refreshed));
    CHECK(cloud->generation() != generation && rs.getOrLoadGaussianCloud(files.file.string(), &error) == cloud && error.empty());
    CHECK(refreshed.averageChannel(2) > .01f && refreshed.averageChannel(0) < .001f);
    CHECK(Scene::loadFromText(engine, saved, files.dir.string(), "restored", [&] { world.clear(); }).ok);
    CHECK(te.capture(refreshed));
    CHECK(rs.lastGaussianStats().total == 2 && refreshed.averageChannel(2) > .02f);
}

TEST_GPU(gaussian, editor_view_and_independent_graph_source)
{
    CloudFiles files;
    gpu_test::TestEngine te;
    if (!te.init(192, 128, false, false)) return;
    simpleView(te);
    auto &w = te.engine.world();
    auto &rs = te.engine.render();
    auto e = w.createEntity("ECS only");
    w.addComponent<ECS::TransformComponent>(e).setPosition({1.6f, 0, 0});
    auto &gs = w.addComponent<ECS::GaussianSplatComponent>(e);
    gs.source_path = files.file.string();

    auto hdr = rs.createRenderTexture("gs.editor.hdr", 96, 96, true, true);
    auto out = rs.createRenderTexture("gs.editor.ldr", 96, 96, false, false);
    Render::CameraState editor;
    editor.lookAt({1.6f, 0, 5}, {1.6f, 0, 0});
    editor.orthographic = true;
    editor.ortho_size = 1.5f;
    editor.aspect = 1;
    editor.depth_zero_to_one = rs.device()->info().clip_depth_zero_to_one;
    editor.update();
    auto cb = std::make_shared<Render::CommandBuffer>("GS editor viewport");
    cb->setRenderTarget(hdr);
    cb->clearRenderTarget(true, Math::Color::black(), true);
    cb->setViewProjection(editor.view, editor.projection);
    cb->drawScene();
    cb->blit(Render::RenderTargetId::of(hdr), Render::RenderTargetId::of(out));
    rs.setEditorViewCommands(cb);
    rs.setEditorViewportOutput(out, true);
    gpu_test::Image main, viewport;
    CHECK(te.capture(main));
    CHECK(rs.lastGaussianStats().total == 2 && rs.lastGaussianStats().drawn == 2);
    CHECK(main.luminance(140, 64) > .1f && main.luminance(96, 64) < .03f);
    viewport.width = viewport.height = 96;
    viewport.rgba.resize(96 * 96 * 4);
    auto *read = rs.device()->createCommandBuffer(RHI::CommandBufferUsage::OneTimeSubmit);
    CHECK(read);
    if (!read) return;
    CHECK(read->readImagePixels(out->color(), 0, 0, viewport.rgba.data(), uint32_t(viewport.rgba.size())));
    rs.device()->destroyCommandBuffer(read);
    CHECK(viewport.luminance(48, 48) > .15f && viewport.averageChannel(0) > .07f);
    rs.setEditorViewCommands({});

    rs.settings().use_pipeline_graph = true;
    auto &graph = rs.pipelineGraph();
    graph.clear();
    const auto scene = graph.addNode(Render::GraphNodeKind::ScenePass, {});
    const auto node = graph.addNode(Render::GraphNodeKind::GaussianSplats, {});
    graph.findNode(node)->asset = files.file.string();
    const auto sink = graph.addNode(Render::GraphNodeKind::ViewportOutput, {});
    CHECK(graph.addLink(scene, 0, node, 0));
    CHECK(graph.addLink(node, 0, sink, 0));
    CHECK(te.capture(main));
    CHECK(rs.lastGaussianStats().drawn == 2 && rs.lastGaussianStats().total == 2);
    CHECK(main.luminance(96, 64) > .1f && main.luminance(140, 64) > .1f);
    graph.findNode(scene)->scene_layers = Render::SceneOpaque;
    graph.markDirty();
    CHECK(te.capture(main));
    CHECK(rs.lastGaussianStats().total == 1 && rs.lastGaussianStats().drawn == 1);
    CHECK(main.luminance(96, 64) > .1f && main.luminance(140, 64) < .03f);
    // A source with no ScenePass must not collect ECS or submitted clouds even when both are present.
    graph.clear();
    const auto standalone = graph.addNode(Render::GraphNodeKind::GaussianSplats, {});
    graph.findNode(standalone)->asset = files.file.string();
    const auto output = graph.addNode(Render::GraphNodeKind::ViewportOutput, {});
    CHECK(graph.addLink(standalone, 0, output, 0));
    rs.submitGaussianCloud(rs.getOrLoadGaussianCloud(files.file.string()));
    CHECK(te.capture(main));
    CHECK(rs.lastGaussianStats().total == 1 && rs.lastGaussianStats().drawn == 1);
    CHECK(main.luminance(96, 64) > .1f && main.luminance(140, 64) < .03f);
    graph.findNode(standalone)->asset = (files.dir / "missing.spz").string();
    graph.markDirty();
    CHECK(te.capture(main));
    CHECK(rs.lastGaussianStats().drawn == 0 && !rs.lastGaussianStats().diagnostic.empty());
}
