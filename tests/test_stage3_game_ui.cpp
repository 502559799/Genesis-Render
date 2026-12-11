/*
 * Genesis Render - Stage 3 (Phase 2A) GameUI 4-backend interaction & parity tests
 */
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"

#include "engine/engine.hpp"
#include "game/game_ui.hpp"

#include <map>
#include <string>

using namespace Genesis;

TEST_GPU(stage3_game_ui, interactive_widgets_and_four_backend_parity)
{
    Engine engine;
    EngineConfig cfg;
    cfg.app_name = "genesis-stage3-ui";
    cfg.asset_dir = GENESIS_ASSET_DIR;
    cfg.width = 240;
    cfg.height = 160;
    cfg.backend = gpu_test::g_backend;
    cfg.headless = true;
    cfg.enable_ui = false;
    cfg.enable_script = true;
    cfg.vsync = false;
    cfg.fixed_delta_time = 1.0f / 60.0f;
    if (ResourceIO::fileExists(gpu_test::assetPath("fonts/DejaVuSans.ttf")))
        cfg.sdf_font_path = gpu_test::assetPath("fonts/DejaVuSans.ttf");
    if (!engine.initialize(cfg))
    {
        CHECK_MSG(false, "GPU engine initialization must succeed");
        return;
    }

    ECS::World &world = engine.world();
    engine.render().settings().show_skybox = false;
    engine.render().settings().sky_tint = Math::Color(0.02f, 0.03f, 0.06f, 1.0f);
    engine.render().settings().ground_tint = Math::Color(0.02f, 0.03f, 0.06f, 1.0f);

    ECS::Entity cam = world.createEntity("camera");
    world.addComponent<ECS::TransformComponent>(cam);
    world.addComponent<ECS::CameraComponent>(cam);

    ECS::Entity ui_ent = world.createEntity("UIController");
    world.addComponent<ECS::TransformComponent>(ui_ent);
    world.addComponent<ECS::TagComponent>(ui_ent, ECS::TagComponent{"IDLE", 0});
    {
        ECS::ScriptComponent sc;
        sc.language = ECS::ScriptLanguage::Lua;
        sc.asset_root = GENESIS_ASSET_DIR;
        sc.inline_code =
            "local clicks = 0\n"
            "function tick(dt, id)\n"
            "    game_ui:begin()\n"
            "    game_ui:panel(12, 12, 216, 136)\n"
            "    game_ui:label('HUD', 24, 20, 18, color(1, 0.92, 0.4, 1))\n"
            "    game_ui:progressBar(24, 48, 132, 16, 0.65)\n"
            "    game_ui:image('textures/checker_albedo.png', 170, 24, 44, 44)\n"
            "    if game_ui:button('play_btn', 'Start', 24, 84, 120, 42) then\n"
            "        clicks = clicks + 1\n"
            "        entity(id).Tag.tag = 'CLICKED_' .. tostring(clicks)\n"
            "    end\n"
            "end\n";
        world.addComponent<ECS::ScriptComponent>(ui_ent, sc);
    }

    // Frame 1: render resting UI state & capture for cross-backend parity
    CHECK(engine.tick());
    CHECK_EQ(engine.collectScriptErrors().size(), (size_t)0);
    CHECK(engine.gameUI().widgetCount() >= 4u);
    const std::string wjson = engine.gameUI().widgetsJson();
    CHECK(wjson.find("\"play_btn\"") != std::string::npos);
    CHECK(wjson.find("\"Start\"") != std::string::npos);

    gpu_test::Image img;
    CHECK(engine.captureFrame(img.rgba, img.width, img.height));
    CHECK(img.valid());
    CHECK(img.averageLuminance() > 0.05f);

    static std::map<RHI::BackendType, gpu_test::Image> s_ui_captures;
    s_ui_captures[gpu_test::g_backend] = img;
    for (const auto &kv : s_ui_captures)
    {
        if (kv.first == gpu_test::g_backend) continue;
        const float mean_diff = img.meanAbsDifference(kv.second);
        const float max_diff = img.maxAbsDifference(kv.second);
        GEN_LOG_INFO("[stage3_ui_parity] %s vs %s: mean_diff=%.5f max_diff=%.5f",
                     RHI::backendTypeName(gpu_test::g_backend),
                     RHI::backendTypeName(kv.first), mean_diff, max_diff);
        CHECK(mean_diff <= 0.002f);
        CHECK(max_diff <= 0.02f);
    }

    // Frame 2: synthetic mouse click inside 'play_btn' [24..144, 84..126]
    engine.input().injectMouseMove(80.0f, 105.0f);
    engine.input().injectMouseButton(0, true, 80.0f, 105.0f);
    CHECK(engine.tick());
    CHECK(engine.gameUI().hoveredAny());
    CHECK_EQ(engine.gameUI().clickedId(), std::string("play_btn"));
    const ECS::TagComponent *tag = world.getComponent<ECS::TagComponent>(ui_ent);
    CHECK(tag != nullptr);
    if (tag) CHECK_EQ(tag->tag, std::string("CLICKED_1"));

    // Frame 3: release mouse button (must not double-fire click)
    engine.input().injectMouseButton(0, false, 80.0f, 105.0f);
    CHECK(engine.tick());
    CHECK(engine.gameUI().clickedId().empty());
    if (tag) CHECK_EQ(tag->tag, std::string("CLICKED_1"));

    engine.shutdown();
}

TEST_GPU(stage3_game_ui, game_preview_execute_event_and_override)
{
    Engine engine;
    EngineConfig cfg;
    cfg.app_name = "stage3_preview_test";
    cfg.backend = gpu_test::g_backend;
    cfg.width = 240;
    cfg.height = 180;
    cfg.headless = true;
    cfg.enable_ui = false;
    cfg.enable_audio = false;
    cfg.enable_script = true;
    cfg.asset_dir = GENESIS_ASSET_DIR;
    cfg.vsync = false;
    cfg.fixed_delta_time = 1.0f / 60.0f;
    if (ResourceIO::fileExists(gpu_test::assetPath("fonts/DejaVuSans.ttf")))
        cfg.sdf_font_path = gpu_test::assetPath("fonts/DejaVuSans.ttf");
    CHECK(engine.initialize(cfg));

    auto &world = engine.world();
    auto ldr_rt = engine.render().createRenderTexture("preview_test.ldr", 160, 120, false, false);
    CHECK(ldr_rt && ldr_rt->valid());

    // Mimic Editor Game Tab: logical viewport = 160x120, suppress present overlays,
    // and composite AfterPost + Overlay onto ldr_rt via BeforeScene ExecuteEvent.
    engine.render().setLogicalViewportSize(160, 120);
    engine.render().setSuppressPresentOverlays(true);
    auto before_cb = std::make_shared<Render::CommandBuffer>("preview_test.before");
    before_cb->setRenderTarget(ldr_rt);
    before_cb->clearRenderTarget(true, Math::Color(0.05f, 0.08f, 0.14f, 1.0f), false);
    before_cb->executeEvent(Render::CameraEvent::AfterPost, Render::RenderTargetId::of(ldr_rt));
    before_cb->executeEvent(Render::CameraEvent::Overlay, Render::RenderTargetId::of(ldr_rt));
    engine.render().addCommandBuffer(Render::CameraEvent::BeforeScene, before_cb);

    // Blit ldr_rt to backbuffer in a Custom-style final check or BeforePost -> present
    auto show_cb = std::make_shared<Render::CommandBuffer>("preview_test.show");
    show_cb->blit(Render::RenderTargetId::of(ldr_rt), Render::RenderTargetId::camera(),
                  Render::PostEffect::None, Math::Vec4(1, 1, 0, 0), Math::Color::white(), false);
    engine.render().addCommandBuffer(Render::CameraEvent::BeforePost, show_cb);

    ECS::Entity ent = world.createEntity("PreviewScript");
    world.addComponent<ECS::TagComponent>(ent, ECS::TagComponent{"INIT", 0});
    {
        ECS::ScriptComponent sc;
        sc.language = ECS::ScriptLanguage::Lua;
        sc.asset_root = GENESIS_ASSET_DIR;
        sc.inline_code =
            "local cb = nil\n"
            "function start(id)\n"
            "    cb = CommandBuffer.new('preview_2d')\n"
            "    renderer:addCommandBuffer('after_post', cb)\n"
            "end\n"
            "function tick(dt, id)\n"
            "    local w, h = renderer.width, renderer.height\n"
            "    cb:clear()\n"
            "    cb:drawRect(8, 8, w - 16, h - 16, color(0.12, 0.42, 0.86, 1.0))\n"
            "    game_ui:begin()\n"
            "    if game_ui:button('go', 'GO', 20, 40, 80, 40) then\n"
            "        local m = input.mouse\n"
            "        local clicked = input:mousePressed(0) and (not input.ui_wants_mouse)\n"
            "        entity(id).Tag.tag = string.format('HIT_%dx%d_M%d_%d_%s', w, h, math.floor(m.x + 0.5), math.floor(m.y + 0.5), clicked and 'OK' or 'NO')\n"
            "    end\n"
            "end\n";
        world.addComponent<ECS::ScriptComponent>(ent, sc);
    }

    // Simulate ImGui capturing mouse globally, while Editor Game Tab forwards local viewport coords
    engine.input().ui_wants_mouse = true;
    engine.input().injectMouseMove(360.0f, 160.0f);
    engine.input().injectMouseButton(0, true, 360.0f, 160.0f);
    engine.input().setViewportMouseMap(true, true, Math::Vec2(300.0f, 100.0f), Math::Vec2(1.0f, 1.0f));
    engine.gameUI().setViewportInputOverride(true, Math::Vec2(60.0f, 60.0f), true, true);

    CHECK(engine.tick());
    CHECK_EQ(engine.collectScriptErrors().size(), (size_t)0);
    const ECS::TagComponent *tag = world.getComponent<ECS::TagComponent>(ent);
    CHECK(tag != nullptr);
    if (tag) CHECK_EQ(tag->tag, std::string("HIT_160x120_M60_60_OK"));

    // Verify clicks outside the hovered viewport are suppressed
    engine.input().setViewportMouseMap(true, false, Math::Vec2(300.0f, 100.0f), Math::Vec2(1.0f, 1.0f));
    CHECK(!engine.input().gameplayMousePressed(0));
    CHECK(!engine.input().viewportMouseHovered());

    gpu_test::Image img;
    CHECK(engine.captureFrame(img.rgba, img.width, img.height));
    CHECK(img.valid());
    CHECK(img.averageLuminance() > 0.08f);

    static std::map<RHI::BackendType, gpu_test::Image> s_preview_captures;
    s_preview_captures[gpu_test::g_backend] = img;
    for (const auto &kv : s_preview_captures)
    {
        if (kv.first == gpu_test::g_backend) continue;
        const float mean_diff = img.meanAbsDifference(kv.second);
        const float max_diff = img.maxAbsDifference(kv.second);
        GEN_LOG_INFO("[stage3_preview_parity] %s vs %s: mean_diff=%.5f max_diff=%.5f",
                     RHI::backendTypeName(gpu_test::g_backend),
                     RHI::backendTypeName(kv.first), mean_diff, max_diff);
        CHECK(mean_diff <= 0.002f);
        CHECK(max_diff <= 0.02f);
    }

    engine.gameUI().clearViewportInputOverride();
    engine.input().clearViewportMouseMap();
    engine.render().setLogicalViewportSize(0, 0);
    engine.render().setSuppressPresentOverlays(false);
    engine.shutdown();
}
