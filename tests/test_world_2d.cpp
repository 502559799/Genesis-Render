#include "test_framework.hpp"
#include "test_gpu_utils.hpp"
#include "scene/world_2d_json.hpp"
#include "scene/scene_loader.hpp"
#include "script/script_system.hpp"
#include "platform_layer/input_system.hpp"
#include "reflection/engine_bindings.hpp"

using namespace Genesis;

TEST(world_2d, grid_bounds_atlas_and_serialization)
{
    ECS::TileMapComponent map;
    map.tile_size = 20;
    map.position = {-40, -20};
    map.atlas_columns = map.atlas_rows = 2;
    CHECK(map.set(0, 0, 1) && map.set(1, 1, 4));
    CHECK(!map.set(-1, 0, 1) && !map.set(1, 1, 5));
    CHECK(!map.resize(2048, 2048));
    CHECK(map.resize(2, 2));
    int count = 0;
    map.visit({-20, 0}, {0, 20}, [&](int x, int y, uint16_t id) {
        CHECK(x == 1 && y == 1 && id == 4);
        ++count;
    });
    CHECK_EQ(count, 1);
    Math::Vec2 a, b;
    map.uv(4, a, b);
    CHECK(a.x == .5f && a.y == .5f && b.x == 1 && b.y == 1);
    map.one_way_id = 4;
    const auto copy = nlohmann::json(map).get<ECS::TileMapComponent>();
    CHECK(copy.cells == map.cells && copy.one_way_id == 4);
    CHECK(map.resize(1, 1) && map.resize(2, 2));
    CHECK(map.tile(0, 0) == 1 && map.tile(1, 1) == 0);
    Reflect::registerEngineTypes();
    CHECK(!Reflect::setProperty(Reflect::refRaw(&map), "columns", 0));
}

TEST(world_2d, generated_terrain_import)
{
    // genesis_generate_tilemap(["P..G","####"]) emits two markers and four solids.
    auto doc = nlohmann::json::parse(R"({"schema_version":1,"width":4,"height":2,"tile_size":32,
        "tileset":{"texture":"textures/ground.png","cols":7,"rows":7},
        "tiles":[0,0,0,0,1,4,4,7],"objects":[{"marker":"P"},{"marker":"G"}]})");
    auto m = doc.get<ECS::TileMapComponent>();
    CHECK(m.columns == 4 && m.rows == 2 && m.tile_size == 32);
    CHECK(m.tile(3, 0) == 0 && m.tile(3, 1) == 7);
    CHECK(m.atlas_columns == 7 && m.atlas_rows == 7 && m.texture == "textures/ground.png");
    CHECK(nlohmann::json(m).at("cells") == doc.at("tiles"));
}

TEST(world_2d, swept_contacts_bounce_and_one_way)
{
    ECS::World world;
    Game::World2DSystem sim;
    auto &map = world.addComponent<ECS::TileMapComponent>(world.createEntity("ground"));
    map.tile_size = 10;
    CHECK(map.set(2, 4, 1));
    auto &body = world.addComponent<ECS::Body2DComponent>(world.createEntity("actor"));
    body.size = {8, 8};
    body.gravity = 0;
    body.position = {20, 0};
    body.velocity = {0, 12000};
    body.restitution = 0.5f;
    sim.update(world, 1.f / 120);
    CHECK(body.grounded && body.current.y == 32);
    CHECK_NEAR(body.speed.y, -6000, .01);
    body.current = {0, 41};
    body.speed = {12000, 0};
    sim.update(world, 1.f / 120);
    CHECK(body.hit_wall && body.current.x == 12);
    body.current = {20, 100};
    body.speed = {0, -12000};
    sim.update(world, 1.f / 120);
    CHECK(body.hit_ceiling && body.current.y == 50);
    map.one_way_id = 1;
    body.speed = {0, -12000};
    sim.update(world, 1.f / 120);
    CHECK(!body.hit_ceiling && body.current.y < 0);
    body.speed = {0, 12000};
    sim.update(world, 1.f / 120);
    CHECK(body.grounded && body.current.y == 32);
}

TEST(world_2d, static_body_trigger_and_fixed_step)
{
    ECS::World world;
    Game::World2DSystem sim;
    auto platform = world.createEntity("platform");
    auto &floor = world.addComponent<ECS::Body2DComponent>(platform);
    floor.dynamic = false;
    floor.position = {0, 60};
    auto &sensor = world.addComponent<ECS::Body2DComponent>(world.createEntity("sensor"));
    sensor.dynamic = false;
    sensor.sensor = true;
    sensor.position = {0, 40};
    auto &b = world.addComponent<ECS::Body2DComponent>(world.createEntity("actor"));
    b.position = {0, 0};
    sim.update(world, .05f);
    const float y = b.current.y;
    b.reset();
    for (int i = 0; i < 3; ++i) sim.update(world, 1.f / 60);
    CHECK_NEAR(b.current.y, y, .0001);
    for (int i = 0; i < 30; ++i) sim.update(world, 1.f / 60);
    CHECK(b.grounded && b.position.y == 0);
    CHECK_NEAR(b.current.y, 16.f, .001);
    CHECK(!Game::overlaps(b, *world.getComponent<ECS::Body2DComponent>(platform)));
    CHECK(Game::overlaps(b, *world.getComponent<ECS::Body2DComponent>(world.findEntity("sensor"))));
}

TEST(world_2d, camera_clamp_follow_and_inverse)
{
    ECS::World world;
    auto &cam = world.addComponent<ECS::Camera2DComponent>(world.createEntity("camera"));
    cam.follow = "actor";
    cam.zoom = 2;
    cam.bounded = true;
    cam.bounds_max = {1000, 200};
    auto &actor = world.addComponent<ECS::Body2DComponent>(world.createEntity("actor"));
    actor.position = {0, 0};
    actor.reset();
    actor.current = {990, 100};
    auto view = Game::cameraView(world, {1280, 720}, Game::activeCamera2D(world));
    CHECK(view.origin.x == 360 && view.origin.y == -80);
    CHECK(Game::cameraView(world, {1280, 720}, &cam, true).origin.x == 0);
    const auto pos = view.unproject(view.project(actor.current));
    CHECK_NEAR(pos.x, 990, .001);
    CHECK_NEAR(pos.y, 100, .001);
    cam.tree_visible = false;
    CHECK(!Game::activeCamera2D(world));
}

TEST_GPU(world_2d, scene_rejects_invalid_parameters_before_mutation)
{
    gpu_test::TestEngine te;
    if (!te.init(128, 128)) return;
    auto &world = te.engine.world();
    auto sentinel = world.createEntity("keep");
    for (const char *component : {
        R"("tilemap":{"columns":1,"rows":1,"cells":[]})",
        R"("tilemap":{"columns":1,"rows":1,"cells":[2]})",
        R"("tilemap":{"columns":2048,"rows":2048})",
        R"("physics2d":{"size":[0,10]})",
        R"("camera2d":{"bounded":true,"bounds_max":[0,20]})",
        R"("camera2d":{"zoom":0})"})
    {
        auto doc = std::string(R"({"version":2,"entities":[{"name":"bad","components":{)") + component + "}}]}";
        CHECK(!Scene::loadFromText(te.engine, doc, GENESIS_ASSET_DIR).ok);
        CHECK(world.findEntity("keep").id == sentinel.id);
    }
}

TEST_GPU(world_2d, lantern_vale_playthrough_and_restart)
{
    gpu_test::TestEngine te;
    if (!te.init(640, 360, false, true)) return;
    auto &engine = te.engine;
    auto &world = engine.world();
    CHECK(Scene::loadFromFile(engine, gpu_test::assetPath("scenes/lantern_vale.scene.json"), GENESIS_ASSET_DIR).ok);
    auto *body = world.getComponent<ECS::Body2DComponent>(world.findEntity("Scout"));
    auto *finish = world.getComponent<ECS::Body2DComponent>(world.findEntity("Finish"));
    CHECK(body && finish);
    if (!body || !finish) return;
    CHECK(engine.script().executeString(R"(
        local id = genesis.entity_find("Terrain")
        assert(world:find("Terrain").TileMap.columns == 48)
        assert(genesis.tile2d(id, 0, 11) == 1)
        assert(not genesis.tile2d(id, -1, 0, 1))
        assert(genesis.tile2d(id, 0, 11, 2) and genesis.tile2d(id, 0, 11) == 2)
        assert(genesis.tile2d(id, 0, 11, 1))
        local x, y = genesis.screen_to_world2d(0, 0)
        assert(math.abs(x) < 0.01 and math.abs(y) < 0.01)
    )"));
    gpu_test::Image image;
    CHECK(te.capture(image) && image.valid());
    CHECK(image.averageLuminance() > 0.2f && image.countAbove(.8f) > 500);
    engine.render().setSuppressPresentOverlays(true);
    auto step = [&](bool run, bool jump = false, bool restart = false) {
        auto &input = engine.input();
        input.injectKey(SDL_SCANCODE_D, run);
        input.injectKey(SDL_SCANCODE_SPACE, jump);
        input.injectKey(SDL_SCANCODE_R, restart);
        input.beginFrame();
        input.flushSyntheticEvents();
        world.update(1.f / 60);
        engine.render().immediate(Render::CameraEvent::Overlay).clear();
        engine.render().immediate(Render::CameraEvent::AfterPost).clear();
    };
    for (int i = 0; i < 30; ++i) step(false);
    CHECK(body->grounded);
    CHECK_NEAR(body->location().y, 484.f, .001);
    body->current.y = 760;
    step(false);
    CHECK(body->location().y < 470);
    const int jumps[] = {402, 880, 1450, 1880};
    int next = 0;
    for (int i = 0; i < 430; ++i)
    {
        const bool jump = next < 4 && body->location().x >= jumps[next];
        if (jump) ++next;
        step(true, jump);
    }
    CHECK(next == 4 && Game::overlaps(*body, *finish));
    CHECK_NEAR(body->speed.x, 0, .001);
    CHECK(Game::cameraView(world, {640, 360}, Game::activeCamera2D(world)).origin.x > 1000);
    const auto saved = Scene::saveToText(engine, GENESIS_ASSET_DIR);
    step(false, false, true);
    CHECK(body->location().x == 144 && body->location().y < 470);
    CHECK_EQ(engine.script().errorCount(), 0u);
    world.clear();
    CHECK(Scene::loadFromText(engine, saved, GENESIS_ASSET_DIR).ok);
    body = world.getComponent<ECS::Body2DComponent>(world.findEntity("Scout"));
    CHECK(body && body->location().x == 144 && !body->started);
}
