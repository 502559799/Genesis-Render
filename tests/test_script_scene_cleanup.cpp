#include "test_framework.hpp"
#include "reflection/engine_bindings.hpp"
#include "script/script_system.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>

using namespace Genesis;

TEST(script_scene_cleanup, parent_cycles_and_references_across_reload)
{
    ECS::World world;
    Script::ScriptSystem script;
    const auto saved = Reflect::context();
    Reflect::context() = {nullptr, &world, nullptr, nullptr};
    Reflect::registerEngineTypes();
    CHECK(script.initialize(&world, nullptr, nullptr));
    CHECK(script.executeString(R"(
        old = world:create("A")
        old_transform = old.Transform
        local b = world:create("B")
        local c = world:create("C")
        b.parent = old
        genesis.set_parent(c.id, b.id)
        assert(c.parent == b and b.parent == old)
        old.parent = c
        genesis.set_parent(old.id, b.id)
        assert(old.parent == nil and c.parent == b and b.parent == old)
        assert(reflect.valid(old) and reflect.valid(old_transform))
        delayed = function() old.name = "wrong" end
    )"));
    world.clear();
    script.onWorldCleared();
    CHECK(script.executeString(R"(
        local current = world:create("new")
        assert(not reflect.valid(old) and not reflect.valid(old_transform))
        assert(not pcall(delayed))
        assert(not pcall(function() old_transform.position = vec3(9, 8, 7) end))
        assert(current.name == "new" and current.Transform.position.x == 0)
    )"));
    script.shutdown();
    Reflect::context() = saved;
}

TEST(script_scene_cleanup, unload_preserves_host_and_sibling_commands)
{
    ECS::World world;
    Render::RenderSystem render(nullptr);
    Script::ScriptSystem script;
    const auto saved = Reflect::context();
    Reflect::context() = {nullptr, &world, &render, nullptr};
    CHECK(script.initialize(&world, &render, nullptr));
    Reflect::context() = saved;

    using Event = Render::CameraEvent;
    const auto host = std::make_shared<Render::CommandBuffer>("canvas");
    render.addCommandBuffer(Event::AfterPost, host);
    render.addCustomCommandBuffer(host);
    const auto a = world.createEntity("A");
    const auto b = world.createEntity("B");
    world.addComponent<ECS::ScriptComponent>(a).inline_code = R"(
        local cb = CommandBuffer.new("canvas")
        renderer:addCustomCommandBuffer(cb)
        function start() renderer:addCommandBuffer("after_post", cb) end
        function tick()
            renderer:addCommandBuffer("overlay", cb)
            renderer:execute(cb)
        end
    )";
    world.addComponent<ECS::ScriptComponent>(b).inline_code = R"(
        renderer:addCommandBuffer("after_post", renderer:createCommandBuffer("canvas"))
    )";
    script.update(world, 0.016f);
    const auto &post = render.commandBuffers(Event::AfterPost);
    CHECK_EQ(script.errorCount(), 0u);
    CHECK_EQ(post.size(), 3u);
    CHECK_EQ(render.customCommandBuffers().size(), 2u);
    CHECK_EQ(render.commandBuffers(Event::Overlay).size(), 1u);
    if (post.size() != 3) return;
    std::weak_ptr<Render::CommandBuffer> old = post[1];
    const auto sibling = post[2];
    auto &sc = *world.getComponent<ECS::ScriptComponent>(a);
    script.unloadComponentScript(sc);
    lua_gc(script.state(), LUA_GCCOLLECT);
    CHECK(old.expired()); // also removed from the pending one-shot queue
    CHECK(post.size() == 2 && post[0] == host && post[1] == sibling);
    CHECK(render.commandBuffers(Event::Overlay).empty());
    CHECK(render.customCommandBuffers().size() == 1 && render.customCommandBuffers()[0] == host);

    script.update(world, 0.016f);
    CHECK_EQ(post.size(), 3u);
    script.unloadComponentScript(sc);
    sc.inline_code = "renderer:addCommandBuffer('overlay', CommandBuffer.new('failed')); error('abort')";
    CHECK(!script.loadComponentScript(a, sc));
    CHECK(render.commandBuffers(Event::Overlay).empty());
    world.destroyEntity(b);
    render.clearScriptCommandBuffers();
    world.clear();
    script.onWorldCleared();
    CHECK_EQ(script.loadedScripts(), 0u);
    CHECK(post.size() == 1 && post[0] == host);
    CHECK_EQ(render.customCommandBuffers().size(), 1u);
}

TEST(script_scene_cleanup, require_is_scoped_by_root_and_invalidated_on_reload)
{
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() /
        ("genesis_script_roots_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    ECS::World world;
    Script::ScriptSystem script;
    CHECK(script.initialize(&world, nullptr, nullptr));
    const auto entity = world.createEntity("GameController");
    ECS::ScriptComponent sc;
    auto load = [&](const std::string &project, int expected) {
        const auto root = dir / project;
        fs::create_directories(root / "scripts/lib");
        std::ofstream(root / "scripts/lib/studio.lua") << "return {points=" << expected << "}";
        sc.asset_root = root.string();
        sc.inline_code = "local s = require('lib.studio'); assert(s == require('lib/studio.lua')); "
                         "assert(s.points == " + std::to_string(expected) + ")";
        CHECK(script.loadComponentScript(entity, sc));
        script.unloadComponentScript(sc);
    };
    load("A", 10);
    load("B", 20);
    script.clearModuleCache();
    load("B", 30);
    CHECK_EQ(script.errorCount(), 0u);
    fs::remove_all(dir);
}
