/*
 * Standalone editor rendering contract, exercised without linking the editor UI.
 */
#include "test_gpu_utils.hpp"
#include "renderer/render_system.hpp"

using namespace Genesis;
using namespace gpu_test;

namespace
{
    struct EditorView
    {
        TestEngine te;
        Render::RenderTexturePtr hdr, display;
        Render::CommandBufferPtr commands;
        uint32_t composites = 0;

        bool init()
        {
            if (!te.init(192, 128)) return false;
            auto &rs = te.engine.render();
            auto &s = rs.settings();
            s.framegraph = s.use_pipeline_graph = s.show_skybox = s.shadows_enabled = false;
            s.shadow_map_size = 512;
            rs.setSuppressPresentOverlays(true);
            rs.setPostPresentCallback([](RHI::RHICommandBuffer *, const Render::TargetRef &, void *user) {
                ++*static_cast<uint32_t *>(user);
            }, &composites);

            // No overlap between either camera's frustum or shadow volume.
            te.addCamera({96, 1, 5}, {96, 1, 0});
            MaterialData red;
            red.name = "main";
            red.base_color_factor = red.emissive_factor = Math::Color::red();
            te.addMesh(Procedural::wrapMesh(Procedural::makeBox(2, 2, 2), red, "main"), {96, 1, 0}, 1, "main");
            hdr = rs.createRenderTexture("editor.hdr", 160, 120, true, true);
            display = rs.createRenderTexture("editor.display", 160, 120, false, false);
            CHECK(hdr && display);
            if (!hdr || !display) return false;
            commands = std::make_shared<Render::CommandBuffer>("editor view");
            commands->setRenderTarget(hdr);
            commands->clearRenderTarget(true, Math::Color::black(), true);
            commands->setViewProjection(Math::Mat4::lookAt({32, 4, 6}, {32, 1, 0}, {0, 1, 0}),
                Math::Mat4::perspective(Math::toRadians(50), 4.0f / 3, 0.05f, 200,
                                        te.engine.device()->info().clip_depth_zero_to_one));
            commands->drawScene();
            commands->blit(Render::RenderTargetId::of(hdr), Render::RenderTargetId::of(display),
                           Render::PostEffect::None, Math::Vec4(1), Math::Color::white(), true);
            rs.setEditorViewCommands(commands);
            return true;
        }

        Render::RenderStats tick(bool allow_skip = true)
        {
            auto &rs = te.engine.render();
            rs.setEditorViewportOutput(display, allow_skip);
            const auto previous = composites;
            CHECK(te.engine.tick());
            CHECK_EQ(composites, previous + 1);
            return rs.stats();
        }

        Image read(const Render::RenderTexturePtr &rt)
        {
            auto *device = te.engine.device();
            device->waitIdle();
            Image image;
            image.width = rt->width();
            image.height = rt->height();
            image.rgba.resize(size_t(image.width) * image.height * 4);
            auto *cmd = device->createCommandBuffer(RHI::CommandBufferUsage::OneTimeSubmit);
            CHECK(cmd != nullptr);
            if (cmd)
            {
                CHECK(cmd->readImagePixels(rt->color(), 0, 0, image.rgba.data(), uint32_t(image.rgba.size())));
                device->destroyCommandBuffer(cmd);
            }
            return image;
        }
    };

    bool redCenter(const Image &image)
    {
        if (!image.valid()) return false;
        uint8_t r, g, b, a;
        image.at(image.width / 2, image.height / 2, r, g, b, a);
        return r > 170 && g < 40 && b < 40;
    }
}

TEST_GPU(editor_render_path, independent_camera_shadows_sprites_and_stats)
{
    EditorView view;
    if (!view.init()) return;
    auto &te = view.te;
    auto &rs = te.engine.render();
    te.addDirectionalLight({-0.9f, -1, -0.35f}, Math::Color::white(), 3.0f);
    MaterialData matte;
    matte.name = "matte";
    matte.metallic_factor = 0;
    te.addMesh(Procedural::wrapMesh(Procedural::makePlane(10, 10), matte, "floor"), {32, 0, 0}, 1, "floor");
    te.addMesh(Procedural::wrapMesh(Procedural::makeBox(1.5f, 2, 1.5f), matte, "box"), {32, 1, 0}, 1, "box");
    rs.settings().shadows_enabled = true;
    const auto fast = view.tick();
    const Image shadowed = view.read(view.display);
    CHECK(fast.editor_skipped_main);
    CHECK_EQ(fast.command_buffers, 1u);
    CHECK_EQ(fast.commands, view.commands->size());
    CHECK_EQ(fast.opaque_items, 2u);
    CHECK_EQ(fast.culled_items, 1u);
    CHECK_EQ(fast.active_lights, 1u);
    CHECK_EQ(fast.passes, 4u); // editor shadow, scene, resolve, host UI
    CHECK(fast.triangles > 0 && fast.uniform_bytes > 0);
    CHECK_NEAR(rs.camera().position.x, 96, 0.001);
    CHECK(shadowed.averageLuminance() > 0.05f);

    const auto legacy = view.tick(false);
    CHECK(!legacy.editor_skipped_main);
    CHECK_EQ(legacy.opaque_items, 1u);
    CHECK(legacy.draw_calls > fast.draw_calls && legacy.passes > fast.passes);
    CHECK(view.read(view.display).maxAbsDifference(shadowed) < 0.005f);
    rs.settings().shadows_enabled = false;
    const auto unshadowed = view.tick();
    CHECK(unshadowed.editor_skipped_main);
    CHECK_EQ(unshadowed.passes + 1, fast.passes);
    const Image lit = view.read(view.display);
    CHECK(lit.averageLuminance() > shadowed.averageLuminance() + 0.001f);

    auto &world = te.engine.world();
    const auto sprite = world.createEntity("blue sprite");
    world.addComponent<ECS::TransformComponent>(sprite).setPosition({32, 1, 0});
    const auto &white = rs.scene().textures().white();
    rs.submitWorldSprite({sprite, white.texture, white.sampler, {1, 1}, {0, 0, 1, 1}, Math::Color::blue(), true, false});
    const auto with_sprite = view.tick();
    CHECK(with_sprite.editor_skipped_main && with_sprite.batched_quads == 1);
    uint8_t r, g, b, a;
    view.read(view.display).at(80, 60, r, g, b, a);
    CHECK(b > 170 && r < 40 && g < 40);
    CHECK_EQ(view.tick().batched_quads, 0u);
    CHECK(view.read(view.display).maxAbsDifference(lit) < 0.005f);
}

TEST_GPU(editor_render_path, required_main_and_offscreen_work_is_preserved)
{
    EditorView view;
    if (!view.init()) return;
    auto &rs = view.te.engine.render();
    auto &s = rs.settings();
    auto rt = rs.createRenderTexture("consumer", 80, 60, false, false);
    CHECK(rt);
    if (!rt) return;
    CHECK(view.tick().editor_skipped_main);
    CHECK(view.te.engine.tick()); // persistent commands alone are not permission to skip
    CHECK(!rs.stats().editor_skipped_main);
    rs.setEditorViewportOutput(view.display, true);
    Image captured;
    CHECK(view.te.capture(captured));
    CHECK(!rs.stats().editor_skipped_main && redCenter(captured));

    auto prepare = std::make_shared<Render::CommandBuffer>("prepare RT");
    prepare->setRenderTarget(rt);
    prepare->clearRenderTarget(true, Math::Color::green(), false);
    rs.addCommandBuffer(Render::CameraEvent::BeforeScene, prepare);
    CHECK(!view.tick().editor_skipped_main);
    CHECK(view.read(rt).averageChannel(1) > 0.95f);
    rs.removeCommandBuffer(Render::CameraEvent::BeforeScene, prepare);
    auto once = std::make_shared<Render::CommandBuffer>("consume camera");
    once->blit(Render::RenderTargetId::camera(), Render::RenderTargetId::of(rt));
    rs.executeCommandBuffer(once);
    CHECK(!view.tick().editor_skipped_main);
    CHECK(redCenter(view.read(rt)));
    CHECK(view.tick().editor_skipped_main);
    auto &immediate = rs.immediate(Render::CameraEvent::BeforePost);
    immediate.setRenderTarget(rt);
    immediate.clearRenderTarget(true, Math::Color::blue(), false);
    CHECK(!view.tick().editor_skipped_main);
    CHECK(view.read(rt).averageChannel(2) > 0.95f);

    auto retained_camera = rs.hdrTarget();
    CHECK(!view.tick().editor_skipped_main);
    retained_camera.reset();
    rs.setGameViewTarget(rt);
    CHECK(!view.tick().editor_skipped_main);
    CHECK(redCenter(view.read(rt)));
    rs.setGameViewTarget({});
    rs.inspectPasses(true);
    CHECK(!view.tick().editor_skipped_main && !rs.passPreviews().empty());
    rs.inspectPasses(false);
    s.framegraph = true;
    CHECK(!view.tick().editor_skipped_main && rs.frameGraph() && rs.frameGraph()->compiledPassCount() > 0);
    s.framegraph = false;
    s.use_pipeline_graph = true;
    rs.pipelineGraph().loadPreset(Render::PipelinePreset::RetroCyberCrt);
    CHECK(!view.tick().editor_skipped_main && rs.pipelineGraph().lastPeakTransientTargets() > 0);
    s.use_pipeline_graph = false;
    s.pipeline_mode = Render::PipelineMode::Custom;
    rs.addCustomCommandBuffer(prepare);
    CHECK(!view.tick().editor_skipped_main);
    CHECK(view.read(rt).averageChannel(1) > 0.95f);
    rs.removeCustomCommandBuffer(prepare);
    s.pipeline_mode = Render::PipelineMode::Forward;
    CHECK(view.tick().editor_skipped_main);
    view.commands->clear();
    CHECK(!view.tick().editor_skipped_main);
    const auto before_canvas = view.composites;
    rs.setEditorCanvasOnly();
    CHECK(view.te.engine.tick() && rs.stats().editor_skipped_main);
    CHECK(view.composites == before_canvas + 1);
    CHECK(view.te.engine.tick() && !rs.stats().editor_skipped_main);
    rs.setEditorCanvasOnly();
    rs.addCommandBuffer(Render::CameraEvent::BeforeScene, prepare);
    CHECK(view.te.engine.tick() && !rs.stats().editor_skipped_main);
    CHECK(view.read(rt).averageChannel(1) > 0.95f);
    rs.removeCommandBuffer(Render::CameraEvent::BeforeScene, prepare);
    rs.setEditorCanvasOnly();
    CHECK(view.te.capture(captured) && !rs.stats().editor_skipped_main && redCenter(captured));
}
