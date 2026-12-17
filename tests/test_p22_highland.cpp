#include "test_gpu_utils.hpp"
#include "game/terrain.hpp"
#include "game/ui_layout.hpp"
#include "scene/scene_loader.hpp"
#include "scene/terrain_json.hpp"
#include <filesystem>
#include <cstring>

using namespace Genesis;
using namespace gpu_test;

namespace
{
    ECS::Entity body(ECS::World &world, ECS::ColliderShape shape, Math::Vec3 position, bool fixed = false)
    {
        auto e = world.createEntity("body");
        world.addComponent<ECS::TransformComponent>(e).setPosition(position);
        world.addComponent<ECS::RigidBodyComponent>(e).type = fixed ? ECS::BodyType::Static : ECS::BodyType::Dynamic;
        world.addComponent<ECS::ColliderComponent>(e).shape = shape;
        return e;
    }
}

TEST(p22_highland, seams_tree_placement_budget_and_eviction)
{
    ECS::World w;
    auto e = w.createEntity("terrain");
    auto &t = w.addComponent<ECS::Terrain3DComponent>(e);
    t.budget = 3;
    t.radius = 1;
    auto cam = w.createEntity("camera");
    w.addComponent<ECS::CameraComponent>(cam);
    auto &tr = w.addComponent<ECS::TransformComponent>(cam);
    Game::TerrainSystem stream;
    tr.setPosition({-.01f,4,0});
    stream.update(w,0);
    CHECK_EQ(t.center.first,-1);
    CHECK_EQ(t.loaded,3);
    CHECK_EQ(t.pending,6);
    for (int i=0;i<3;++i) stream.update(w,0);
    CHECK_EQ(t.visible_tiles,9);
    CHECK_EQ(t.loaded,0);
    auto a = t.resident.at({-1,0}).tile, b = t.resident.at({0,0}).tile;
    constexpr int N = ECS::TerrainTile::cells;
    for (int i=0;i<=N;++i)
    {
        const auto &v = a->surface.vertices[i*(N+1)+N];
        const auto &u = b->surface.vertices[i*(N+1)];
        CHECK(std::memcmp(v.position,u.position,sizeof(v.position))==0);
        CHECK(std::memcmp(v.normal,u.normal,sizeof(v.normal))==0);
    }
    CHECK(!a->trees.empty());
    for (const auto &tree : a->trees)
    {
        float x = tree.base.x+N, z = tree.base.z;
        CHECK_NEAR(tree.base.y,a->height(int(x),int(z),x-int(x),z-int(z)),.00001f);
    }
    for (int i=0;i<64;++i)
    {
        tr.setPosition({float(i*N),4,0});
        stream.update(w,0);
        CHECK(t.resident.size()<=9 && t.loaded<=3);
    }
    CHECK(t.total_evicted>150);
    tr.setPosition({-.01f,4,0});
    stream.update(w,0);
    auto again = t.resident.at({-1,0}).tile;
    CHECK(again != a && a->trees.size() == again->trees.size());
    CHECK(std::memcmp(a->surface.vertices.data(),again->surface.vertices.data(),a->surface.vertices.size()*sizeof(Vertex)) == 0);
    auto j = nlohmann::json(t);
    CHECK(!j.contains("resident") && j.get<ECS::Terrain3DComponent>().resident.empty());
    for (const auto &invalid : {R"({"radius":0})", R"({"budget":100})", R"({"seed":-1})", R"({"density":1.5})"})
    {
        bool rejected = false;
        try { (void)nlohmann::json::parse(invalid).get<ECS::Terrain3DComponent>(); }
        catch (const std::exception &) { rejected = true; }
        CHECK(rejected);
    }
}

TEST(p22_highland, jolt_queries_bounce_and_pinned_collision)
{
    ECS::World w;
    Physics::PhysicsSystem physics;
    physics.initialize(&w);
    Game::TerrainSystem stream;
    auto terrain = w.createEntity("terrain");
    auto &t = w.addComponent<ECS::Terrain3DComponent>(terrain);
    t.amplitude = 0;
    t.budget = 1;
    t.radius = 1;
    auto cam = w.createEntity("camera");
    w.addComponent<ECS::CameraComponent>(cam);
    w.addComponent<ECS::TransformComponent>(cam);
    auto ball = body(w,ECS::ColliderShape::Sphere,{5,3,5});
    w.getComponent<ECS::RigidBodyComponent>(ball)->restitution = .8f;
    auto tick = [&] { stream.update(w,0); physics.update(w,physics.settings().fixed_timestep); };
    tick();
    CHECK(std::string(physics.activeBackend())=="jolt");
    Physics::RayHit hit;
    CHECK(physics.rayCast(w,{4,4,4},{0,-1,0},8,hit));
    CHECK(hit.entity==terrain && hit.normal.y>.999f);
    CHECK_NEAR(hit.distance,4.f,.0001f);
    CHECK(physics.sweepSphere(w,{4,4,4},{4,-4,4},.5f,hit));
    CHECK_NEAR(hit.distance,3.5f,.001f);
    w.getComponent<ECS::TransformComponent>(cam)->setPosition({128,4,0});
    bool contact = false, bounced = false;
    float lowest = 10.f;
    for (int i=0;i<240;++i)
    {
        tick();
        for (const auto &c : physics.contacts())
            if ((c.a==ball && c.b==terrain) || (c.b==ball && c.a==terrain)) contact=true;
        lowest = std::min(lowest,w.getComponent<ECS::TransformComponent>(ball)->position.y);
        if (contact && w.getComponent<ECS::RigidBodyComponent>(ball)->linear_velocity.y>2) bounced=true;
    }
    CHECK(contact && bounced && lowest>.45f);
    CHECK_EQ(physics.terrainColliderCount(),10u);
    CHECK_EQ(t.visible_tiles,9);
    w.destroyEntity(ball);
    tick();
    CHECK_EQ(physics.terrainColliderCount(),9u);
    CHECK(!physics.rayCast(w,{4,4,4},{0,-1,0},8,hit));
    t.collision = false;
    tick();
    CHECK(std::string(physics.activeBackend())=="builtin");
    CHECK_EQ(physics.terrainColliderCount(),0u);
}

TEST(p22_highland, explicit_backend_masks_sensors_shapes_and_pause)
{
    ECS::World w;
    Physics::PhysicsSystem physics;
    physics.initialize(&w);
    physics.settings().backend = Physics::Backend::Jolt;
    const auto floor = body(w,ECS::ColliderShape::Plane,{0,0,0},true);
    const auto box = body(w,ECS::ColliderShape::Box,{0,2,0},true);
    const auto cylinder = body(w,ECS::ColliderShape::Capsule,{0,2,0});
    w.getComponent<ECS::ColliderComponent>(box)->is_trigger = true;
    auto *shape = w.getComponent<ECS::ColliderComponent>(cylinder);
    shape->height = 1.5f;
    shape->collision_mask = 0;
    physics.setPaused(true);
    physics.update(w,.1f);
    CHECK_EQ(physics.stepCount(),0u);
    physics.stepOnce(w);
    CHECK_EQ(physics.stepCount(),1u);
    CHECK_EQ(physics.triggerCount(),0u);
    shape->collision_mask = ~0u;
    physics.stepOnce(w);
    CHECK(physics.triggerCount()>0);
    physics.setPaused(false);
    for (int i=0;i<180;++i) physics.update(w,1.f/60);
    auto p = w.getComponent<ECS::TransformComponent>(cylinder)->position;
    CHECK_NEAR(p.y,.75f,.04f);
    Physics::RayHit ray;
    CHECK(physics.rayCast(w,{0,4,0},{0,-1,0},10,ray) && ray.entity==cylinder);
    CHECK(physics.rayCast(w,{3,4,0},{0,-1,0},10,ray) && ray.entity==floor);
    CHECK(physics.applyImpulse(w,cylinder,{0,4,0},p));
    physics.update(w,1.f/60);
    CHECK(w.getComponent<ECS::TransformComponent>(cylinder)->position.y>p.y);
    w.clear();
    physics.update(w,1.f/60);
    CHECK(!physics.rayCast(w,{0,4,0},{0,-1,0},10,ray));
}

namespace
{
    void saveCapture(const Image &image, const std::string &mode)
    {
        if (const char *dir = std::getenv("GENESIS_P22_CAPTURE_DIR"))
        {
            std::filesystem::create_directories(dir);
            const auto name = std::string(dir) + "/" + RHI::backendTypeName(g_backend) + "_" + mode + ".png";
            CHECK(ResourceIO::writeImagePNG(name, image.width, image.height, image.rgba.data()));
        }
    }

    void click(Engine &engine, const char *id)
    {
        auto &world = engine.world();
        auto *l = world.getComponent<ECS::UILayoutComponent>(Game::findUIEntity(world, id));
        CHECK(l && l->clip_rect.z > 0 && l->clip_rect.w > 0);
        if (!l) return;
        float x = l->clip_rect.x + l->clip_rect.z * 0.5f, y = l->clip_rect.y + l->clip_rect.w * 0.5f;
        engine.input().injectMouseMove(x, y);
        engine.input().injectMouseButton(0, true, x, y);
        CHECK(engine.tick());
        engine.input().injectMouseButton(0, false, x, y);
        CHECK(engine.tick());
    }
}

TEST_GPU(p22_highland, highland_ui_render_and_reload)
{
    TestEngine te;
    if (!te.init(960,540,false,true)) return;
    auto &engine = te.engine;
    auto &w = engine.world();
    auto &rs = engine.render();
    auto scene = Scene::loadFromFile(engine,assetPath("scenes/p22_highland.scene.json"),GENESIS_ASSET_DIR);
    CHECK_MSG(scene.ok,scene.error.c_str());
    if (!scene.ok) return;
    auto terrain = [&] { return w.getComponent<ECS::Terrain3DComponent>(w.findEntity("Highland")); };
    auto *t = terrain();
    CHECK(t);
    if (!t) return;
    auto warmup = [&](int frames) { for (int i=0; i<frames; ++i) CHECK(engine.tick()); };
    warmup(10);
    CHECK_EQ(t->visible_tiles,25);
    CHECK_EQ(t->pending,0);
    CHECK_EQ(rs.stats().terrain_tiles,25u);
    CHECK_EQ(rs.stats().terrain_uploads,0u);
    CHECK(rs.stats().vegetation_instances>0 && rs.stats().vegetation_far>0);
    CHECK_EQ(engine.physics().terrainColliderCount(),25u);
    const size_t meshes = rs.scene().meshCount();
    Physics::RayHit hit;
    CHECK(engine.physics().rayCast(w,{3.25f,15,4.4f},{0,-1,0},30,hit));
    CHECK(hit.entity==w.findEntity("Highland"));
    CHECK_NEAR(hit.point.y,t->resident.at({0,0}).tile->height(3,4,.25f,.4f),.001f);
    Image forest, bare, restored;
    CHECK(te.capture(forest));
    CHECK(forest.averageLuminance()>.05);
    saveCapture(forest,"forest");
    click(engine,"hill_trees");
    CHECK(te.capture(bare));
    saveCapture(bare,"bare");
    CHECK(!t->vegetation && !t->trees && !rs.stats().vegetation_instances);
    std::printf("  trees off/on: %.6f mean pixel delta\n",bare.meanAbsDifference(forest));
    CHECK(bare.meanAbsDifference(forest)>.012f);
    CHECK_EQ(rs.stats().terrain_uploads,0u);
    t->density = 4;
    click(engine,"hill_trees");
    CHECK_EQ(rs.stats().terrain_uploads,0u);
    CHECK(t->trees>0 && t->trees<200);
    t->density = 13;
    CHECK(t->vegetation && rs.stats().vegetation_instances>0);
    click(engine,"hill_east");
    warmup(2);
    CHECK_EQ(t->center.first,1);
    CHECK_EQ(t->total_evicted,5);
    CHECK_EQ(t->visible_tiles,25);
    click(engine,"hill_range");
    warmup(6);
    CHECK_EQ(t->radius,3);
    CHECK_EQ(t->visible_tiles,49);
    click(engine,"hill_range");
    CHECK_EQ(t->radius,2);
    for (int i=0;i<3;++i) click(engine,"hill_east");
    warmup(2);
    CHECK_EQ(t->center.first,4);
    CHECK(engine.physics().terrainColliderCount()>25);
    click(engine,"hill_drop");
    const auto ball = w.findEntity("Ball2");
    const auto *tr = w.getComponent<ECS::TransformComponent>(ball);
    CHECK(tr && tr->position.x>68 && tr->position.y>5);
    warmup(3);
    CHECK_EQ(engine.physics().terrainColliderCount(),25u);
    CHECK(te.capture(restored));
    saveCapture(restored,"east");
    CHECK(restored.meanAbsDifference(forest)>.025f);
    for (int i=0;i<4;++i) click(engine,"hill_west");
    warmup(2);
    CHECK_EQ(t->center.first,0);
    CHECK_EQ(rs.scene().meshCount(),meshes);
    CHECK_EQ(rs.stats().terrain_uploads,0u);
    rs.settings().gpu_driven_enabled = false;
    rs.settings().framegraph = false;
    CHECK(te.capture(restored));
    CHECK(restored.averageLuminance()>.05 && rs.stats().vegetation_instances>0);
    CHECK(engine.collectScriptErrors().empty());
    const auto old = nlohmann::json(*t);
    const auto text = Scene::saveToText(engine,GENESIS_ASSET_DIR);
    w.clear();
    CHECK(Scene::loadFromText(engine,text,GENESIS_ASSET_DIR).ok);
    CHECK(terrain() && old == nlohmann::json(*terrain()));
    CHECK(engine.physics().settings().backend == Physics::Backend::Jolt);
    warmup(8);
    CHECK_EQ(rs.stats().terrain_tiles,25u);
    w.clear();
    CHECK(Scene::loadFromText(engine,R"({"entities":[]})",GENESIS_ASSET_DIR).ok);
    CHECK(engine.tick());
    CHECK_EQ(rs.stats().terrain_tiles,0u);
    CHECK_EQ(engine.physics().terrainColliderCount(),0u);
    CHECK(std::string(engine.physics().activeBackend())=="builtin");
    CHECK(!engine.device()->deviceLost());
}
