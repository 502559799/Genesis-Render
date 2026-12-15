/*
 * Genesis Render - Stage 2 (Phase 1B) project contract, storage & sandbox require tests
 */
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"

#include "assets/asset_pipeline.hpp"
#include "engine/engine.hpp"
#include "game/game_storage.hpp"
#include "game/project_manifest.hpp"
#include "script/js_system.hpp"
#include "script/script_system.hpp"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace Genesis;
namespace fs = std::filesystem;

TEST(stage2_project, manifest_roundtrip_and_validation)
{
    const fs::path tmp = fs::temp_directory_path() / "genesis_stage2_manifest_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "scenes", ec);
    {
        std::ofstream ofs(tmp / "scenes" / "main.scene.json");
        ofs << R"({"name":"Test","entities":[]})";
    }

    Game::ProjectManifest m;
    m.name = "Stage2Manifest";
    m.version = "1.2.3";
    m.archetype = "3d_physics_arcade";
    m.entry_scene = "scenes/main.scene.json";
    m.scenes["main"] = "scenes/main.scene.json";
    m.asset_root = ".";
    m.script_language = "lua";
    m.window_width = 800;
    m.window_height = 600;
    m.input_actions["jump"] = {"space", "w"};
    m.playtest_seed = 1234;

    const std::string mpath = (tmp / "genesis.project.json").string();
    std::string err;
    CHECK(m.saveToFile(mpath, &err));

    Game::ProjectManifest loaded;
    CHECK(Game::ProjectManifest::loadFromPath(tmp.string(), loaded, &err));
    CHECK_EQ(loaded.name, std::string("Stage2Manifest"));
    CHECK_EQ(loaded.version, std::string("1.2.3"));
    CHECK_EQ(loaded.window_width, 800u);
    CHECK_EQ(loaded.playtest_seed, 1234u);
    CHECK_EQ(loaded.input_actions["jump"].size(), (size_t)2);

    std::vector<std::string> errors, warnings;
    CHECK(Game::ProjectManifest::validate(loaded, errors, &warnings));
    CHECK_EQ(errors.size(), (size_t)0);

    // Missing scene & unsupported language must fail validation
    loaded.entry_scene = "scenes/does_not_exist.scene.json";
    loaded.script_language = "python";
    errors.clear();
    CHECK(!Game::ProjectManifest::validate(loaded, errors, &warnings));
    CHECK(errors.size() >= 2);

    fs::remove_all(tmp, ec);
}

TEST(stage2_project, game_storage_persistence_and_namespaces)
{
    const fs::path tmp = fs::temp_directory_path() / "genesis_stage2_storage_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    {
        Game::GameStorage st;
        st.configure(tmp.string(), "Hero Game!");
        CHECK_EQ(st.storageNamespace(), std::string("hero_game"));
        CHECK(st.set("score", Reflect::Value((int64_t)420)));
        CHECK(st.set("ratio", Reflect::Value(0.75)));
        CHECK(st.set("cleared", Reflect::Value(true)));
        CHECK(st.set("player", Reflect::Value(std::string("Ada"))));
        CHECK(st.has("score"));
        CHECK(st.flush());
        CHECK(!st.dirty());
    }

    // A scan between two saves must not expose the first save as an
    // importable text asset or serve a cached copy at the next launch.
    Assets::AssetPipeline pipeline;
    CHECK(pipeline.initialize(tmp.string()));
    pipeline.scan();
    CHECK(!pipeline.hasAsset("res://.genesis_save/hero_game.json"));
    {
        Game::GameStorage st;
        st.configure(tmp.string(), "Hero Game!");
        CHECK_EQ(st.get("score").asInt(), (int64_t)420);
        CHECK(st.set("score", Reflect::Value((int64_t)421)));
        CHECK(st.flush());
        pipeline.pollChanges();
        CHECK(!pipeline.hasAsset(st.storageFilePath()));
    }
    // Reload in a fresh GameStorage instance
    {
        Game::GameStorage st2;
        st2.configure(tmp.string(), "Hero Game!");
        CHECK_EQ(st2.get("score").asInt(), (int64_t)421);
        CHECK_NEAR((float)st2.get("ratio").asFloat(), 0.75f, 1e-5f);
        CHECK(st2.get("cleared").asBool());
        CHECK_EQ(st2.get("player").asString(), std::string("Ada"));
        CHECK_EQ(st2.get("missing", Reflect::Value((int64_t)99)).asInt(), (int64_t)99);
        CHECK(st2.remove("ratio"));
        CHECK(!st2.has("ratio"));
        CHECK_EQ(st2.keys().size(), (size_t)3);
        st2.clear();
        CHECK_EQ(st2.count(), (size_t)0);
    }

    pipeline.shutdown();
    fs::remove_all(tmp, ec);
}

TEST(stage2_project, js_sandbox_require_path_sanitizer)
{
    std::string rel, key;
    CHECK(Script::JSSystem::normalizeSafeModuleKey("./lib/math_util", rel, key));
    CHECK_EQ(key, std::string("lib/math_util"));
    CHECK_EQ(rel, std::string("lib/math_util.js"));

    CHECK(Script::JSSystem::normalizeSafeModuleKey("lib/math_util.js", rel, key));
    CHECK_EQ(key, std::string("lib/math_util"));
    CHECK_EQ(rel, std::string("lib/math_util.js"));

    CHECK(Script::JSSystem::normalizeSafeModuleKey("lib.math_util", rel, key));
    CHECK_EQ(key, std::string("lib/math_util"));
    CHECK_EQ(rel, std::string("lib/math_util.js"));

    // Reject unsafe paths (traversal, absolute, drive letter, backslash, empty)
    CHECK(!Script::JSSystem::normalizeSafeModuleKey("", rel, key));
    CHECK(!Script::JSSystem::normalizeSafeModuleKey("../secret", rel, key));
    CHECK(!Script::JSSystem::normalizeSafeModuleKey("./lib/../secret", rel, key));
    CHECK(!Script::JSSystem::normalizeSafeModuleKey("/etc/passwd", rel, key));
    CHECK(!Script::JSSystem::normalizeSafeModuleKey("C:\\windows\\sys", rel, key));
    CHECK(!Script::JSSystem::normalizeSafeModuleKey("lib\\foo", rel, key));
}

TEST_GPU(stage2_project, lua_require_storage_and_relative_script_path)
{
    const fs::path tmp = fs::temp_directory_path() / "genesis_stage2_lua_sandbox_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "scripts" / "lib", ec);

    // Module helper under scripts/lib/calc.lua
    {
        std::ofstream ofs(tmp / "scripts" / "lib" / "calc.lua");
        ofs << "local M = { calls = 0 }\n"
               "function M.add(a, b)\n"
               "    M.calls = M.calls + 1\n"
               "    return a + b\n"
               "end\n"
               "return M\n";
    }
    // Entry script referenced RELATIVELY via "scripts/entry.lua" (matching Editor VFS drop)
    {
        std::ofstream ofs(tmp / "scripts" / "entry.lua");
        ofs << "local calc1 = require('lib.calc')\n"
               "local calc2 = require('lib/calc.lua')\n"
               "function start(id)\n"
               "    assert(calc1 == calc2, 'require cache mismatch')\n"
               "    local sum = calc1.add(19, 23)\n"
               "    assert(sum == 42, 'module calc failed')\n"
               "    local ok_escape, _ = pcall(function() return require('../secret') end)\n"
               "    assert(not ok_escape, 'unsafe traversal require must fail')\n"
               "    storage:set('answer', sum)\n"
               "    storage:set('hero', 'Genesis')\n"
               "    assert(storage:flush(), 'storage flush failed')\n"
               "    entity(id).Tag.tag = 'STAGE2_LUA_OK'\n"
               "end\n";
    }

    Engine engine;
    EngineConfig cfg;
    cfg.app_name = "stage2_lua_test";
    cfg.asset_dir = tmp.string();
    cfg.width = 128;
    cfg.height = 96;
    cfg.backend = gpu_test::g_backend;
    cfg.headless = true;
    cfg.enable_ui = false;
    cfg.enable_script = true;
    cfg.vsync = false;
    cfg.fixed_delta_time = 1.0f / 60.0f;
    if (!engine.initialize(cfg))
    {
        CHECK_MSG(false, "GPU engine initialization must succeed");
        fs::remove_all(tmp, ec);
        return;
    }

    ECS::World &world = engine.world();
    ECS::Entity cam_ent = world.createEntity("camera");
    world.addComponent<ECS::TransformComponent>(cam_ent);
    world.addComponent<ECS::CameraComponent>(cam_ent);

    ECS::Entity ent = world.createEntity("Runner");
    world.addComponent<ECS::TransformComponent>(ent);
    world.addComponent<ECS::TagComponent>(ent, ECS::TagComponent{"INIT", 0});
    ECS::ScriptComponent sc;
    sc.language = ECS::ScriptLanguage::Lua;
    sc.script_path = "scripts/entry.lua"; // Relative path resolved via asset_root!
    sc.asset_root = tmp.string();
    world.addComponent<ECS::ScriptComponent>(ent, sc);

    CHECK(engine.tick());
    CHECK_EQ(engine.collectScriptErrors().size(), (size_t)0);

    const ECS::TagComponent *tag = world.getComponent<ECS::TagComponent>(ent);
    CHECK(tag != nullptr);
    if (tag) CHECK_EQ(tag->tag, std::string("STAGE2_LUA_OK"));
    CHECK_EQ(engine.storage().get("answer").asInt(), (int64_t)42);
    CHECK_EQ(engine.storage().get("hero").asString(), std::string("Genesis"));

    engine.shutdown();
    fs::remove_all(tmp, ec);
}
