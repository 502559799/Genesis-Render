#include "test_framework.hpp"
#include "test_gpu_utils.hpp"

#include "animation/animation_components.hpp"
#include "navigation/behavior_tree.hpp"
#include "navigation/behavior_tree_system.hpp"
#include "navigation/nav_mesh.hpp"
#include "navigation/navigation_system.hpp"
#include "scene/scene_loader.hpp"

#include <cmath>

using namespace Genesis;
using namespace Genesis::Navigation;

TEST(navigation, navmesh_bake_carve_astar_smooth_and_json)
{
    NavMesh mesh;
    NavMeshBakeSettings cfg;
    cfg.cell_size = 0.5f;
    cfg.agent_radius = 0.35f;
    cfg.bounds_min = Math::Vec3(-6.0f, -1.0f, -6.0f);
    cfg.bounds_max = Math::Vec3( 6.0f,  4.0f,  6.0f);
    cfg.auto_bounds = false;
    CHECK(mesh.bakeFlat(cfg, 0.0f));
    CHECK(mesh.valid());
    CHECK(mesh.stats().walkable_cells == (uint32_t)(mesh.width() * mesh.depth()));

    // Straight open floor smooths down to 2 waypoints (start -> goal).
    std::vector<Math::Vec3> open_path;
    CHECK(mesh.findPath(Math::Vec3(-4.5f, 0, -4.5f), Math::Vec3(4.5f, 0, 4.5f), open_path));
    CHECK_EQ(open_path.size(), 2u);

    // Carve a central wall barrier blocking z = 0 from x = -3.5 to +3.5.
    DynamicObstacleVolume wall;
    wall.shape = DynamicObstacleVolume::Shape::Box;
    wall.center = Math::Vec3(0.0f, 1.0f, 0.0f);
    wall.half_extents = Math::Vec3(3.2f, 1.0f, 0.4f);
    wall.area_cost = 0.0f;
    DynamicObstacleVolume pillar;
    pillar.shape = DynamicObstacleVolume::Shape::Cylinder;
    pillar.center = Math::Vec3(4.5f, 1.0f, 2.0f);
    pillar.radius = 0.5f;
    pillar.height = 2.0f;
    pillar.area_cost = 0.0f;
    mesh.applyDynamicObstacles({wall, pillar});
    CHECK(mesh.stats().carved_cells > 20u);
    CHECK(!mesh.isWalkableWorld(Math::Vec3(0.0f, 0.0f, 0.0f)));

    // Path from south (0,0,-4) to north (0,0,+4) must route around the barrier (|x| > 3.2).
    std::vector<Math::Vec3> detour;
    bool partial = false;
    CHECK(mesh.findPath(Math::Vec3(0.0f, 0.0f, -4.0f), Math::Vec3(0.0f, 0.0f, 4.0f), detour, &partial));
    CHECK(!partial);
    CHECK(detour.size() >= 3u);
    bool went_around = false;
    for (const Math::Vec3 &pt : detour)
        if (std::fabs(pt.x) > 3.3f) went_around = true;
    CHECK(went_around);

    // JSON roundtrip preserves dimensions and walkable counts.
    NavMesh restored;
    std::string err;
    CHECK(restored.fromJson(mesh.toJson(), &err));
    CHECK_EQ(restored.width(), mesh.width());
    CHECK_EQ(restored.depth(), mesh.depth());
}

TEST(navigation, agent_movement_avoidance_and_dynamic_gate_repath)
{
    ECS::World world;
    auto *nav = world.scheduler().addSystem<NavigationSystem>(nullptr);

    ECS::Entity vol = world.createEntity("Vol");
    world.addComponent<ECS::TransformComponent>(vol);
    auto &nm = world.addComponent<ECS::NavMeshVolumeComponent>(vol);
    nm.settings.cell_size = 0.5f;
    nm.settings.agent_radius = 0.35f;
    nm.settings.bounds_min = Math::Vec3(-7.0f, -1.0f, -7.0f);
    nm.settings.bounds_max = Math::Vec3( 7.0f,  4.0f,  7.0f);
    nm.settings.auto_bounds = false;
    nm.nav_mesh = std::make_shared<NavMesh>();
    CHECK(nm.nav_mesh->bakeFlat(nm.settings, 0.0f));
    nm.dirty = false;

    // Two agents moving head-on from (-4,0,0) <-> (+4,0,0) with crowd avoidance enabled.
    ECS::Entity a = world.createEntity("AgentA");
    world.addComponent<ECS::TransformComponent>(a).position = Math::Vec3(-4.0f, 0.0f, 0.0f);
    {
        auto &ag_a = world.addComponent<ECS::NavAgentComponent>(a);
        ag_a.max_speed = 3.5f; ag_a.avoidance_enabled = true; ag_a.avoidance_radius = 0.65f;
    }

    ECS::Entity b = world.createEntity("AgentB");
    world.addComponent<ECS::TransformComponent>(b).position = Math::Vec3(4.0f, 0.0f, 0.0f);
    {
        auto &ag_b = world.addComponent<ECS::NavAgentComponent>(b);
        ag_b.max_speed = 3.5f; ag_b.avoidance_enabled = true; ag_b.avoidance_radius = 0.65f;
    }

    CHECK(nav->setAgentTarget(world, a, Math::Vec3(4.0f, 0.0f, 0.0f)));
    CHECK(nav->setAgentTarget(world, b, Math::Vec3(-4.0f, 0.0f, 0.0f)));

    float min_sep = 1e9f;
    for (int i = 0; i < 240; ++i)
    {
        world.update(1.0f / 60.0f);
        const auto pa = world.getComponent<ECS::TransformComponent>(a)->position;
        const auto pb = world.getComponent<ECS::TransformComponent>(b)->position;
        min_sep = std::min(min_sep, std::hypot(pa.x - pb.x, pa.z - pb.z));
    }
    CHECK(world.getComponent<ECS::NavAgentComponent>(a)->arrived);
    CHECK(world.getComponent<ECS::NavAgentComponent>(b)->arrived);
    CHECK(min_sep > 0.45f); // Reciprocal avoidance kept them separated while passing!

    // Dynamic obstacle gate dropped mid-path forces reroute around the gate.
    // Park Agent B out of the way so it doesn't occupy Agent A's detour goal.
    nav->stopAgent(world, b);
    world.getComponent<ECS::TransformComponent>(b)->position = Math::Vec3(-5.5f, 0.0f, 5.5f);
    ECS::Entity gate = world.createEntity("Gate");
    world.addComponent<ECS::TransformComponent>(gate).position = Math::Vec3(0.0f, 1.0f, 0.0f);
    auto &obs = world.addComponent<ECS::NavObstacleComponent>(gate);
    obs.half_extents = Math::Vec3(0.5f, 1.0f, 2.8f);
    obs.carve = true;

    CHECK(nav->setAgentTarget(world, a, Math::Vec3(-4.0f, 0.0f, 0.0f)));
    bool detoured_z = false;
    for (int i = 0; i < 320; ++i)
    {
        world.update(1.0f / 60.0f);
        const auto pa = world.getComponent<ECS::TransformComponent>(a)->position;
        if (std::fabs(pa.z) > 2.2f) detoured_z = true;
    }
    CHECK(detoured_z);
    CHECK(world.getComponent<ECS::NavAgentComponent>(a)->arrived);
}

TEST(navigation, behavior_tree_composites_decorators_conditions_actions_and_json)
{
    ECS::World world;
    ECS::Entity npc = world.createEntity("NPC");
    world.addComponent<ECS::TransformComponent>(npc).position = Math::Vec3(0.0f);
    auto &at = world.addComponent<ECS::AnimationTreeComponent>(npc);

    // Selector: [Sequence(BBCheck alert==true -> AnimTrigger "wave" -> SetBB done=true), Wait(0.25s)]
    auto root = std::make_shared<BTNode>(); root->type = BTNodeType::Selector; root->name = "Root";
    auto seq = std::make_shared<BTNode>(); seq->type = BTNodeType::Sequence; seq->name = "AlertSeq";
    auto chk = std::make_shared<BTNode>(); chk->type = BTNodeType::BBCheck; chk->name = "IsAlert";
    chk->bb_key = "alert"; chk->compare_op = "=="; chk->value = true;
    auto trig = std::make_shared<BTNode>(); trig->type = BTNodeType::AnimTrigger; trig->name = "Wave";
    trig->param_name = "wave";
    auto set_done = std::make_shared<BTNode>(); set_done->type = BTNodeType::SetBB; set_done->name = "MarkDone";
    set_done->bb_key = "done"; set_done->value = 42;
    seq->children = {chk, trig, set_done};

    auto cd = std::make_shared<BTNode>(); cd->type = BTNodeType::Cooldown; cd->name = "WaitCD"; cd->duration = 1.0f;
    auto wait = std::make_shared<BTNode>(); wait->type = BTNodeType::Wait; wait->name = "Wait02"; wait->duration = 0.2f;
    cd->children = {wait};

    auto inv = std::make_shared<BTNode>(); inv->type = BTNodeType::Inverter; inv->name = "Inv";
    auto cb = std::make_shared<BTNode>(); cb->type = BTNodeType::LuaCallback; cb->name = "CustomCB"; cb->param_name = "my_cb";
    inv->children = {cb};

    root->children = {seq, cd, inv};
    BehaviorTree tree;
    tree.name = "TestTree";
    tree.root = root;
    tree.blackboard.setBool("alert", false);
    tree.assignMissingIds();
    std::string err;
    CHECK(tree.validate(&err));

    int cb_calls = 0;
    BTTickContext ctx;
    ctx.world = &world;
    ctx.entity = npc;
    ctx.dt = 0.1f;
    ctx.custom_callback = [&](ECS::Entity, const std::string &fn, Blackboard &) {
        if (fn == "my_cb") { ++cb_calls; return BTStatus::Failure; }
        return BTStatus::Failure;
    };

    // Tick 1: alert is false -> enters Wait (0.1/0.2 -> Running)
    CHECK(tree.tick(ctx) == BTStatus::Running);
    CHECK_EQ(tree.activeLeafName(), std::string("Wait02"));
    // Tick 2: Wait completes (0.2/0.2 -> Success), Cooldown starts 1.0s
    CHECK(tree.tick(ctx) == BTStatus::Success);
    // Tick 3: Cooldown blocks Wait -> falls through to Inverter(LuaCallback -> Failure) -> Success!
    CHECK(tree.tick(ctx) == BTStatus::Success);
    CHECK_EQ(cb_calls, 1);

    // Set alert = true -> Selector preempts into AlertSeq, fires AnimTrigger("wave") & SetBB(done=42)!
    tree.blackboard.setBool("alert", true);
    CHECK(tree.tick(ctx) == BTStatus::Success);
    CHECK(at.tree.hasTrigger("wave"));
    CHECK_EQ(tree.blackboard.getInt("done", 0), 42);

    // JSON roundtrip & cycle rejection
    BehaviorTree restored;
    CHECK(btFromJson(btToJson(tree), restored, &err));
    CHECK_EQ(restored.name, std::string("TestTree"));
    CHECK_EQ(restored.blackboard.getInt("done", 0), 42);
    CHECK(restored.root && restored.root->children.size() == 3u);

    auto cyc = std::make_shared<BTNode>(); cyc->type = BTNodeType::Sequence;
    cyc->children.push_back(cyc);
    BehaviorTree bad; bad.root = cyc;
    CHECK(!bad.validate(&err));
}

TEST_GPU(navigation3d, navigation_bt_studio_maze_gate_avoidance_and_lua)
{
    gpu_test::TestEngine te;
    if (!te.init(320, 180, false, true)) { CHECK(false); return; }
    const std::string scene_path = gpu_test::assetPath("scenes/navigation_bt_studio.scene.json");
    const auto loaded = Scene::loadFromFile(te.engine, scene_path, GENESIS_ASSET_DIR);
    CHECK(loaded.ok);
    if (!loaded.ok) return;

    ECS::World &world = te.engine.world();
    ECS::Entity chaser = world.findEntity("Chaser_Gamma");
    ECS::Entity alpha = world.findEntity("Guard_Alpha");
    ECS::Entity gate = world.findEntity("DynamicGate");
    ECS::Entity vol = world.findEntity("NavMeshVolume");
    CHECK(chaser.valid() && alpha.valid() && gate.valid() && vol.valid());
    if (!chaser.valid() || !alpha.valid() || !gate.valid() || !vol.valid()) return;

    const Math::Vec3 start_chaser = world.getComponent<ECS::TransformComponent>(chaser)->position;
    // Advance 90 frames with DynamicGate CLOSED: NavMesh bakes, agents navigate around obstacles, BT ticks!
    for (int i = 0; i < 90; ++i) world.update(1.0f / 60.0f);

    const auto *nm = world.getComponent<ECS::NavMeshVolumeComponent>(vol);
    CHECK(nm && nm->nav_mesh && nm->nav_mesh->valid());
    CHECK(nm && nm->nav_mesh && nm->nav_mesh->stats().walkable_cells > 200u);
    CHECK(nm && nm->nav_mesh && nm->nav_mesh->stats().carved_cells > 0u);

    const Math::Vec3 mid_chaser = world.getComponent<ECS::TransformComponent>(chaser)->position;
    const float moved = std::hypot(mid_chaser.x - start_chaser.x, mid_chaser.z - start_chaser.z);
    CHECK(moved > 1.5f);
    const auto *cbt = world.getComponent<ECS::BehaviorTreeComponent>(chaser);
    CHECK(cbt && !cbt->active_node_name.empty());

    // Open DynamicGate and confirm NavMesh recarves cleanly with 0 carved cells.
    if (auto *obs = world.getComponent<ECS::NavObstacleComponent>(gate)) obs->carve = false;
    for (int i = 0; i < 35; ++i) world.update(1.0f / 60.0f);
    CHECK(nm && nm->nav_mesh && nm->nav_mesh->stats().carved_cells == 0u);

    te.engine.tick();
    CHECK(te.engine.collectScriptErrors().empty());
    CHECK(te.engine.navigation().activeAgents() >= 3u);
    CHECK(te.engine.behaviorTrees().activeTrees() >= 3u);

    gpu_test::Image img;
    CHECK(te.capture(img));
    CHECK(img.valid());
    const std::string out = std::string("/tmp/genesis_nav_bt_studio_") + RHI::backendTypeName(gpu_test::g_backend) + ".png";
    ResourceIO::writeImagePNG(out, img.width, img.height, img.rgba.data());
    GEN_LOG_INFO("[nav-bt] %s: agents=%u trees=%u moved=%.2fm luma=%.4f -> %s",
                 RHI::backendTypeName(gpu_test::g_backend), te.engine.navigation().activeAgents(),
                 te.engine.behaviorTrees().activeTrees(), moved, img.averageLuminance(), out.c_str());
    CHECK(img.averageLuminance() > 0.02f);
}
