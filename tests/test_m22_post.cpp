#include "test_gpu_utils.hpp"
#include "assets/memory_budget.hpp"
#include "scene/scene_loader.hpp"

using namespace Genesis;
using namespace Genesis::Render;
using gpu_test::Image;

namespace
{
    using K = GraphNodeKind;

    uint64_t attachmentBytes(const RenderSystem &rs, const char *key = "rt.capture")
    {
        Assets::MemoryCategoryStats textures, meshes, targets, transient;
        std::vector<Assets::ResidentResourceInfo> items;
        rs.collectGpuMemoryStats(textures, meshes, targets, transient, &items);
        for (const auto &item : items) if (item.key == key) return item.bytes;
        return 0;
    }

    void compare(const Image &image, const Image &reference)
    {
        CHECK(reference.averageLuminance() > .08f && reference.averageLuminance() < .95f);
        CHECK(image.meanAbsDifference(reference) * 255.f < .1f);
        CHECK(image.maxAbsDifference(reference) * 255.f <= 8.f);
    }
}

TEST_GPU(m22, lazy_capture_half_targets_and_path_changes)
{
    gpu_test::TestEngine te;
    if (!te.init(321, 181)) return;
    auto &rs = te.engine.render();
    auto &s = rs.settings();
    CHECK_EQ(attachmentBytes(rs), 0u);
    s.fuse_output = false;
    const auto saved = Scene::saveToText(te.engine, GENESIS_ASSET_DIR);
    CHECK(Scene::loadFromText(te.engine, R"({"version":2,"entities":[]})", GENESIS_ASSET_DIR).ok);
    CHECK(s.fuse_output);
    CHECK(Scene::loadFromText(te.engine, saved, GENESIS_ASSET_DIR).ok);
    CHECK(!s.fuse_output);
    CHECK(Scene::loadFromFile(te.engine, gpu_test::assetPath("scenes/camera_lab.scene.json"), GENESIS_ASSET_DIR).ok);
    s.use_pipeline_graph = false;
    s.framegraph = true;
    s.bloom_intensity = .5f;
    s.ssao_intensity = 1.f;
    Image image, initial, off;
    auto check = [&](uint32_t targets, uint32_t half_draws)
    {
        CHECK(te.capture(image));
        const auto &post = rs.stats().post;
        const uint64_t half = uint64_t(image.width / 2) * (image.height / 2) * 8;
        CHECK_EQ(post.targets, targets);
        CHECK_EQ(post.target_bytes, targets * half);
        CHECK_EQ(post.draws, half_draws + 1);
        CHECK_EQ(post.capture_bytes, image.width * image.height * 4u);
        CHECK_EQ(post.capture_bytes, attachmentBytes(rs));
        CHECK_EQ(post.write_bytes, post.capture_bytes + half_draws * half);
        CHECK_EQ(rs.stats().feedback_skips, 0u);
        CHECK(image.averageLuminance() > .05f);
    };
    s.fg_ssao = s.fg_bloom = true;
    check(3, 6);
    initial = image;
    s.fg_ssao = false;
    check(2, 3);
    s.fg_bloom = false;
    check(0, 0);
    off = image;
    s.fg_ssao = true;
    check(2, 3);
    s.fg_bloom = true;
    check(3, 6);
    CHECK_EQ(initial.maxAbsDifference(image), 0.f);
    s.ssao_intensity = s.bloom_intensity = 0;
    check(0, 0);
    CHECK_EQ(off.maxAbsDifference(image), 0.f);
    rs.resize(409, 213);
    CHECK_EQ(attachmentBytes(rs), 0u);
    s.ssao_intensity = 1;
    check(2, 3);
    CHECK(image.width == 409 && image.height == 213);
    s.framegraph = false;
    check(0, 0);
    s.taa_enabled = true;
    CHECK(te.capture(image));
    CHECK(attachmentBytes(rs, "rt.taa_history_0") && attachmentBytes(rs, "rt.taa_history_1"));
    s.taa_enabled = false;
    check(0, 0);
    CHECK_EQ(attachmentBytes(rs, "rt.taa_history_0"), 0u);
    CHECK_EQ(attachmentBytes(rs, "rt.taa_history_1"), 0u);
    s.taa_enabled = true;
    CHECK(te.capture(image) && rs.stats().taa_active);
    CHECK(image.averageLuminance() > .05f);
}

TEST_GPU(m22, camera_output_transfer_preview_solo_and_hud)
{
    gpu_test::TestEngine te;
    if (!te.init(480, 270)) return;
    auto &rs = te.engine.render();
    auto &s = rs.settings();
    auto &pg = rs.pipelineGraph();
    CHECK(Scene::loadFromFile(te.engine, gpu_test::assetPath("scenes/camera_lab.scene.json"), GENESIS_ASSET_DIR).ok);
    CHECK(s.fuse_output);
    Image ref, image;
    auto capture = [&](Image &out, const char *route)
    {
        pg.markDirty();
        CHECK(te.capture(out));
        CHECK_EQ(std::string(rs.stats().post.output), std::string(route));
        CHECK_EQ(rs.stats().feedback_skips, 0u);
    };
    uint32_t comp = 0;
    for (auto &n : pg.nodes()) if (n.kind == K::HdrComposite) comp = n.id;
    CHECK(comp != 0);
    for (bool filters : {true, false})
    {
        for (auto &node : pg.nodes()) if (node.isCameraFilter()) node.enabled = filters;
        for (auto &sink : pg.nodes()) if (sink.kind == K::ViewportOutput)
        {
            for (int mode : {0, 1})
            {
                sink.mode = mode;
                s.fuse_output = false;
                capture(ref, "disabled");
                const auto before = rs.stats().post;
                CHECK_EQ(before.draws, filters ? 6u : 2u);
                s.fuse_output = true;
                capture(image, filters ? "fxaa" : "composite");
                compare(image, ref);
                CHECK_EQ(rs.stats().post.draws + 1, before.draws);
                CHECK_EQ(rs.stats().post.write_bytes + 480u * 270u * 8u, before.write_bytes);
                CHECK_EQ(rs.stats().post.targets, filters ? 2u : 0u);
                rs.inspectPasses(true);
                capture(image, "preview");
                CHECK_EQ(ref.maxAbsDifference(image), 0.f);
                CHECK(rs.pipelineNodeTexture(comp) && !rs.passPreviews().empty());
                rs.inspectPasses(false);
            }
        }
    }
    s.pipeline_graph_keep_node_textures = true;
    capture(image, "preview");
    CHECK(rs.pipelineNodeTexture(comp));
    s.pipeline_graph_keep_node_textures = false;
    pg.setSoloNode(comp);
    capture(image, "solo");
    CHECK_EQ(image.maxAbsDifference(ref), 0.f);
    pg.setSoloNode(0);
    s.render_scale = .75f;
    capture(image, "resample");
    CHECK_EQ(rs.stats().scene_width, 360u);
    CHECK_EQ(image.width, 480u);
    s.fuse_output = false;
    capture(ref, "disabled");
    CHECK_EQ(image.maxAbsDifference(ref), 0.f);
    s.render_scale = 1.f;
    s.fuse_output = true;
    rs.immediate(CameraEvent::Overlay).drawRect(0, 0, 30, 20, Math::Color(1, 0, 0, 1));
    capture(image, "composite");
    CHECK(!rs.pipelineNodeTexture(comp));
    uint8_t r, g, b, a;
    image.at(10, 10, r, g, b, a);
    CHECK(r == 255 && g == 0 && b == 0 && a == 255);
}

TEST_GPU(m22, parallel_bloom_outputs_survive_scratch_reuse)
{
    gpu_test::TestEngine te;
    if (!te.init(320, 180)) return;
    CHECK(Scene::loadFromFile(te.engine, gpu_test::assetPath("scenes/camera_lab.scene.json"), GENESIS_ASSET_DIR).ok);
    auto &rs = te.engine.render();
    auto &pg = rs.pipelineGraph();
    pg.clear();
    const auto scene = pg.addNode(K::ScenePass, {});
    const auto mix = pg.addNode(K::TwoWayBlend, {});
    const auto out = pg.addNode(K::ViewportOutput, {});
    uint32_t blooms[2]{};
    for (uint32_t i = 0; i < 2; ++i)
    {
        blooms[i] = pg.addNode(K::Bloom, {});
        pg.findNode(blooms[i])->params.x = i ? 5.f : .05f;
        const auto comp = pg.addNode(K::HdrComposite, {});
        CHECK(pg.addLink(scene, 0, blooms[i], 0));
        CHECK(pg.addLink(scene, 0, comp, 0));
        CHECK(pg.addLink(blooms[i], 0, comp, 2));
        CHECK(pg.addLink(comp, 0, mix, i));
    }
    CHECK(pg.addLink(mix, 0, out, 0));
    Image pooled, held;
    CHECK(te.capture(pooled));
    CHECK_EQ(std::string(rs.stats().post.output), std::string("separate"));
    CHECK_EQ(rs.stats().feedback_skips, 0u);
    rs.settings().pipeline_graph_keep_node_textures = true;
    CHECK(te.capture(held));
    CHECK_EQ(held.maxAbsDifference(pooled), 0.f);
    CHECK(rs.pipelineNodeTexture(blooms[0]) && rs.pipelineNodeTexture(blooms[1]));
    CHECK(rs.pipelineNodeTexture(blooms[0]) != rs.pipelineNodeTexture(blooms[1]));
    pg.findNode(blooms[0])->params.x = 5.f;
    CHECK(te.capture(held));
    CHECK(held.meanAbsDifference(pooled) > .001f);
    rs.settings().use_pipeline_graph = false;
    CHECK(te.capture(held));
    CHECK_EQ(rs.stats().post.targets, 0u);
    CHECK(!rs.pipelineNodeTexture(blooms[0]));
}
