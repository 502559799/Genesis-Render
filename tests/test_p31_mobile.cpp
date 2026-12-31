#include "test_framework.hpp"
#include "test_gpu_utils.hpp"
#include "game/game_ui.hpp"
#include "platform_layer/input_system.hpp"
#include "platform_layer/mobile_viewport.hpp"
#include "reflection/engine_bindings.hpp"
#include "rhi/vulkan/vk_upload.hpp"
#include "rhi/vulkan/vk_surface_extent.hpp"
#include "scene/scene_loader.hpp"
#include "script/script_system.hpp"

using Genesis::Platform::MobileViewport;

TEST(p31_mobile, android_surface_settles_to_fullscreen_after_reattach)
{
    using namespace Genesis::RHI;
    unsigned queries = 0, resizes = 0;
    uint32_t width = 2168, height = 978;
    for (uint64_t frame = 0; frame < 300; ++frame)
    {
        if (!checkAndroidSurfaceExtent(frame)) continue;
        ++queries;
        const uint32_t w = frame < 8 ? 2168 : 2400;
        const uint32_t h = frame < 8 ? 978 : 1080;
        if (!surfaceExtentChanged(w, h, width, height)) continue;
        width = w;
        height = h;
        ++resizes;
    }
    CHECK(queries == 4 && resizes == 1 && width == 2400 && height == 1080);
    CHECK(!surfaceExtentChanged(0, 1080, width, height));
    CHECK(!surfaceExtentChanged(UINT32_MAX, UINT32_MAX, width, height));
    CHECK(surfaceExtentChanged(2400, 978, width, height));
    CHECK(surfaceExtentChanged(2168, 1080, width, height));
}

TEST(p31_mobile, reference_canvas_and_drawable_are_independent)
{
    auto hd = MobileViewport::fit(1920, 1080);
    CHECK_EQ(hd.width, 960u);
    CHECK_EQ(hd.height, 540u);
    auto wide = MobileViewport::fit(2556, 1179);
    CHECK_EQ(wide.width, 1171u);
    CHECK_EQ(wide.height, 540u);
    auto tablet = MobileViewport::fit(2048, 1536);
    CHECK_EQ(tablet.width, 960u);
    CHECK_EQ(tablet.height, 720u);
    CHECK_EQ(MobileViewport::fit(0, 0).height, 540u);
}

TEST(p31_mobile, primary_tap_and_drag_on_ios_and_android)
{
    auto tap = [](MobileViewport canvas, unsigned w, unsigned h, int x, int y) {
        Genesis::Platform::InputSystem input;
        input.beginFrame();
        SDL_Event event{};
        event.button.which = SDL_TOUCH_MOUSEID;
        event.button.button = SDL_BUTTON_LEFT;
        event.button.x = x;
        event.button.y = y;
        event.type = SDL_MOUSEBUTTONDOWN;
        input.processEvent(canvas.map(event, w, h));
        event.type = SDL_MOUSEBUTTONUP;
        input.processEvent(canvas.map(event, w, h));
        CHECK(input.mousePressed(0) && input.mouseReleased(0) && !input.mouseDown(0));
        CHECK_NEAR(input.mousePosition().x, 188.f, 1.f);
        CHECK_NEAR(input.mousePosition().y, 87.f, 1.f);
        input.beginFrame();
        event = {};
        event.type = SDL_MOUSEMOTION;
        event.motion.x = x + 7;
        event.motion.y = y - 5;
        event.motion.xrel = 7;
        event.motion.yrel = -5;
        auto start = input.mousePosition();
        input.processEvent(canvas.map(event, w, h));
        CHECK_EQ(input.mousePosition().x - start.x, input.mouseDelta().x);
        CHECK_EQ(input.mousePosition().y - start.y, input.mouseDelta().y);
        CHECK(!input.mousePressed(0));
    };
    tap(MobileViewport::fit(2556, 1179), 852, 393, 137, 63);
    tap(MobileViewport::fit(2220, 1080), 2220, 1080, 376, 174);
}

static SDL_Event fingerEvent(Uint32 type, SDL_FingerID id, float x, float y, SDL_TouchID device = 1)
{
    SDL_Event event{};
    event.type = type;
    event.tfinger.touchId = device;
    event.tfinger.fingerId = id;
    event.tfinger.x = x;
    event.tfinger.y = y;
    return event;
}

TEST(p31_mobile, independent_fingers_and_primary_mouse)
{
    Genesis::Platform::InputSystem input;
    const MobileViewport canvas{960, 540};
    input.processEvent(fingerEvent(SDL_FINGERDOWN, 0, .5f, .5f));
    CHECK(input.touches().empty()); // desktop default
    input.setTouchViewport(canvas.width, canvas.height);
    input.beginFrame();
    input.processEvent(fingerEvent(SDL_FINGERDOWN, 42, .5f, .5f, SDL_MOUSE_TOUCHID));
    SDL_Event mouse{};
    mouse.type = SDL_MOUSEBUTTONDOWN;
    mouse.button.which = SDL_TOUCH_MOUSEID;
    mouse.button.button = SDL_BUTTON_LEFT;
    mouse.button.x = 480;
    mouse.button.y = 540;
    input.processEvent(canvas.map(mouse, 1920, 1080));
    input.processEvent(canvas.map(fingerEvent(SDL_FINGERDOWN, 0, .25f, .5f), 1920, 1080));
    input.processEvent(fingerEvent(SDL_FINGERDOWN, 9, .75f, .25f));
    input.processEvent(fingerEvent(SDL_FINGERMOTION, 9, .5f, .5f));
    input.processEvent(fingerEvent(SDL_FINGERUP, 9, .25f, .5f));
    const auto &points = input.touches();
    CHECK_EQ(points.size(), 2u);
    if (points.size() != 2) return;
    CHECK(points[0].down && points[0].pressed && !points[0].moved);
    CHECK(points[0].position == input.mousePosition());
    CHECK(points[1].pressed && points[1].moved && points[1].released && !points[1].down);
    CHECK(points[1].start == Genesis::Math::Vec2(720, 135));
    CHECK(points[1].delta == Genesis::Math::Vec2(-480, 135));
    CHECK(input.mouseDown(0) && input.mousePressed(0) && !input.mouseReleased(0));
    input.beginFrame();
    CHECK_EQ(points.size(), 1u);
    if (points.empty()) return;
    CHECK(!points[0].pressed && points[0].down && points[0].finger_id == 0);
    input.processEvent(fingerEvent(SDL_FINGERMOTION, 0, .5f, .75f));
    input.setTouchViewport(1200, 540);
    CHECK(points[0].start.x == 300 && points[0].position.x == 600 && points[0].delta.x == 300);
    input.beginFrame();
    CHECK(!points[0].moved && points[0].delta == Genesis::Math::Vec2(0));
    input.processEvent(fingerEvent(SDL_FINGERUP, 0, .5f, .75f));
    input.processEvent(fingerEvent(SDL_FINGERDOWN, 0, .75f, .5f));
    CHECK(points.size() == 2 && points[0].released && points[1].pressed && points[1].down);
    CHECK(input.mouseDown(0) && !input.mouseReleased(0)); // only SDL mouse events change this
}

TEST(p31_mobile, cancel_on_focus_loss_and_background)
{
    Genesis::Platform::InputSystem input;
    input.setTouchViewport(960, 540);
    for (auto type : {SDL_WINDOWEVENT, SDL_APP_WILLENTERBACKGROUND, SDL_APP_DIDENTERBACKGROUND})
    {
        input.beginFrame();
        input.processEvent(fingerEvent(SDL_FINGERDOWN, 1, .25f, .5f));
        input.processEvent(fingerEvent(SDL_FINGERDOWN, 1, .75f, .5f, 2));
        input.injectMouseButton(0, true);
        input.flushSyntheticEvents();
        SDL_Event loss{};
        loss.type = type;
        loss.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
        input.processEvent(loss);
        CHECK(!input.mouseDown(0) && !input.mousePressed(0) && input.mouseReleased(0));
        CHECK_EQ(input.touches().size(), 2u);
        for (const auto &p : input.touches())
            CHECK(!p.down && !p.pressed && p.released && p.cancelled);
        input.beginFrame();
        input.processEvent(fingerEvent(SDL_FINGERMOTION, 1, 0, 0));
        input.processEvent(fingerEvent(SDL_FINGERUP, 1, 0, 0));
        CHECK(input.touches().empty());
    }
}

TEST(p31_mobile, logical_safe_area_and_explicit_fallback)
{
    const MobileViewport canvas{1200, 540};
    auto area = canvas.fromInsets(800, 360, 32, 8, 12, 16);
    CHECK(area.available && area.left == 48 && area.top == 12 && area.right == 18 && area.bottom == 24);
    CHECK(area.width == 1134 && area.height == 504);
    CHECK(canvas.fromInsets(2400, 1080, 0, 0, 0, 0).available);
    for (auto fallback : {canvas.safeArea(nullptr), canvas.fromInsets(0, 0, 0, 0, 0, 0),
                          canvas.fromInsets(800, 360, -1, 0, 0, 0), canvas.fromInsets(800, 360, 400, 0, 400, 0)})
    {
        CHECK(!fallback.available && fallback.width == 1200 && fallback.height == 540);
        CHECK(fallback.left == 0 && fallback.top == 0 && fallback.right == 0 && fallback.bottom == 0);
    }
}

TEST(p31_mobile, simultaneous_stick_and_button_with_editor_mouse_preview)
{
    using namespace Genesis;
    Render::RenderSystem render(nullptr);
    Platform::InputSystem input;
    input.setTouchViewport(1000, 500);
    Game::GameUI ui;
    ui.bind(&render, &input, nullptr);
    auto stick = [&] { return ui.joystick("steer", 100, 250, 80); };
    auto boost = [&] { return ui.button("boost", "Boost", 840, 200, 120, 100); };
    input.processEvent(fingerEvent(SDL_FINGERDOWN, 0, .1f, .5f));
    input.processEvent(fingerEvent(SDL_FINGERMOTION, 0, .105f, .5f));
    ui.begin();
    CHECK(stick() == Math::Vec2(0.f));
    input.beginFrame();
    input.processEvent(fingerEvent(SDL_FINGERMOTION, 0, .9f, .5f));
    ui.begin();
    CHECK(stick() == Math::Vec2(1, 0));
    CHECK(!boost()); // the dragging finger cannot trigger a button by crossing it
    CHECK(!ui.buttonDown("boost"));
    input.processEvent(fingerEvent(SDL_FINGERDOWN, 1, .9f, .5f));
    ui.begin();
    CHECK(boost() && ui.buttonDown("boost"));
    input.beginFrame();
    ui.begin();
    CHECK(!ui.buttonDown("boost")); // not drawn this frame
    CHECK(stick() == Math::Vec2(1, 0));
    CHECK(!boost() && ui.buttonDown("boost"));
    input.processEvent(fingerEvent(SDL_FINGERUP, 1, .9f, .5f));
    ui.begin();
    CHECK(!boost() && !ui.buttonDown("boost"));
    input.beginFrame();
    input.processEvent(fingerEvent(SDL_FINGERDOWN, 1, .9f, .5f));
    input.processEvent(fingerEvent(SDL_FINGERUP, 1, .9f, .5f));
    ui.begin();
    CHECK(stick() == Math::Vec2(1, 0));
    CHECK(boost() && !ui.buttonDown("boost")); // quick tap
    input.processEvent(fingerEvent(SDL_FINGERUP, 0, .9f, .5f));
    input.beginFrame();
    ui.begin();
    CHECK(stick() == Math::Vec2(0.f) && !boost());
    ui.setViewportInputOverride(true, {100, 250}, true, true);
    ui.begin();
    CHECK(stick() == Math::Vec2(0.f));
    ui.setViewportInputOverride(true, {100, 50}, true, false);
    ui.begin();
    CHECK(stick() == Math::Vec2(0, -1));
    ui.setViewportInputOverride(true, {100, 50}, false, false);
    ui.begin();
    CHECK(stick() == Math::Vec2(0.f));
    ui.detach();
}

TEST(p31_mobile, lua_touch_snapshots_and_safe_area)
{
    using namespace Genesis;
    ECS::World world;
    Render::RenderSystem render(nullptr);
    render.setLogicalViewportSize(960, 540);
    Platform::InputSystem input;
    input.setTouchViewport(960, 540);
    Script::ScriptSystem script;
    const auto saved = Reflect::context();
    Reflect::context() = {nullptr, &world, &render, &input};
    const bool ok = script.initialize(&world, &render, &input);
    Reflect::context() = saved;
    CHECK(ok);
    if (!ok) return;
    CHECK(script.executeString("assert(input.touch_enabled and #input.touches == 0)"));
    input.processEvent(fingerEvent(SDL_FINGERDOWN, 9007199254740993LL, .25f, .5f));
    input.processEvent(fingerEvent(SDL_FINGERUP, 9007199254740993LL, .5f, .5f));
    CHECK(script.executeString(R"(
        local a = renderer.safe_area
        assert(not a.available and a.width == renderer.width and a.height == renderer.height)
        assert(a.left == 0 and a.top == 0 and a.right == 0 and a.bottom == 0)
        assert(#input.touches == 1 and not input:button(0))
        tap = input.touches[1]
        assert(tap.touch_id == 1 and tap.finger_id == 9007199254740993)
        assert(tap.pressed and tap.moved and tap.released and not tap.down and not tap.cancelled)
        assert(tap.start.x == 240 and tap.position.x == 480 and tap.position.y == 270 and tap.delta.x == 240)
    )"));
    input.beginFrame();
    render.setLogicalViewportSize(1171, 540);
    CHECK(script.executeString("assert(#input.touches == 0 and tap.released and renderer.safe_area.width == 1171)"));
    input.setTouchViewport(0, 0);
    CHECK(script.executeString("assert(input.touch_enabled == false)"));
}

TEST(p31_mobile, noncoherent_frame_writes_are_isolated_by_allocation_and_submit)
{
    using namespace Genesis::RHI;
    BufferDesc d;
    d.memory_usage = MemoryUsage::CpuToGpu;
    d.usage = uint32_t(BufferUsageFlagBits::Uniform) | uint32_t(BufferUsageFlagBits::TransferDst);
    CHECK(isStreamingUpload(d) && !canBatchFrameUpload(d));
    d.frame_upload = true;
    CHECK(canBatchFrameUpload(d));
    d.memory_usage = MemoryUsage::GpuToCpu;
    CHECK(!isStreamingUpload(d) && !canBatchFrameUpload(d));
    d.memory_usage = MemoryUsage::GpuOnly;
    CHECK(!isStreamingUpload(d) && !canBatchFrameUpload(d));
    d.memory_usage = MemoryUsage::CpuToGpu;
    d.usage = uint32_t(BufferUsageFlagBits::Vertex) | uint32_t(BufferUsageFlagBits::Index);
    CHECK(canBatchFrameUpload(d));
    d.usage |= uint32_t(BufferUsageFlagBits::AccelerationStructureInput);
    CHECK(!isStreamingUpload(d) && !canBatchFrameUpload(d));
    d.usage = uint32_t(BufferUsageFlagBits::Storage) | uint32_t(BufferUsageFlagBits::Uniform);
    CHECK(!canBatchFrameUpload(d));

    PendingFrameWrites writes;
    int uniform = 0, vertex = 0;
    writes.add(&uniform, 0, 0);
    CHECK(writes.ranges().empty());
    for (uint64_t i = 0; i < 89; ++i) writes.add(&uniform, 1024 + i * 256, 64);
    writes.add(&vertex, 128, 32);
    writes.add(&vertex, 64, 16);
    CHECK_EQ(writes.ranges().size(), size_t(2));
    if (writes.ranges().size() != 2) return;
    CHECK_EQ(writes.ranges()[0].begin, 1024u);
    CHECK_EQ(writes.ranges()[0].end, 1024u + 88u * 256u + 64u);
    CHECK_EQ(writes.ranges()[1].begin, 64u);
    CHECK_EQ(writes.ranges()[1].end, 160u);
    writes.discard(&vertex);
    CHECK_EQ(writes.ranges().size(), size_t(1));
    writes.clear();
    writes.add(&uniform, 32768, 16);
    CHECK_EQ(writes.ranges().front().begin, 32768u);
    CHECK_EQ(writes.ranges().front().end, 32784u);
}

TEST(p31_mobile, player_presets_and_explicit_scene_override)
{
    using namespace Genesis::Render;
    RenderSettings settings;
    for (auto preset : {ResolutionPreset::Scene, ResolutionPreset::Adaptive,
                        ResolutionPreset::Performance, ResolutionPreset::Quality})
    {
        settings.setResolutionDefaults(preset, false);
        CHECK(settings.inheritsResolution(preset));
        CHECK(settings.dynamic_resolution == (preset != ResolutionPreset::Scene));
        CHECK_EQ(settings.render_scale, preset == ResolutionPreset::Performance ? .75f : 1.f);
        CHECK_EQ(settings.min_render_scale, preset == ResolutionPreset::Quality ? .75f : .5f);
        CHECK_EQ(settings.target_gpu_ms, preset == ResolutionPreset::Quality ? 33.33f : 16.67f);
        settings.setResolutionDefaults(preset, true);
        CHECK(!settings.inheritsResolution(preset));
        CHECK(!settings.dynamic_resolution && settings.render_scale == 1.f);
    }
}

TEST_GPU(p31_mobile, desktop_export_preserves_mobile_policy_and_output)
{
    using namespace Genesis;
    std::string inherited, pinned;
    {
        gpu_test::TestEngine te;
        if (!te.init(320, 180)) return;
        CHECK(Scene::loadFromText(te.engine,
            R"({"render":{"min_render_scale":0.5,"target_gpu_ms":16.67},"entities":[]})", GENESIS_ASSET_DIR).ok);
        auto limits = Scene::saveToText(te.engine, GENESIS_ASSET_DIR);
        CHECK(limits.find("\"min_render_scale\"") != std::string::npos);
        CHECK(limits.find("\"target_gpu_ms\"") != std::string::npos);
        CHECK(limits.find("\"dynamic_resolution\"") == std::string::npos);
        CHECK(limits.find("\"render_scale\"") == std::string::npos);
        CHECK(Scene::loadFromText(te.engine, R"({"entities":[]})", GENESIS_ASSET_DIR).ok);
        CHECK(!te.engine.render().settings().dynamic_resolution);
        inherited = Scene::saveToText(te.engine, GENESIS_ASSET_DIR);
        CHECK(inherited.find("\"min_render_scale\"") == std::string::npos);
        CHECK(inherited.find("\"target_gpu_ms\"") == std::string::npos);
        CHECK(inherited.find("\"dynamic_resolution\"") == std::string::npos);
        CHECK(inherited.find("\"render_scale\"") == std::string::npos);
        CHECK(Scene::loadFromText(te.engine, R"({"render":{"dynamic_resolution":false},"entities":[]})",
                                  GENESIS_ASSET_DIR).ok);
        pinned = Scene::saveToText(te.engine, GENESIS_ASSET_DIR);
        CHECK(pinned.find("\"dynamic_resolution\"") != std::string::npos);
    }
    EngineConfig cfg;
    cfg.asset_dir = GENESIS_ASSET_DIR;
    cfg.width = 320;
    cfg.height = 180;
    cfg.headless = true;
    cfg.enable_ui = false;
    cfg.backend = gpu_test::g_backend;
    cfg.resolution_preset = Render::ResolutionPreset::Performance;
    Engine engine;
    bool ok = engine.initialize(cfg);
    CHECK(ok);
    if (!ok) return;
    auto &rs = engine.render();
    rs.setLogicalViewportSize(960, 540);
    CHECK(Scene::loadFromText(engine, inherited, GENESIS_ASSET_DIR).ok);
    CHECK(rs.settings().dynamic_resolution);
    CHECK(engine.tick());
    CHECK(rs.stats().scene_width == 240 && rs.stats().scene_height == 135);
    CHECK(rs.stats().output_width == 320 && rs.stats().output_height == 180);
    CHECK(rs.logicalWidth() == 960 && rs.logicalHeight() == 540);
    CHECK(Scene::loadFromText(engine, pinned, GENESIS_ASSET_DIR).ok);
    CHECK(!rs.settings().dynamic_resolution);
    CHECK(engine.tick());
    CHECK(rs.stats().scene_width == 320 && rs.stats().scene_height == 180);
    CHECK(Scene::loadFromText(engine, R"({"render":{"render_scale":0.625},"entities":[]})",
                              GENESIS_ASSET_DIR).ok);
    CHECK(!rs.settings().dynamic_resolution && rs.settings().render_scale == .625f);
    CHECK(Scene::loadFromText(engine, inherited, GENESIS_ASSET_DIR).ok);
    CHECK(rs.settings().dynamic_resolution && rs.settings().render_scale == .75f);
    engine.shutdown();
}
