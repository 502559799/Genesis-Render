#include "test_gpu_utils.hpp"
#include "renderer/shaders/generated/genesis_shaders_generated.h"
#include "scene/scene_loader.hpp"

using namespace Genesis;
using namespace Genesis::Render;

TEST(m23, registry_covers_enabled_backend_payloads)
{
    CHECK(Shaders::shaderCount() > 0);
    CHECK(!Shaders::shaderAt(Shaders::shaderCount()));
    for (size_t i = 0; i < Shaders::shaderCount(); ++i)
    {
        const auto *s = Shaders::shaderAt(i);
        CHECK(s && s->name && Shaders::findShader(s->name) == s);
        if (!s) continue;
        CHECK_MSG(!GENESIS_RHI_OPENGL || (s->glsl && s->glsl_size), s->name);
        CHECK_MSG(!(GENESIS_RHI_VULKAN || GENESIS_RHI_WEBGPU) || (s->spirv && s->spirv_words), s->name);
        CHECK_MSG(!GENESIS_RHI_METAL || (s->msl && s->msl_size), s->name);
        CHECK_MSG(!GENESIS_RHI_WEBGPU || (s->wgsl && s->wgsl_size), s->name);
    }
}

TEST(m23, equivalent_depth_states_only)
{
    PipelineKey a, b;
    b.depth_test = b.depth_write = false;
    b.depth_compare = RHI::CompareOp::Always;
    CHECK(a.canonical() == b.canonical());
    CHECK_EQ(a.canonical().hash(), b.canonical().hash());
    a.depth_format = RHI::PixelFormat::D32_SFLOAT;
    CHECK(!(a.canonical() == b.canonical()));
    b.depth_format = a.depth_format;
    CHECK(!(a.canonical() == b.canonical()));
    a.depth_test = false;
    CHECK(a.canonical() == b.canonical());
    b.blend = BlendPreset::Alpha;
    CHECK(!(a.canonical() == b.canonical()));

    PipelineCache empty;
    CHECK(!empty.prewarm(a));
    CHECK_EQ(empty.size(), 0u);
    CHECK_EQ(empty.counts().failed, 1u);
    empty.shutdown();
    CHECK_EQ(empty.counts().failed, 0u);
}

TEST_GPU(m23, prewarm_before_ibl_and_camera_filters)
{
    gpu_test::TestEngine te;
    if (!te.init(480, 270)) return;
    auto &engine = te.engine;
    auto &rs = engine.render();
    std::string scene;
    CHECK(ResourceIO::readFileText(gpu_test::assetPath("scenes/camera_lab.scene.json"), scene));
    const auto render = scene.find("\"render\"");
    const auto start = scene.find('{', render);
    CHECK(start != std::string::npos);
    if (start == std::string::npos) return;
    scene.insert(start + 1, "\"prewarm_pipelines\":true,");
    const auto frame = rs.stats().frame_index;
    CHECK(Scene::loadFromText(engine, scene, GENESIS_ASSET_DIR).ok);
    const auto &w = rs.pipelineWarmup();
    CHECK(w.requested && !w.first_ready && !w.limited);
    CHECK(w.warm.created >= 9 && w.warm.created <= 32 && !w.warm.failed);
    CHECK_EQ(rs.stats().frame_index, frame);
    CHECK(!rs.iblReady());
    const auto prepared = w.warm.created + w.warm.hits;
    rs.prewarmPipelines(engine.world(), true);
    CHECK_EQ(w.warm.created, 0u);
    CHECK_EQ(w.warm.hits, prepared);
    CHECK_EQ(rs.stats().frame_index, frame);
    gpu_test::Image a, b;
    // IBL cube, SSR/DoF history and composite all use binding 0/2 in
    // different layouts. Creating these before any writes must be legal.
    CHECK(te.capture(a));
    CHECK(w.first_ready && !w.first.failed && w.first.hits > 0);
    CHECK_EQ(w.first.created, 0u);
    CHECK(a.averageLuminance() > .05f);
    CHECK(te.capture(b));
    CHECK_EQ(w.last.created, 0u);
    CHECK_EQ(a.maxAbsDifference(b), 0.f);
    // A subsequent output route needs new, legal variants on demand.
    rs.settings().fuse_output = false;
    CHECK(te.capture(b));
    CHECK(w.last.created > 0 && !w.last.failed);
    CHECK_EQ(w.first.created, 0u);
    CHECK(te.capture(b));
    CHECK_EQ(w.last.created, 0u);
    const auto saved = Scene::saveToText(engine, GENESIS_ASSET_DIR);
    CHECK(saved.find("prewarm_pipelines") != std::string::npos);
    engine.world().clear();
    CHECK(Scene::loadFromText(engine, R"({"version":2,"entities":[]})", GENESIS_ASSET_DIR).ok);
    CHECK(!rs.settings().prewarm_pipelines && !w.requested && !w.first_ready);
    CHECK(Scene::saveToText(engine, GENESIS_ASSET_DIR).find("prewarm_pipelines") == std::string::npos);
    CHECK(Scene::loadFromText(engine, saved, GENESIS_ASSET_DIR).ok);
    CHECK(rs.settings().prewarm_pipelines && w.requested && !w.first_ready && !w.warm.failed);
}

TEST_GPU(m23, manual_forward_and_framegraph_do_not_change_scene)
{
    gpu_test::TestEngine te;
    if (!te.init(320, 180)) return;
    auto &engine = te.engine;
    auto &rs = engine.render();
    auto &s = rs.settings();
    CHECK(Scene::loadFromFile(engine, gpu_test::assetPath("scenes/camera_lab.scene.json"), GENESIS_ASSET_DIR).ok);
    CHECK(!s.prewarm_pipelines && !rs.pipelineWarmup().requested);
    s.use_pipeline_graph = false;
    s.framegraph = false;
    s.gpu_driven_enabled = false;
    for (bool fg : {false, true})
    {
        s.framegraph = fg;
        s.fg_bloom = s.fg_ssao = fg;
        s.ssao_intensity = s.bloom_intensity = 1.f;
        const auto frame = rs.stats().frame_index;
        rs.prewarmPipelines(engine.world(), true);
        CHECK_EQ(rs.stats().frame_index, frame);
        CHECK(!s.prewarm_pipelines && rs.pipelineWarmup().warm.created > 0);
        gpu_test::Image image;
        CHECK(te.capture(image));
        CHECK(image.averageLuminance() > .05f);
        CHECK_EQ(rs.pipelineWarmup().last.created, 0u);
        CHECK_EQ(rs.pipelineWarmup().last.failed, 0u);
    }
}

TEST_GPU(m23, warmup_limit_preserves_lazy_variants)
{
    gpu_test::TestEngine te;
    if (!te.init(160, 90)) return;
    auto &rs = te.engine.render();
    nlohmann::json doc = {{"version", 2}, {"render", {{"skybox", false}, {"prewarm_pipelines", true}}}};
    // 36 distinct combinations exceed the per-request limit. They all
    // share one mesh and are submitted even if hidden behind another box.
    for (int style : {0, 1, 2})
        for (auto blend : {"transparent", "additive"})
            for (auto cull : {"front", "back", "none"})
                for (bool test : {false, true})
                {
                    const auto name = "m" + std::to_string(doc["materials"].size());
                    doc["materials"].push_back({{"name", name}, {"blend", blend}, {"cull", cull},
                        {"depth_test", test}, {"clearcoat", style == 1 ? .5 : 0.}, {"sheen", style == 2 ? .5 : 0.}});
                    doc["entities"].push_back({{"name", name}, {"mesh", {{"kind", "box"}}}, {"material", name}});
                }
    CHECK(Scene::loadFromText(te.engine, doc.dump(), GENESIS_ASSET_DIR).ok);
    const auto &w = rs.pipelineWarmup();
    CHECK(w.limited && !w.warm.failed);
    CHECK_EQ(w.warm.created + w.warm.hits, 32u);
    rs.settings().frustum_culling = false;
    gpu_test::Image frame;
    CHECK(te.capture(frame));
    CHECK(w.first.created > 0 && !w.first.failed);
    CHECK(rs.stats().draw_calls >= 36);
    CHECK(te.capture(frame));
    CHECK(!w.last.created && !w.last.failed);
}
