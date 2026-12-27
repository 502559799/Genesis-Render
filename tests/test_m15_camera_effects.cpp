#include "test_framework.hpp"
#include "test_gpu_utils.hpp"
#include "scene/scene_loader.hpp"

using namespace Genesis;
using namespace Genesis::Render;

namespace
{
    using K = GraphNodeKind;
    using gpu_test::Image;

    GraphNode &pass(PipelineGraph &pg, K kind)
    {
        for (auto &node : pg.nodes()) if (node.kind == kind) return node;
        CHECK_MSG(false, "Missing camera pass");
        return pg.nodes().front();
    }

    // A gradient-energy measurement over one fixed region of the camera lab.
    double detail(const Image &image, int x0, int y0, int x1, int y1)
    {
        double sum = 0;
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x)
            {
                float c = image.luminance(x, y);
                float dx = c - image.luminance(x + 1, y), dy = c - image.luminance(x, y + 1);
                sum += dx * dx + dy * dy;
            }
        return sum;
    }
}

TEST(m15, camera_preset_wiring_bypass_and_serialization)
{
    PipelineGraph graph;
    graph.loadPreset(PipelinePreset::CameraEffects);
    auto &ssr = pass(graph, K::ScreenReflection);
    auto &dof = pass(graph, K::DepthOfField);
    auto &lut = pass(graph, K::ColorLut);
    auto &aa = pass(graph, K::FXAA);
    auto &out = pass(graph, K::ViewportOutput);
    auto &source = pass(graph, K::ScenePass);
    auto &comp = pass(graph, K::HdrComposite);
    CHECK_EQ(out.mode, 1);
    CHECK(!graph.addLink(source.id, 0, dof.id, 1));
    CHECK(!graph.addLink(dof.id, 0, ssr.id, 0));
    CHECK(graph.compile() && graph.liveNodeCount() == 7);
    lut.asset = "textures/ember_lut.png";
    lut.mode = 1;
    ssr.enabled = dof.enabled = lut.enabled = aa.enabled = false;
    CHECK(graph.compile() && graph.liveNodeCount() == 3);
    CHECK(graph.executionInput(out.id, 0)->from_node == comp.id);
    CHECK(graph.executionInput(comp.id, 0)->from_node == source.id);
    CHECK(graph.findInputLink(out.id, 0)->from_node == aa.id);
    PipelineGraph copy;
    CHECK(copy.loadFromJson(graph.saveToJson()));
    CHECK(copy.liveNodeCount() == 3);
    CHECK(pass(copy, K::ColorLut).asset == lut.asset && pass(copy, K::ColorLut).mode == 1);
    for (auto &node : copy.nodes()) node.enabled = true;
    CHECK(copy.compile() && copy.liveNodeCount() == 7);
    CHECK(copy.executionInput(dof.id, 1)->from_slot == 1);
    CHECK(copy.executionInput(out.id, 0)->from_node == aa.id);
    copy.loadPreset(PipelinePreset::MaterialGlow);
    CHECK_EQ(pass(copy, K::ViewportOutput).mode, 0);
}

TEST_GPU(m15, camera_lab_frame_pixels_and_cost)
{
    gpu_test::TestEngine te;
    if (!te.init(480, 270)) return;
    auto result = Scene::loadFromFile(te.engine, gpu_test::assetPath("scenes/camera_lab.scene.json"), GENESIS_ASSET_DIR);
    CHECK_MSG(result.ok, result.error.c_str());
    if (!result.ok) return;

    auto &rs = te.engine.render();
    auto &pg = rs.pipelineGraph();
    // Keep the reference chain explicit for bit-exact checks of each filter.
    // M2-2 compares both output paths and their actual target/draw counts.
    rs.settings().fuse_output = false;
    rs.settings().pipeline_graph_keep_node_textures = false;
    auto &ssr = pass(pg, K::ScreenReflection);
    auto &dof = pass(pg, K::DepthOfField);
    auto &lut = pass(pg, K::ColorLut);
    auto &aa = pass(pg, K::FXAA);
    auto &out = pass(pg, K::ViewportOutput);
    Image full, baseline, test, neutral;
    auto capture = [&](Image &image)
    {
        pg.markDirty();
        CHECK(te.capture(image));
        CHECK(std::string(rs.stats().effective_pipeline) == "visual_graph");
    };
    capture(full);
    if (full.width != 480 || full.height != 270) { CHECK(false); return; }
    CHECK(full.averageLuminance() > .1f && full.averageLuminance() < .9f);
    CHECK_EQ(pg.lastPeakTransientTargets(), 2u);
    auto draws = rs.stats().draw_calls;
    rs.inspectPasses(true);
    capture(test);
    CHECK(test.maxAbsDifference(full) == 0);
    for (auto *node : {&ssr, &dof, &lut, &aa})
    {
        bool seen = false;
        for (const auto &preview : rs.passPreviews())
            if (preview.node == node->id && !preview.depth && preview.thumbnail && preview.thumbnail->valid()) seen = true;
        CHECK(seen && !node->bypass_reason);
    }
    rs.inspectPasses(false);
    rs.reloadImportedTexture(lut.asset);
    capture(test);
    CHECK_EQ(test.maxAbsDifference(full), 0.f);
    rs.settings().taa_enabled = true;
    capture(test);
    CHECK(te.capture(test) && rs.stats().taa_active && rs.stats().taa_history_frames > 0);
    CHECK(test.averageLuminance() > .1f && !ssr.bypass_reason && !dof.bypass_reason);
    rs.settings().taa_enabled = false;
    ssr.enabled = dof.enabled = lut.enabled = aa.enabled = false;
    capture(baseline);
    CHECK_EQ(pg.lastPeakTransientTargets(), 1u);
    CHECK_EQ(rs.stats().draw_calls + 4, draws);
    CHECK(full.meanAbsDifference(baseline) > .015f);

    // The receiving plane occupies only the lower half of the image.
    ssr.enabled = true;
    for (int budget : {0, 1, 2})
    {
        ssr.mode = budget;
        capture(test);
        CHECK(test.meanAbsDifference(baseline) > .003f);
        CHECK(std::equal(test.rgba.begin(), test.rgba.begin() + 480 * 120 * 4, baseline.rgba.begin()));
    }
    ssr.params.y = -5.f;
    capture(test);
    CHECK_EQ(test.maxAbsDifference(baseline), 0.f);
    ssr.enabled = false;

    // Check a distant strip and the in-focus ring independently, then refocus.
    dof.enabled = true;
    capture(test);
    CHECK(detail(test, 10, 20, 173, 92) < .8 * detail(baseline, 10, 20, 173, 92));
    CHECK(std::abs(detail(test, 212, 92, 264, 128) - detail(baseline, 212, 92, 264, 128)) < .001);
    dof.params.x = 12.5f;
    capture(test);
    CHECK(detail(test, 212, 92, 264, 128) < .95 * detail(baseline, 212, 92, 264, 128));
    dof.enabled = false;

    aa.enabled = true;
    capture(test);
    CHECK(test.meanAbsDifference(baseline) > .0001f);
    CHECK(detail(test, 12, 12, 465, 214) < detail(baseline, 12, 12, 465, 214));
    aa.enabled = false;
    lut.enabled = true;
    capture(test);
    CHECK(test.meanAbsDifference(baseline) > .01f);
    lut.params.x = 1.f;
    lut.asset = gpu_test::assetPath("textures/neutral_lut.png");
    for (int space : {0, 1})
    {
        lut.mode = space;
        capture(neutral);
        CHECK(neutral.meanAbsDifference(baseline) < .0015f);
    }
    // An invalid strip, missing depth and zero strength must all bypass
    // cleanly with no extra pass, even through multiple consecutive aliases.
    lut.asset = gpu_test::assetPath("textures/small_equirect.hdr");
    aa.enabled = dof.enabled = true;
    aa.params.x = 0;
    CHECK(pg.disconnectInput(dof.id, 1));
    capture(test);
    CHECK(lut.bypass_reason && aa.bypass_reason && dof.bypass_reason);
    CHECK_EQ(rs.stats().draw_calls + 4, draws);
    CHECK_EQ(test.maxAbsDifference(baseline), 0.f);

    // Gamma = 1 gives a linear reference. Check both portions of the
    // standard sRGB transfer against the measured RGB8 quantization interval.
    out.mode = 0;
    out.params.x = 1.f;
    capture(test);
    auto srgb = [](float c) { return c <= .0031308f ? 12.92f * c : 1.055f * std::pow(c, 1.f / 2.4f) - .055f; };
    int wrong = 0, dark = 0, bright = 0;
    for (size_t i = 0; i < test.rgba.size(); i += 4)
    {
        float c = test.rgba[i], value = baseline.rgba[i] / 255.f;
        if (c == 0.f) ++dark;
        if (c > 64.f) ++bright;
        if (value < srgb((c - .51f) / 255.f) - .003f || value > srgb((c + .51f) / 255.f) + .003f) ++wrong;
    }
    CHECK(dark > 100 && bright > 100);
    CHECK_EQ(wrong, 0);
}
