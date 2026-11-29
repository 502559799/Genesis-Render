/*
 * FrameGraph tests:
 *   - graph-managed raster passes really clear / store / read back on RHI
 *   - compile-time culling of unused passes
 *   - lifetime-driven transient texture aliasing (resource pooling)
 *   - dynamic rebuild (pass toggles) across frames
 *
 * These run per available GPU backend through TestEngine (GL / Vulkan;
 * Metal on macOS).
 */
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"
#include "framegraph/framegraph.h"

#include <vector>

using namespace Genesis;
using namespace gpu_test;

namespace
{
    // Records `fg` into a one-shot command buffer, submits and waits.
    void runGraphOnce(RHI::RHIDevice *device, FrameGraph::FrameGraph &fg)
    {
        RHI::RHICommandBuffer *cb = device->createCommandBuffer(RHI::CommandBufferUsage::OneTimeSubmit);
        cb->begin(RHI::CommandBufferUsage::OneTimeSubmit);
        fg.execute(cb);
        cb->end();
        device->submitAndWait(cb);
        device->destroyCommandBuffer(cb);
    }

    bool readback(RHI::RHIDevice *device, RHI::RHITexture *tex, uint32_t w, uint32_t h,
                  std::vector<uint8_t> &out)
    {
        out.assign((size_t)w * h * 4, 0);
        RHI::RHICommandBuffer *rb = device->createCommandBuffer(RHI::CommandBufferUsage::OneTimeSubmit);
        bool ok = rb->readImagePixels(tex, 0, 0, out.data(), (uint32_t)out.size());
        device->destroyCommandBuffer(rb);
        return ok;
    }

    bool nearPixel(const std::vector<uint8_t> &px, uint32_t w, uint32_t x, uint32_t y,
                   int r, int g, int b, int a = 255, int tol = 3)
    {
        const size_t i = ((size_t)y * w + x) * 4;
        return std::abs((int)px[i + 0] - r) <= tol && std::abs((int)px[i + 1] - g) <= tol &&
               std::abs((int)px[i + 2] - b) <= tol && std::abs((int)px[i + 3] - a) <= tol;
    }
} // namespace

TEST_GPU(framegraph, raster_clear_pass_reads_back_exact_colour)
{
    if (!g_available) return;
    TestEngine te;
    if (!te.init(64, 64)) return;
    RHI::RHIDevice *device = te.engine.render().device();

    FrameGraph::FrameGraph fg(device);
    fg.setExtent(64, 64);

    FrameGraph::TextureDesc out_desc;
    out_desc.name = "color";
    out_desc.format = RHI::PixelFormat::RGBA8_UNORM;
    out_desc.width = out_desc.height = 64;
    const FrameGraph::ResourceId color = fg.createTexture(out_desc);

    fg.addPass("clear")
        .writeColor(color, 0, RHI::LoadOp::Clear, FrameGraph::ClearColor{0.2f, 0.5f, 0.8f, 1.0f})
        .sideEffect()
        .execute([](const FrameGraph::ExecuteContext &) { /* render pass clear does the work */ });

    CHECK(fg.compile());
    CHECK_EQ(fg.compiledPassCount(), 1u);
    CHECK(fg.texture(color) != nullptr);

    runGraphOnce(device, fg);

    std::vector<uint8_t> px;
    CHECK(readback(device, fg.texture(color), 64, 64, px));
    CHECK(px.size() == 64u * 64u * 4u);
    // 0.2*255=51, 0.5*255=127.5, 0.8*255=204
    CHECK_MSG(nearPixel(px, 64, 32, 32, 51, 128, 204), "graph clear colour stored and read back");
    CHECK_MSG(nearPixel(px, 64, 2, 2, 51, 128, 204), "corner matches clear colour");
}

TEST_GPU(framegraph, unused_pass_is_culled_and_its_resource_not_realized)
{
    if (!g_available) return;
    TestEngine te;
    if (!te.init(32, 32)) return;
    RHI::RHIDevice *device = te.engine.render().device();

    FrameGraph::FrameGraph fg(device);
    fg.setExtent(32, 32);

    FrameGraph::TextureDesc d;
    d.format = RHI::PixelFormat::RGBA8_UNORM;
    d.width = d.height = 32;
    const FrameGraph::ResourceId orphan_tex = fg.createTexture(d);
    const FrameGraph::ResourceId shown_tex = fg.createTexture(d);

    // This pass writes a texture nobody reads: it must be culled.
    fg.addPass("orphan").writeColor(orphan_tex).execute([](const FrameGraph::ExecuteContext &) {});
    // The only retained root.
    fg.addPass("present")
        .writeColor(shown_tex, 0, RHI::LoadOp::Clear, FrameGraph::ClearColor{0.1f, 0.9f, 0.2f, 1})
        .sideEffect()
        .execute([](const FrameGraph::ExecuteContext &) {});

    CHECK(fg.compile());

    const auto &passes = fg.passInfos();
    CHECK_EQ(passes.size(), 2u);
    bool orphan_culled = false, present_live = false;
    for (const auto &p : passes)
    {
        if (p.name == "orphan") orphan_culled = p.culled;
        if (p.name == "present") present_live = !p.culled && p.execution_order == 0;
    }
    CHECK(orphan_culled);
    CHECK(present_live);

    const auto &resources = fg.resourceInfos();
    bool orphan_unrealized = false;
    for (const auto &r : resources)
        if (r.id == orphan_tex) orphan_unrealized = (r.texture == nullptr && r.first_pass < 0);
    CHECK(orphan_unrealized);
    CHECK(fg.texture(shown_tex) != nullptr);

    runGraphOnce(device, fg);
    std::vector<uint8_t> px;
    CHECK(readback(device, fg.texture(shown_tex), 32, 32, px));
    CHECK(nearPixel(px, 32, 16, 16, 26, 230, 51, 255, 4));
}

TEST_GPU(framegraph, disjoint_lifetime_resources_share_pool_slots)
{
    if (!g_available) return;
    TestEngine te;
    if (!te.init(16, 16)) return;
    RHI::RHIDevice *device = te.engine.render().device();

    FrameGraph::FrameGraph fg(device);
    fg.setExtent(16, 16);

    FrameGraph::TextureDesc d;
    d.format = RHI::PixelFormat::RGBA8_UNORM;
    d.width = d.height = 16;

    // Chain A: a -> b -> side-effect read.
    const auto a = fg.createTexture(d);
    const auto b = fg.createTexture(d);
    fg.addPass("A0").writeColor(a).execute([](auto &) {});
    fg.addPass("A1").read(a).writeColor(b).execute([](auto &) {});
    fg.addPass("A2").read(b).sideEffect().execute([](auto &) {});
    // Chain C (declared after): c -> d -> side-effect read.  Its lifetime is
    // disjoint from chain A, so matching resources may alias.
    const auto c = fg.createTexture(d);
    const auto e = fg.createTexture(d);
    fg.addPass("C0").writeColor(c).execute([](auto &) {});
    fg.addPass("C1").read(c).writeColor(e).execute([](auto &) {});
    fg.addPass("C2").read(e).sideEffect().execute([](auto &) {});

    CHECK(fg.compile());

    auto slotOf = [&](FrameGraph::ResourceId id) -> uint32_t
    {
        for (const auto &r : fg.resourceInfos())
            if (r.id == id) return r.pool_slot;
        return 0xFFFFFFFFu;
    };
    const uint32_t sa = slotOf(a), sb = slotOf(b), sc = slotOf(c), se = slotOf(e);
    CHECK(sa != 0xFFFFFFFFu);
    CHECK_EQ(sa, sc); // first-in-chain lifetimes do not overlap
    CHECK_EQ(sb, se); // second-in-chain lifetimes do not overlap
    CHECK(sa != sb);  // producer/consumer overlap -> cannot alias
    CHECK(fg.pooledAllocationCount() >= 2u);
    CHECK(fg.compiledPassCount() == 6u);

    // Execute to make sure aliased FB/texture reuse records cleanly.
    runGraphOnce(device, fg);
}

TEST_GPU(framegraph, pingpong_reuse_keeps_declared_producer_edge)
{
    if (!g_available) return;
    TestEngine te;
    if (!te.init(32, 32)) return;
    RHI::RHIDevice *device = te.engine.render().device();

    FrameGraph::FrameGraph fg(device);
    fg.setExtent(32, 32);
    FrameGraph::TextureDesc d;
    d.format = RHI::PixelFormat::RGBA8_UNORM;
    d.width = d.height = 32;
    const auto a = fg.createTexture(d);
    const auto bright = fg.createTexture(d);
    const auto tmp = fg.createTexture(d);
    const auto ao = fg.createTexture(d);
    const auto bloom = fg.createTexture(d);

    // Chain 1 (SSAO blur): a -> tmp -> ao
    fg.addPass("ssao").read(a).write(tmp,FrameGraph::Access::ColorWrite).execute([](auto &) {});
    fg.addPass("ssao_v").read(tmp).write(ao,FrameGraph::Access::ColorWrite).execute([](auto &) {});
    // Chain 2 (bloom blur) reuses the same tmp after chain 1 is done:
    // bright -> tmp -> bloom.  The later writer must not retarget the
    // already-declared ssao_v <- ssao edge during reverse culling.
    fg.addPass("bright").write(bright,FrameGraph::Access::ColorWrite).execute([](auto &) {});
    fg.addPass("bloom_h").read(bright).write(tmp,FrameGraph::Access::ColorWrite).execute([](auto &) {});
    fg.addPass("bloom_v").read(tmp).write(bloom,FrameGraph::Access::ColorWrite).execute([](auto &) {});
    fg.addPass("composite").read(ao).read(bloom).sideEffect().execute([](auto &) {});

    CHECK(fg.compile());
    const auto &infos = fg.passInfos();
    auto orderOf = [&](const char *name) -> int
    {
        for (const auto &p : infos)
            if (p.name == name) return p.execution_order;
        return -99;
    };
    for (const auto &p : infos)
        CHECK_MSG(!p.culled, (std::string("pass should be live: ") + p.name).c_str());
    CHECK(orderOf("ssao") >= 0 && orderOf("ssao") < orderOf("ssao_v"));
    CHECK(orderOf("bloom_h") >= 0 && orderOf("bloom_h") < orderOf("bloom_v"));
    runGraphOnce(device, fg);
}

TEST_GPU(framegraph_engine, dynamic_pipeline_captures_and_rebuilds)
{
    if (!g_available) return;
    TestEngine te;
    if (!te.init(160, 100)) return;
    if (!te.ok) return;
    te.addCamera(Math::Vec3(0.0f, 1.5f, 5.0f), Math::Vec3(0.0f, 0.8f, 0.0f));
    te.addDirectionalLight(Math::Vec3(-0.4f, -1.0f, -0.3f), Math::Color(1.0f, 0.96f, 0.9f), 3.5f);

    Render::RenderSystem &rs = te.engine.render();

    Image legacy;
    CHECK(te.capture(legacy));
    CHECK(legacy.valid());

    // FrameGraph executor with only the scene + composite passes.
    Render::RenderSettings &s = rs.settings();
    s.framegraph = true;
    s.fg_ssao = false;
    s.fg_bloom = false;
    s.fg_shadows = false;
    s.shadows_enabled = false;
    Image minimal;
    CHECK(te.capture(minimal));
    CHECK(minimal.valid());
    CHECK(rs.frameGraph() != nullptr);
    const uint32_t minimal_passes = rs.frameGraph() ? rs.frameGraph()->compiledPassCount() : 0;
    CHECK(minimal_passes >= 2u);
    CHECK_MSG(minimal.averageLuminance() > 0.02f, "framegraph scene+composite produces a visible image");

    // Enabling every module dynamically adds passes on the next compile.
    s.fg_ssao = true;
    s.fg_bloom = true;
    s.fg_shadows = true;
    s.shadows_enabled = true;
    Image full;
    CHECK(te.capture(full));
    CHECK(full.valid());
    const uint32_t full_passes = rs.frameGraph() ? rs.frameGraph()->compiledPassCount() : 0;
    CHECK_MSG(full_passes > minimal_passes, "SSAO/Bloom/Shadow add framegraph passes");
    // Shadow map target was created and the graph exposes pooled/external resources.
    CHECK(rs.shadowMapTexture() != nullptr);

    // Disabling modules shrinks the graph again (dynamic culling/rebuild).
    s.fg_ssao = false;
    s.fg_bloom = false;
    s.fg_shadows = false;
    s.shadows_enabled = false;
    Image back;
    CHECK(te.capture(back));
    const uint32_t reduced_passes = rs.frameGraph() ? rs.frameGraph()->compiledPassCount() : 0;
    CHECK(reduced_passes < full_passes);
    CHECK(back.valid());
}

TEST_GPU(framegraph, dynamic_recompile_adds_and_removes_passes)
{
    if (!g_available) return;
    TestEngine te;
    if (!te.init(32, 32)) return;
    RHI::RHIDevice *device = te.engine.render().device();

    FrameGraph::FrameGraph fg(device);
    fg.setExtent(32, 32);

    auto build = [&](bool with_extra)
    {
        fg.reset();
        FrameGraph::TextureDesc d;
        d.format = RHI::PixelFormat::RGBA8_UNORM;
        d.width = d.height = 32;
        const auto scene = fg.createTexture(d);
        fg.addPass("scene")
            .writeColor(scene, 0, RHI::LoadOp::Clear, FrameGraph::ClearColor{0.3f, 0.3f, 0.3f, 1})
            .execute([](auto &) {});
        FrameGraph::ResourceId final_tex = scene;
        if (with_extra)
        {
            const auto fx = fg.createTexture(d);
            fg.addPass("extra").read(scene).writeColor(fx).execute([](auto &) {});
            final_tex = fx;
        }
        fg.addPass("present").read(final_tex).sideEffect().execute([](auto &) {});
        CHECK(fg.compile());
        runGraphOnce(device, fg);
        return fg.compiledPassCount();
    };

    CHECK(build(false) == 2u);
    CHECK(build(true) == 3u);
    CHECK(build(false) == 2u); // back to a smaller graph, pool stays valid
    fg.releaseGPU();
}
