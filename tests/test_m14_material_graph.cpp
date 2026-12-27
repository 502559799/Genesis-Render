#include "test_framework.hpp"
#include "test_gpu_utils.hpp"
#include "renderer/material_graph.hpp"
#include "renderer/shaders/generated/genesis_shaders_generated.h"
#include "scene/scene_loader.hpp"

using namespace Genesis;
using namespace Genesis::Render;

TEST(m14, expression_order_sharing_and_roundtrip)
{
    MaterialGraph g;
    g.nodes = {{1, "expression", {104, 8}, {}, {}, "1 + 2 * 3 - 4 / 5"},
               {2, "expression", {104, 108}, {}, {}, "2 * 3"},
               {3, "color", {}, {}, {.1f, .5f, .9f}}, {4, "time"}};
    g.outputs = {3, 1, 2, 2};
    std::string error;
    auto p = loadMaterialGraph(g.serialize(), error);
    CHECK_MSG(p && error.empty(), error.c_str());
    if (!p) return;
    CHECK(p->graph.serialize() == g.serialize());
    CHECK_EQ(p->count, 10); // 5 literals, 4 operators, one color. No time or repeated multiply.
    const auto &code = p->code;
    CHECK_EQ(code.outputs.x, 1.f);
    CHECK_EQ(code.outputs.y, 10.f);
    CHECK_EQ(code.outputs.z, 5.f);
    CHECK_EQ(code.outputs.z, code.outputs.w);
    CHECK_EQ(code.instructions[4].x, GS_OP_MUL);
    CHECK_EQ(code.instructions[5].x, GS_OP_ADD);
    CHECK_EQ(code.instructions[8].x, GS_OP_DIV);
    CHECK_EQ(code.instructions[9].x, GS_OP_SUB);
    CHECK_EQ(code.instructions[9].y, 6.f);
    CHECK_EQ(code.instructions[9].z, 9.f);
    g.nodes.push_back({5, "mul", {}, {3, 2}});
    g.remove(2);
    CHECK(g.nodes.back().inputs[1] == 0 && g.outputs[2] == 0 && g.outputs[3] == 0);
    for (const char *name : {"scene/pbr_graph.vert", "scene/pbr_graph.frag"})
    {
        const auto *s = Shaders::findShader(name);
        CHECK_MSG(s && (!GENESIS_RHI_OPENGL || s->glsl_size) &&
                  (!(GENESIS_RHI_VULKAN || GENESIS_RHI_WEBGPU) || s->spirv_words) &&
                  (!GENESIS_RHI_METAL || s->msl_size) && (!GENESIS_RHI_WEBGPU || s->wgsl_size), name);
    }
}

TEST(m14, invalid_documents_and_instruction_budget)
{
    MaterialGraph g;
    g.nodes = {{1, "value"}, {2, "sin", {}, {1}}};
    g.outputs[0] = 2;
    std::string error;
    auto reject = [&](nlohmann::json doc) {
        CHECK(!loadMaterialGraph(doc, error) && !error.empty());
    };
    auto doc = g.serialize();
    for (auto bad : {0, -1, 2, 1000001})
    {
        auto j = doc;
        j["nodes"][0]["id"] = bad;
        reject(j);
    }
    auto j = doc;
    j["outputs"]["opacity"] = 2;
    reject(j);
    j = doc;
    j["nodes"][1]["inputs"] = {2};
    j["outputs"] = nlohmann::json::object(); // disconnected cycles still fail
    reject(j);
    j = doc;
    j["nodes"][1]["inputs"] = {42};
    reject(j);
    j["nodes"][1]["inputs"] = {1, 1};
    reject(j);
    j["nodes"][1]["inputs"] = {1.5};
    reject(j);
    g.nodes[1].op = "expression";
    for (const char *expr : {"sin(", "mix(a,b)", "foo(a)", "a;", "1e90", "a b", "sin(a))", "a +"})
    {
        g.nodes[1].expression = expr;
        reject(g.serialize());
    }
    g.nodes[1].expression = std::string("a\0b", 3);
    reject(g.serialize());
    g.nodes[1].expression = std::string(MaterialGraph::max_expression + 1, '0');
    reject(g.serialize());
    g.nodes[1].expression = "mix(-a, saturate(sin(time)), fract(u))";
    CHECK(loadMaterialGraph(g.serialize(), error) && error.empty());
    g.nodes.resize(1);
    for (int i = 2; i <= GS_GRAPH_LIMIT + 1; ++i) g.nodes.push_back({i, "sin", {}, {i - 1}});
    g.outputs[0] = GS_GRAPH_LIMIT;
    auto p = compileMaterialGraph(g, error);
    CHECK(p && p->count == GS_GRAPH_LIMIT);
    ++g.outputs[0];
    reject(g.serialize());
}

TEST(m14, material_clone_disabled_and_transmission)
{
    MaterialGraph g;
    g.nodes = {{1, "value", {}, {}, {.1f}}};
    Material mat, clone;
    std::string error;
    mat.setGraph(compileMaterialGraph(g, error));
    CHECK(mat.graph() && !mat.usesGraph() && !mat.usesPhysicalLayout());
    mat.metallic = 1;
    mat.transmission = .8f;
    g.outputs[3] = 1;
    mat.setGraph(compileMaterialGraph(g, error));
    clone.copyFrom(mat);
    CHECK(mat.usesGraph() && mat.transmits() && clone.graph() == mat.graph());
    g.enabled = false;
    clone.setGraph(compileMaterialGraph(g, error));
    CHECK(!clone.usesGraph() && !clone.transmits() && mat.usesGraph());
    mat.shading = MaterialShading::Cloth;
    CHECK(!mat.usesGraph());
    mat.shading = MaterialShading::Unlit;
    CHECK(mat.usesGraph() && !mat.transmits());
}

TEST_GPU(m14, graph_switch_texture_and_framegraph)
{
    gpu_test::TestEngine te;
    if (!te.init(480, 270)) return;
    const auto res = Scene::loadFromFile(te.engine, gpu_test::assetPath("scenes/material_graph_lab.scene.json"), GENESIS_ASSET_DIR);
    CHECK_MSG(res.ok, res.error.c_str());
    if (!res.ok) return;
    auto &render = te.engine.render();
    auto &scene = render.scene();
    auto mat = scene.findMaterial("01 / Polar rim");
    CHECK(mat && mat->usesGraph());
    if (!mat || !mat->usesGraph()) return;
    for (auto name : {"02 / Tidal opal", "03 / Circuit"})
    {
        auto animated = scene.findMaterial(name);
        CHECK(animated && animated->usesGraph());
        if (animated) animated->setGraph(nullptr); // isolate the static rim
    }
    gpu_test::Image ref, frame;
    auto program = mat->graph();
    CHECK(te.capture(ref));
    CHECK(ref.averageLuminance() > .05f && mat->has_graph_binding);
    const auto draws = render.stats().draw_calls;
    mat->setGraph(nullptr);
    CHECK(te.capture(frame));
    CHECK(!mat->has_graph_binding && !mat->has_physical_binding);
    CHECK(frame.meanAbsDifference(ref) > .001f);
    mat->sheen = .4f;
    CHECK(te.capture(frame));
    CHECK(!mat->has_graph_binding && mat->has_physical_binding);
    mat->sheen = 0;
    mat->setGraph(program);
    CHECK(te.capture(frame));
    CHECK(mat->has_graph_binding && frame.meanAbsDifference(ref) < .00001f);
    CHECK_EQ(render.stats().draw_calls, draws);
    render.settings().framegraph = true;
    CHECK(te.capture(frame));
    CHECK(frame.meanAbsDifference(ref) < .002f);

    MaterialGraph g;
    g.nodes = {{1, "base"}, {2, "value", {}, {}, {0.f}}};
    g.outputs = {1, 0, 0, 2};
    std::string error;
    mat->setGraph(compileMaterialGraph(g, error));
    mat->metallic = 1.f;
    mat->transmission = .8f;
    mat->base_color = Math::Color(1, 1, 1, 1);
    CHECK(te.capture(ref));
    CHECK_EQ(render.stats().transparent_items, 1u);
    CHECK(mat->setTexture(TextureSlot::BaseColor, gpu_test::assetPath("textures/checker_albedo.png")));
    CHECK(te.capture(frame));
    CHECK(frame.meanAbsDifference(ref) > .001f);
    mat->setGraph(nullptr);
    CHECK(te.capture(frame));
    CHECK_EQ(render.stats().transparent_items, 0u);
}

TEST(m14, pass_shading_and_explicit_blend)
{
    Material mat;
    mat.transmission = .8f;
    CHECK(mat.isTransparent(ShadingMode::CookTorrance));
    CHECK(mat.transmits(ShadingMode::BlinnPhong));
    CHECK(!mat.transmits(ShadingMode::Unlit));
    CHECK(!mat.isTransparent(ShadingMode::Unlit));
    CHECK_EQ(mat.buildUBO(ShadingMode::Unlit).params1.w, 2.f);
    mat.shading = MaterialShading::BlinnPhong;
    CHECK(mat.transmits(ShadingMode::Unlit));
    CHECK_EQ(mat.buildUBO(ShadingMode::Unlit).params1.w, 1.f);
    mat.shading = MaterialShading::Default;
    for (auto blend : {MaterialBlend::Transparent, MaterialBlend::Additive})
    {
        mat.blend = blend;
        CHECK(mat.isTransparent(ShadingMode::Unlit));
        CHECK(!mat.transmits(ShadingMode::Unlit));
    }
}

TEST_GPU(m14, effective_shading_queues_bloom_and_node_preview)
{
    gpu_test::TestEngine te;
    if (!te.init(480, 270)) return;
    auto res = Scene::loadFromFile(te.engine, gpu_test::assetPath("scenes/material_graph_lab.scene.json"), GENESIS_ASSET_DIR);
    CHECK_MSG(res.ok, res.error.c_str());
    if (!res.ok) return;
    auto &render = te.engine.render();
    auto &settings = render.settings();
    auto &pg = render.pipelineGraph();
    auto mat = render.scene().findMaterial("01 / Polar rim");
    CHECK(mat && mat->usesGraph());
    if (!mat || !mat->usesGraph()) return;
    for (auto name : {"02 / Tidal opal", "03 / Circuit"})
        if (auto other = render.scene().findMaterial(name)) other->setGraph(nullptr);
    const auto original = mat->graph();
    pg.clear();
    auto add = [&](GraphNodeKind kind) { return pg.addNode(kind, {0, 0}); };
    const auto scene = add(GraphNodeKind::ScenePass);
    const auto comp = add(GraphNodeKind::HdrComposite);
    const auto out = add(GraphNodeKind::ViewportOutput);
    CHECK(pg.addLink(scene, 0, comp, 0) && pg.addLink(comp, 0, out, 0));
    gpu_test::Image reference, result, preview;
    std::string error;
    // Match the built-in path with exposure and ACES on the composite, gamma
    // only on the sink. Intermediate half-float rounding is expected.
    CHECK(te.capture(reference));
    settings.use_pipeline_graph = true;
    pg.findNode(comp)->params = Math::Vec4(settings.exposure, .6f, 0.f, 0.f);
    pg.findNode(out)->params.x = settings.gamma;
    CHECK(te.capture(result));
    CHECK(result.meanAbsDifference(reference) < .001f);
    pg.findNode(out)->params.x = 1.f;
    CHECK(te.capture(preview));
    CHECK(preview.averageLuminance() + .03f < result.averageLuminance());
    pg.findNode(out)->params.x = settings.gamma;
    pg.findNode(scene)->mode = 2;
    for (int path = 0; path < 3; ++path)
    {
        settings.framegraph = path == 1;
        settings.use_pipeline_graph = path == 2;
        settings.shading_mode = path == 2 ? ShadingMode::CookTorrance : ShadingMode::Unlit;
        for (bool active : {true, false})
        {
            mat->setGraph(active ? original : nullptr);
            mat->transmission = .8f;
            mat->shading = MaterialShading::Unlit;
            CHECK(te.capture(reference));
            auto draws = render.stats().draw_calls;
            mat->shading = MaterialShading::Default;
            CHECK(te.capture(result));
            CHECK(std::string(render.stats().effective_pipeline) == (path == 2 ? "visual_graph" : path ? "framegraph" : "forward"));
            CHECK_EQ(render.stats().transparent_items, 0u);
            CHECK_EQ(render.stats().draw_calls, draws);
            CHECK(!mat->has_background_binding && result.meanAbsDifference(reference) < .00001f);
            mat->shading = MaterialShading::CookTorrance;
            CHECK(te.capture(result));
            CHECK_EQ(render.stats().transparent_items, 1u);
            CHECK(mat->has_background_binding && render.stats().draw_calls == draws + 1);
        }
        mat->shading = MaterialShading::Default;
        mat->transmission = 0.f;
        mat->setGraph(original);
        CHECK(te.capture(reference));
        auto draws = render.stats().draw_calls;
        CHECK(!render.previewMaterialNode(mat, 999, error) && !error.empty());
        CHECK(render.previewMaterialNode(mat, 1, error) && error.empty());
        CHECK(te.capture(preview));
        CHECK(render.stats().draw_calls == draws && preview.meanAbsDifference(reference) > .001f);
        CHECK(render.previewMaterialNode(mat, 3, error));
        CHECK(te.capture(result) && result.meanAbsDifference(preview) > .001f);
        CHECK(te.capture(preview) && preview.meanAbsDifference(reference) < .00001f);
        CHECK(mat->graph() == original && mat->shading == MaterialShading::Default);
        // A preview must show the selected node itself. Compare to the same
        // output wired explicitly to emission with a black base.
        auto equivalent = original->graph;
        equivalent.nodes.push_back({9, "value", {}, {}, {0.f}});
        equivalent.outputs = {9, 3, 0, 0};
        mat->setGraph(compileMaterialGraph(equivalent, error));
        mat->shading = MaterialShading::Unlit;
        CHECK(te.capture(preview) && preview.meanAbsDifference(result) < .00001f);
        for (auto model : {MaterialShading::CookTorrance, MaterialShading::BlinnPhong, MaterialShading::Unlit,
                           MaterialShading::Cloth, MaterialShading::Subsurface})
        {
            mat->shading = model;
            mat->setGraph(original);
            CHECK(te.capture(result));
            mat->setGraph(nullptr);
            CHECK(te.capture(preview));
            const bool bypass = model == MaterialShading::Cloth || model == MaterialShading::Subsurface;
            CHECK(bypass ? result.maxAbsDifference(preview) == 0.f : result.meanAbsDifference(preview) > .001f);
        }
        mat->shading = MaterialShading::Default;
        mat->setGraph(original);
    }

    auto bloom = add(GraphNodeKind::Bloom);
    CHECK(pg.addLink(scene, 0, bloom, 0) && pg.addLink(bloom, 0, comp, 2));
    pg.findNode(bloom)->params.x = .35f;
    CHECK(te.capture(result));
    CHECK(result.meanAbsDifference(reference) > .0001f);
    CHECK(pg.removeNode(bloom));

    // Render the same glass in two simultaneous geometry passes. Restrict
    // each pass to the expected layer to catch missing and duplicate draws.
    const auto other = add(GraphNodeKind::ScenePass);
    const auto mix = add(GraphNodeKind::TwoWayBlend);
    CHECK(pg.addLink(scene, 0, mix, 0) && pg.addLink(other, 0, mix, 1) && pg.addLink(mix, 0, comp, 0));
    pg.findNode(mix)->mode = 1;
    pg.findNode(mix)->params.x = .5f;
    mat->transmission = .8f;
    for (bool unlit_first : {true, false})
    {
        const auto lit = unlit_first ? other : scene, unlit = unlit_first ? scene : other;
        pg.findNode(unlit)->mode = 2;
        pg.findNode(lit)->mode = 0;
        pg.findNode(unlit)->scene_layers = AllSceneLayers;
        pg.findNode(lit)->scene_layers = AllSceneLayers;
        pg.markDirty();
        CHECK(te.capture(reference));
        CHECK(std::string(render.stats().effective_pipeline) == "visual_graph");
        CHECK(render.settings().shading_mode == ShadingMode::CookTorrance);
        const auto draws = render.stats().draw_calls;
        const bool driven = settings.gpu_driven_enabled;
        settings.gpu_driven_enabled = !driven;
        CHECK(te.capture(result) && result.meanAbsDifference(reference) < .0001f);
        settings.gpu_driven_enabled = driven;
        pg.findNode(unlit)->scene_layers = SceneOpaque;
        CHECK(te.capture(result) && result.meanAbsDifference(reference) < .00001f);
        CHECK_EQ(render.stats().draw_calls, draws);
        pg.findNode(lit)->scene_layers = SceneOpaque;
        CHECK(te.capture(result) && result.meanAbsDifference(reference) > .0001f);
        CHECK_EQ(render.stats().draw_calls + 2, draws);
    }

    mat->transmission = 0.f;
    pg.loadPreset(PipelinePreset::MaterialGlow);
    CHECK(te.capture(reference) && reference.averageLuminance() > .05f);
    CHECK(std::string(render.stats().effective_pipeline) == "visual_graph");
    for (auto &n : pg.nodes()) if (n.kind == GraphNodeKind::Bloom) n.params.z = 0.f;
    CHECK(te.capture(result) && result.meanAbsDifference(reference) > .0001f);
}
