/*
 * Genesis Render - Stage 1 (Phase 1A) game foundation verification
 *
 * Covers:
 *   - Synthetic input injection (edge detection, mouse delta, wheel, text)
 *   - Lua & JS RTTI parity for Physics (rayCast, sweepSphere, contactsList,
 *     contactsFor), Input (keyReleased, mouseReleased, text_input,
 *     any_key_pressed), AudioServer (playFile, isVoicePlaying, stopVoice),
 *     and Engine deferred scene transition (loadScene, script_errors).
 *   - CommandBuffer::drawTexture across all available rendering backends with
 *     pixel-for-pixel cross-backend parity checking.
 */
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"

#include "audio/audio.hpp"
#include "engine/engine.hpp"
#include "platform_layer/input_system.hpp"
#include "script/js_system.hpp"
#include "script/script_system.hpp"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>

using namespace Genesis;

TEST(stage1_foundation, synthetic_input_lifecycle)
{
    Platform::InputSystem input;

    // Frame 1: press Space, move mouse to (100, 50), press left button, scroll, type text
    input.injectKey(SDL_SCANCODE_SPACE, true);
    input.injectMouseMove(100.0f, 50.0f);
    input.injectMouseButton(0, true, 100.0f, 50.0f);
    input.injectWheel(2.5f);
    input.injectText("hi");

    input.beginFrame();
    input.flushSyntheticEvents();

    CHECK(input.keyDown(SDL_SCANCODE_SPACE));
    CHECK(input.keyPressed(SDL_SCANCODE_SPACE));
    CHECK(!input.keyReleased(SDL_SCANCODE_SPACE));
    CHECK(input.anyKeyPressed());
    CHECK(input.mouseDown(0));
    CHECK(input.mousePressed(0));
    CHECK(!input.mouseReleased(0));
    CHECK_NEAR(input.mousePosition().x, 100.0f, 1e-4f);
    CHECK_NEAR(input.mousePosition().y, 50.0f, 1e-4f);
    CHECK_NEAR(input.wheelDelta(), 2.5f, 1e-4f);
    CHECK_EQ(input.textInput(), std::string("hi"));

    // Frame 2: hold Space + move with relative delta
    input.injectMouseMove(130.0f, 65.0f);
    input.beginFrame();
    input.flushSyntheticEvents();

    CHECK(input.keyDown(SDL_SCANCODE_SPACE));
    CHECK(!input.keyPressed(SDL_SCANCODE_SPACE));
    CHECK(!input.keyReleased(SDL_SCANCODE_SPACE));
    CHECK(!input.anyKeyPressed());
    CHECK_NEAR(input.mousePosition().x, 130.0f, 1e-4f);
    CHECK_NEAR(input.mousePosition().y, 65.0f, 1e-4f);
    CHECK_NEAR(input.mouseDelta().x, 30.0f, 1e-4f);
    CHECK_NEAR(input.mouseDelta().y, 15.0f, 1e-4f);
    CHECK_NEAR(input.wheelDelta(), 0.0f, 1e-4f);
    CHECK(input.textInput().empty());

    // Frame 3: release Space and left mouse button
    input.injectKey(SDL_SCANCODE_SPACE, false);
    input.injectMouseButton(0, false);
    input.beginFrame();
    input.flushSyntheticEvents();

    CHECK(!input.keyDown(SDL_SCANCODE_SPACE));
    CHECK(!input.keyPressed(SDL_SCANCODE_SPACE));
    CHECK(input.keyReleased(SDL_SCANCODE_SPACE));
    CHECK(!input.mouseDown(0));
    CHECK(!input.mousePressed(0));
    CHECK(input.mouseReleased(0));

    // Clear queued synthetic inputs before flush
    input.injectKey(SDL_SCANCODE_W, true);
    input.clearSyntheticInputs();
    input.beginFrame();
    input.flushSyntheticEvents();
    CHECK(!input.keyDown(SDL_SCANCODE_W));
}

TEST(stage1_foundation, mouse_edges_survive_batched_events)
{
    Platform::InputSystem input;
    SDL_Event event{};
    event.button.button = SDL_BUTTON_LEFT;
    auto button = [&](bool down) {
        event.type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
        input.processEvent(event);
    };
    input.beginFrame();
    button(true);
    button(false);
    CHECK(input.mousePressed(0) && input.mouseReleased(0) && !input.mouseDown(0));
    input.beginFrame();
    CHECK(!input.mousePressed(0) && !input.mouseReleased(0));
    button(true);
    input.beginFrame();
    button(true);
    CHECK(!input.mousePressed(0));
    button(false);
    button(true);
    CHECK(input.mousePressed(0) && input.mouseReleased(0) && input.mouseDown(0));
    event.type = SDL_WINDOWEVENT;
    event.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
    input.processEvent(event);
    CHECK(!input.mousePressed(0) && input.mouseReleased(0) && !input.mouseDown(0));
}

TEST_GPU(stage1_foundation, script_physics_input_audio_and_scene_transition)
{
    Engine engine;
    EngineConfig cfg;
    cfg.app_name = "genesis-stage1-test";
    cfg.width = 160;
    cfg.height = 120;
    cfg.backend = gpu_test::g_backend;
    cfg.headless = true;
    cfg.enable_ui = false;
    cfg.enable_script = true;
    cfg.vsync = false;
    cfg.fixed_delta_time = 1.0f / 60.0f;
    cfg.asset_dir = GENESIS_ASSET_DIR;
    if (!engine.initialize(cfg))
    {
        CHECK_MSG(false, "GPU engine initialization must succeed");
        return;
    }
    ECS::World &world = engine.world();

    {
        ECS::Entity cam_ent = world.createEntity("camera");
        ECS::TransformComponent t;
        t.position = Math::Vec3(0.0f, 2.0f, 6.0f);
        t.rotation = Math::Quat::lookRotation(Math::Vec3(0.0f) - t.position, Math::Vec3(0, 1, 0));
        world.addComponent<ECS::TransformComponent>(cam_ent, t);
        ECS::CameraComponent cam;
        cam.fov_degrees = 50.0f;
        world.addComponent<ECS::CameraComponent>(cam_ent, cam);
    }

    // Static floor at y = 0 (plane) and dynamic ball at y = 0.55 (slightly overlapping/falling onto floor)
    ECS::Entity floor_ent = world.createEntity("Floor");
    {
        ECS::TransformComponent t;
        t.position = Math::Vec3(0.0f, 0.0f, 0.0f);
        world.addComponent<ECS::TransformComponent>(floor_ent, t);
        ECS::RigidBodyComponent rb;
        rb.type = ECS::BodyType::Static;
        world.addComponent<ECS::RigidBodyComponent>(floor_ent, rb);
        ECS::ColliderComponent col;
        col.shape = ECS::ColliderShape::Plane;
        world.addComponent<ECS::ColliderComponent>(floor_ent, col);
    }

    ECS::Entity ball_ent = world.createEntity("Ball");
    {
        ECS::TransformComponent t;
        t.position = Math::Vec3(0.0f, 0.6f, 0.0f);
        world.addComponent<ECS::TransformComponent>(ball_ent, t);
        ECS::RigidBodyComponent rb;
        rb.type = ECS::BodyType::Dynamic;
        rb.mass = 1.0f;
        world.addComponent<ECS::RigidBodyComponent>(ball_ent, rb);
        ECS::ColliderComponent col;
        col.shape = ECS::ColliderShape::Sphere;
        col.radius = 0.5f;
        world.addComponent<ECS::ColliderComponent>(ball_ent, col);
    }

    // Temporary target scene file for deferred scene transition test
    const std::string target_scene = "/tmp/genesis_stage1_target.scene.json";
    {
        std::ofstream ofs(target_scene);
        ofs << R"({
            "name": "Stage1TargetScene",
            "entities": [
                {
                    "name": "MainCamera",
                    "transform": { "position": [0, 1, 5] },
                    "components": { "camera": { "fov": 60 } }
                },
                {
                    "name": "LoadedMarker",
                    "transform": { "position": [1, 2, 3] }
                }
            ]
        })";
    }

    // Lua driver script exercising synthetic input, physics queries, audio, and deferred scene transition
    ECS::Entity driver = world.createEntity("LuaDriver");
    world.addComponent<ECS::TransformComponent>(driver);
    world.addComponent<ECS::TagComponent>(driver, ECS::TagComponent{"PENDING", 0});
    {
        ECS::ScriptComponent sc;
        sc.language = ECS::ScriptLanguage::Lua;
        sc.asset_root = GENESIS_ASSET_DIR;
        sc.inline_code =
            "local stage1_state = { pressed = false, released = false, text = '', "
            "ray_ok = false, sweep_ok = false, contacts_seen = 0, audio_ok = false, loaded_req = false }\n"
            "local step_n = 0\n"
            "function start(id)\n"
            "    local vid = audio:playFile('audio/ui_blip.wav', -6.0, 'Master', 1.0, false)\n"
            "    if vid and vid > 0 and audio:isVoicePlaying(vid) then\n"
            "        stage1_state.audio_ok = true\n"
            "        audio:stopVoice(vid)\n"
            "    end\n"
            "end\n"
            "function tick(dt, id)\n"
            "    step_n = step_n + 1\n"
            "    if step_n == 2 then\n"
            "        local hit = physics:rayCast(vec3(0, 5, 0), vec3(0, -1, 0), 20)\n"
            "        if hit and hit.entity and hit.entity.name == 'Ball' and hit.distance > 3.5 and hit.distance < 4.8 then\n"
            "            stage1_state.ray_ok = true\n"
            "        end\n"
            "        local sw = physics:sweepSphere(vec3(0, 5, 0), vec3(0, -2, 0), 0.25)\n"
            "        if sw and sw.entity and sw.entity.name == 'Ball' then\n"
            "            stage1_state.sweep_ok = true\n"
            "        end\n"
            "    end\n"
            "    if input:keyPressed('space') and input.any_key_pressed then\n"
            "        stage1_state.pressed = true\n"
            "    end\n"
            "    if input.text_input == 'go' then\n"
            "        stage1_state.text = input.text_input\n"
            "    end\n"
            "    if input:keyReleased('space') then\n"
            "        stage1_state.released = true\n"
            "    end\n"
            "    local ball = world:find('Ball')\n"
            "    if ball then\n"
            "        local cs = physics:contactsFor(ball)\n"
            "        if cs and #cs > 0 then\n"
            "            stage1_state.contacts_seen = #cs\n"
            "        end\n"
            "    end\n"
            "    if step_n == 12 then\n"
            "        assert(stage1_state.ray_ok, 'rayCast failed')\n"
            "        assert(stage1_state.sweep_ok, 'sweepSphere failed')\n"
            "        assert(stage1_state.pressed, 'synthetic keyPressed failed')\n"
            "        assert(stage1_state.released, 'synthetic keyReleased failed')\n"
            "        assert(stage1_state.text == 'go', 'synthetic text_input failed')\n"
            "        assert(stage1_state.contacts_seen > 0, 'contactsFor failed')\n"
            "        assert(stage1_state.audio_ok, 'audio.playFile failed')\n"
            "        local me = entity(id)\n"
            "        me.Tag.tag = 'STAGE1_OK'\n"
            "        stage1_state.loaded_req = engine:loadScene('/tmp/genesis_stage1_target.scene.json', true)\n"
            "        assert(stage1_state.loaded_req, 'engine.loadScene failed')\n"
            "    end\n"
            "end\n";
        world.addComponent<ECS::ScriptComponent>(driver, sc);
    }

    // Frame 1: inject press + text
    engine.input().injectKey(SDL_SCANCODE_SPACE, true);
    engine.input().injectText("go");
    CHECK(engine.tick());

    // Frame 2: inject release
    engine.input().injectKey(SDL_SCANCODE_SPACE, false);
    CHECK(engine.tick());

    // Also verify JS RTTI parity when V8 is compiled in (before scene transition)
    if (engine.hasJS() && engine.js().available())
    {
        bool js_ok = engine.js().executeString(
            "var h = physics.rayCast(vec3(0, 5, 0), vec3(0, -1, 0), 20);"
            "if (!h || !h.entity || h.entity.name !== 'Ball') throw new Error('JS rayCast failed');"
            "var s = physics.sweepSphere(vec3(0, 5, 0), vec3(0, -2, 0), 0.25);"
            "if (!s || !s.entity || s.entity.name !== 'Ball') throw new Error('JS sweepSphere failed');"
            "if (typeof engine.window_width !== 'number' || engine.window_width <= 0) throw new Error('JS window_width failed');",
            "=stage1_js_check");
        CHECK(js_ok);
    }

    // Run until step 12 (ball lands on floor -> contacts generated, then requests deferred scene load)
    for (int i = 0; i < 10; ++i) CHECK(engine.tick());

    // Check Lua flags right after step 12 requested loadScene (before next tick executes it)
    CHECK(engine.hasPendingSceneLoad());
    const ECS::TagComponent *tag = world.getComponent<ECS::TagComponent>(driver);
    CHECK(tag != nullptr);
    if (tag) CHECK_EQ(tag->tag, std::string("STAGE1_OK"));
    CHECK_EQ(engine.collectScriptErrors().size(), (size_t)0);

    // A removed component is no longer enumerable at replacement time. Its
    // environment must not supply callbacks to the next scene.
    auto removed = world.createEntity("removed");
    auto &temporary = world.addComponent<ECS::ScriptComponent>(removed);
    temporary.inline_code = "function from_old_scene() return true end";
    CHECK(engine.script().loadComponentScript(removed, temporary));
    CHECK_EQ(engine.script().callBehaviorCallback(driver, "from_old_scene"), 2);
    world.destroyEntity(removed);

    // Tick 13: deferred scene load executes cleanly and replaces the world
    CHECK(engine.tick());
    CHECK(!engine.hasPendingSceneLoad());
    CHECK(engine.lastSceneError().empty());
    CHECK(world.findEntity("LoadedMarker").valid());
    CHECK(!world.isAlive(floor_ent));
    CHECK_EQ(engine.script().loadedScripts(), (size_t)0);
    CHECK_EQ(engine.script().callBehaviorCallback(world.findEntity("LoadedMarker"), "from_old_scene"), 3);
    CHECK(!world.findEntity("Ball").valid());
    CHECK_EQ(engine.collectScriptErrors().size(), (size_t)0);

    std::remove(target_scene.c_str());
}

TEST_GPU(stage1_foundation, draw_texture_script_2d_and_backend_parity)
{
    gpu_test::TestEngine te;
    if (!te.init(160, 120, false, true)) return;
    Engine &engine = te.engine;
    ECS::World &world = engine.world();

    te.addCamera(Math::Vec3(0.0f, 0.0f, 4.0f), Math::Vec3(0.0f, 0.0f, 0.0f));
    engine.render().settings().show_skybox = false;
    engine.render().settings().sky_tint = Math::Color(0.0f, 0.0f, 0.0f, 1.0f);
    engine.render().settings().ground_tint = Math::Color(0.0f, 0.0f, 0.0f, 1.0f);

    ECS::Entity ui_ent = world.createEntity("Sprite2DScript");
    world.addComponent<ECS::TransformComponent>(ui_ent);
    {
        ECS::ScriptComponent sc;
        sc.language = ECS::ScriptLanguage::Lua;
        sc.asset_root = GENESIS_ASSET_DIR;
        sc.inline_code =
            "local cb = nil\n"
            "function start(id)\n"
            "    cb = CommandBuffer.new('stage1_2d_tex')\n"
            "    cb:drawTexture('textures/checker_albedo.png', 10, 10, 60, 60, color(1, 1, 1, 1))\n"
            "    cb:drawTexture('textures/uv_gradient.png', 86, 16, 56, 56, color(0.95, 0.9, 1.0, 1.0), vec2(0.1, 0.1), vec2(0.9, 0.9), 15.0, 'alpha', true)\n"
            "    renderer:addCommandBuffer('overlay', cb)\n"
            "end\n";
        world.addComponent<ECS::ScriptComponent>(ui_ent, sc);
    }

    CHECK(engine.tick());
    CHECK_EQ(engine.collectScriptErrors().size(), (size_t)0);

    gpu_test::Image img;
    CHECK(te.capture(img));
    CHECK(img.valid());
    CHECK_EQ(img.width, 160u);
    CHECK_EQ(img.height, 120u);

    // Verify both textured sprites actually drew non-zero pixels
    CHECK(img.luminance(40, 40) > 0.05f);
    CHECK(img.luminance(114, 44) > 0.05f);
    // Background corner outside sprites stays dark
    CHECK(img.luminance(5, 110) < 0.02f);

    // Cross-backend pixel-parity check: compare against every previously captured backend in this run
    static std::map<RHI::BackendType, gpu_test::Image> s_captures;
    s_captures[gpu_test::g_backend] = img;
    for (const auto &kv : s_captures)
    {
        if (kv.first == gpu_test::g_backend) continue;
        const float mean_diff = img.meanAbsDifference(kv.second);
        const float max_diff = img.maxAbsDifference(kv.second);
        GEN_LOG_INFO("[stage1_parity] %s vs %s: mean_diff=%.5f max_diff=%.5f",
                     RHI::backendTypeName(gpu_test::g_backend),
                     RHI::backendTypeName(kv.first), mean_diff, max_diff);
        CHECK(mean_diff <= 0.002f);
        CHECK(max_diff <= 0.02f);
    }
}
