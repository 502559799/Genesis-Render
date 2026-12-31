#include "test_framework.hpp"
#include "test_gpu_utils.hpp"
#include "game/ui_layout.hpp"
#include "scene/prefab.hpp"
#include "scene/scene_loader.hpp"
#include "scene/ui_layout_json.hpp"
#include "platform_layer/input_system.hpp"
#include "reflection/engine_bindings.hpp"
#include "script/script_system.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>

using namespace Genesis;
namespace fs = std::filesystem;

TEST(ui_prefab, anchors_flex_grid_and_scroll_clip)
{
    ECS::World world;
    const auto root = world.createEntity("Root");
    auto &rl = world.addComponent<ECS::UILayoutComponent>(root);
    rl.anchor_min = {0, 0};
    rl.anchor_max = {1, 1};
    rl.offset = {10, 20};
    rl.max_offset = {10, 20};
    rl.layout = ECS::UILayoutMode::Vertical;
    rl.padding = {10, 10};
    rl.spacing = 10;

    const auto top = world.createEntity("Top");
    world.setParent(top, root);
    auto &tl = world.addComponent<ECS::UILayoutComponent>(top);
    tl.size = {0, 60};
    tl.layout = ECS::UILayoutMode::Horizontal;
    tl.padding = {0, 0};
    tl.spacing = 10;

    const auto h1 = world.createEntity("H1");
    world.setParent(h1, top);
    auto &h1l = world.addComponent<ECS::UILayoutComponent>(h1);
    h1l.size = {100, 40};
    h1l.flex_grow = 1.0f;

    const auto h2 = world.createEntity("H2");
    world.setParent(h2, top);
    auto &h2l = world.addComponent<ECS::UILayoutComponent>(h2);
    h2l.size = {100, 40};
    h2l.flex_grow = 2.0f;

    const auto grid = world.createEntity("Grid");
    world.setParent(grid, root);
    auto &gl = world.addComponent<ECS::UILayoutComponent>(grid);
    gl.size = {0, 120};
    gl.flex_grow = 1.0f;
    gl.layout = ECS::UILayoutMode::Grid;
    gl.columns = 2;
    gl.padding = {8, 8};
    gl.spacing = 8;
    gl.scrollable = true;
    gl.clip_children = true;

    std::vector<ECS::Entity> cells;
    for (int i = 0; i < 10; ++i)
    {
        auto c = world.createEntity("Cell" + std::to_string(i));
        world.setParent(c, grid);
        auto &cl = world.addComponent<ECS::UILayoutComponent>(c);
        cl.size = {50, 80};
        cells.push_back(c);
    }

    Game::computeUILayout(world, {640, 360});
    const auto *r_after = world.getComponent<ECS::UILayoutComponent>(root);
    CHECK_NEAR(r_after->rect.x, 10.f, 0.01f);
    CHECK_NEAR(r_after->rect.y, 20.f, 0.01f);
    CHECK_NEAR(r_after->rect.z, 620.f, 0.01f);
    CHECK_NEAR(r_after->rect.w, 320.f, 0.01f);

    // Inner width of Root is 600. Top has two flex items with base 100 each + 10 gap => 390 extra split 1:2 (130, 260).
    const auto *h1_after = world.getComponent<ECS::UILayoutComponent>(h1);
    const auto *h2_after = world.getComponent<ECS::UILayoutComponent>(h2);
    CHECK_NEAR(h1_after->rect.z, 230.f, 0.01f);
    CHECK_NEAR(h2_after->rect.z, 360.f, 0.01f);
    CHECK_NEAR(h2_after->rect.x, h1_after->rect.x + h1_after->rect.z + 10.f, 0.01f);

    // Grid has 5 rows of 80px + 4*8 gaps = 432px > inner height (~214px), so scrolling clamps properly.
    auto *g_after = world.getComponent<ECS::UILayoutComponent>(grid);
    CHECK_NEAR(g_after->content_height, 432.f, 0.01f);
    g_after->scroll_y = 9999.f;
    Game::computeUILayout(world, {640, 360});
    g_after = world.getComponent<ECS::UILayoutComponent>(grid);
    CHECK_NEAR(g_after->scroll_y, g_after->content_height - g_after->inner_rect.w, 0.01f);
    // First row is scrolled completely above the clipped viewport, so its clip_rect height is 0.
    const auto *c0 = world.getComponent<ECS::UILayoutComponent>(cells[0]);
    CHECK_NEAR(c0->clip_rect.w, 0.f, 0.01f);
    const auto *c9 = world.getComponent<ECS::UILayoutComponent>(cells[9]);
    CHECK(c9->clip_rect.w > 10.f);
}

TEST(ui_prefab, json_validation_rtti_and_patch_diff)
{
    ECS::UILayoutComponent l;
    l.anchor_min = {0.1f, 0.2f};
    l.anchor_max = {0.9f, 0.8f};
    l.layout = ECS::UILayoutMode::Grid;
    l.align = ECS::UIAlign::Center;
    l.columns = 3;
    l.scrollable = true;
    const auto l_copy = nlohmann::json(l).get<ECS::UILayoutComponent>();
    CHECK(l_copy.layout == ECS::UILayoutMode::Grid && l_copy.columns == 3 && l_copy.scrollable);
    CHECK_NEAR(l_copy.anchor_max.x, 0.9f, 1e-4f);

    ECS::UIWidgetComponent w;
    w.kind = ECS::UIWidgetKind::Slider;
    w.id = "vol";
    w.min_value = 0.f;
    w.max_value = 100.f;
    w.value = 42.f;
    w.step = 2.f;
    const auto w_copy = nlohmann::json(w).get<ECS::UIWidgetComponent>();
    CHECK(w_copy.kind == ECS::UIWidgetKind::Slider && w_copy.id == "vol" && w_copy.value == 42.f);

    bool threw = false;
    try { (void)nlohmann::json({{"anchor_min", {0.8, 0}}, {"anchor_max", {0.2, 1}}}).get<ECS::UILayoutComponent>(); }
    catch (...) { threw = true; }
    CHECK(threw);

    threw = false;
    try { (void)nlohmann::json({{"kind", "unknown_widget"}}).get<ECS::UIWidgetComponent>(); }
    catch (...) { threw = true; }
    CHECK(threw);

    nlohmann::json base = {{"a", 1.0}, {"nested", {{"x", 10}, {"y", 20}}}};
    nlohmann::json live = {{"a", 1.00001}, {"nested", {{"x", 10}, {"y", 99}}}};
    const auto diff = Scene::diffJsonPatch(base, live);
    CHECK(diff.is_object() && !diff.contains("a") && diff["nested"]["y"] == 99);
    Scene::mergeJsonPatch(base, diff);
    CHECK(base["nested"]["y"] == 99 && base["nested"]["x"] == 10);

    Reflect::registerEngineTypes();
    CHECK(Reflect::Registry::instance().find("UILayout") != nullptr);
    CHECK(Reflect::Registry::instance().find("UIWidget") != nullptr);
    CHECK(Reflect::Registry::instance().find("PrefabInstance") != nullptr);
}

TEST_GPU(ui_prefab, hierarchy_preflight_and_scene_replacement)
{
    gpu_test::TestEngine te;
    if (!te.init(128, 128)) return;
    auto &engine = te.engine;
    auto &world = engine.world();
    const auto keep = world.createEntity("keep");
    const auto revision = world.hierarchyRevision();
    const auto initial_exposure = engine.render().settings().exposure;
    const auto cyclic = R"({"render":{"exposure":8},"entities":[
        {"name":"A","parent":"C"},{"name":"B","parent":"A"},{"name":"C","parent":"B"}]})";
    const auto failed = Scene::loadFromText(engine, cyclic, GENESIS_ASSET_DIR);
    CHECK(!failed.ok && failed.error.find("cyclic parent") != std::string::npos);
    CHECK(!Scene::loadFromText(engine, R"({"entities":[{"name":"A","parent":"A"}]})", GENESIS_ASSET_DIR).ok);
    CHECK_EQ(world.hierarchyRevision(), revision);
    CHECK_EQ(engine.render().settings().exposure, initial_exposure);

    const auto path = fs::temp_directory_path() /
        ("genesis_parent_cycle_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".scene.json");
    std::ofstream(path) << cyclic;
    engine.requestLoadScene(path.string());
    CHECK(engine.tick());
    CHECK(engine.lastSceneError().find("cyclic parent") != std::string::npos);
    CHECK(world.isAlive(keep) && world.entityCount() == 1);
    CHECK_EQ(world.hierarchyRevision(), revision);
    // A forward reference and a parent in the existing world must still resolve.
    const auto good = R"({"entities":[{"name":"C","parent":"B"},{"name":"B","parent":"keep"}]})";
    CHECK(Scene::loadFromText(engine, good, GENESIS_ASSET_DIR).ok);
    const auto b = world.findEntity("B");
    CHECK(world.parentOf(b) == keep && world.parentOf(world.findEntity("C")) == b);
    CHECK(Scene::saveToFile(engine, path.string(), GENESIS_ASSET_DIR));
    // Name-based references would resolve B's parent to itself on reload.
    world.setEntityName(b, "keep");
    std::string error;
    CHECK(!Scene::saveToFile(engine, path.string(), GENESIS_ASSET_DIR, "ambiguous", &error));
    CHECK(error.find("cyclic parent") != std::string::npos);
    world.clear();
    CHECK(Scene::loadFromFile(engine, path.string(), GENESIS_ASSET_DIR).ok);
    fs::remove(path);
    CHECK(!world.isAlive(keep) && !world.isAlive(b));
    const auto restored = world.findEntity("keep");
    CHECK(restored.valid() && world.parentOf(world.findEntity("B")) == restored);
    CHECK(world.parentOf(world.findEntity("C")) == world.findEntity("B"));
    world.destroyEntity(restored);
    CHECK_EQ(world.entityCount(), (size_t)0);
}

TEST_GPU(ui_prefab, scene_rejects_invalid_ui_and_prefab_before_mutation)
{
    gpu_test::TestEngine te;
    if (!te.init(128, 128)) return;
    auto &world = te.engine.world();
    const auto keep = world.createEntity("keep");
    for (const char *bad : {
        "null", R"({"entities":{}})", R"({"entities":[null]})",
        R"({"version":2,"entities":[{"name":"x","components":{"ui_layout":{"anchor_min":[0.9,0],"anchor_max":[0.1,1]}}}]})",
        R"({"version":2,"entities":[{"name":"x","components":{"ui_layout":{"layout":"bogus"}}}]})",
        R"({"version":2,"entities":[{"name":"x","components":{"ui_widget":{"kind":"not_a_widget"}}}]})",
        R"({"version":2,"entities":[{"name":"x","components":{"ui_widget":{"min_value":10,"max_value":2}}}]})",
        R"({"version":2,"entities":[{"name":"x","prefab":{"source":""}}]})",
        R"({"version":2,"entities":[{"name":"x","prefab":{"source":"prefabs/does_not_exist.prefab.json","overrides":123}}]})"})
    {
        bool applied = false;
        CHECK(!Scene::loadFromText(te.engine, bad, GENESIS_ASSET_DIR, "invalid", [&] { applied = true; }).ok);
        CHECK(!applied && world.isAlive(keep));
    }
}

TEST_GPU(ui_prefab, scissor_clipping_across_all_backends)
{
    gpu_test::TestEngine te;
    if (!te.init(256, 128)) return;
    auto &world = te.engine.world();

    const auto bg = world.createEntity("BG");
    auto &bgl = world.addComponent<ECS::UILayoutComponent>(bg);
    bgl.anchor_min = {0, 0}; bgl.anchor_max = {1, 1}; bgl.padding = {0, 0};
    auto &bgw = world.addComponent<ECS::UIWidgetComponent>(bg);
    bgw.kind = ECS::UIWidgetKind::Panel;
    bgw.bg_color = {0.05f, 0.05f, 0.08f, 1.0f};
    bgw.border_width = 0.0f;

    // Clipped box in top-left quadrant: x=[16, 116], y=[16, 76].
    const auto clip = world.createEntity("Clip");
    world.setParent(clip, bg);
    auto &cl = world.addComponent<ECS::UILayoutComponent>(clip);
    cl.offset = {16, 16};
    cl.size = {100, 60};
    cl.padding = {0, 0};
    cl.clip_children = true;

    // Bright green child extends far right & down to x=[16, 236], y=[16, 116].
    const auto child = world.createEntity("OverflowChild");
    world.setParent(child, clip);
    auto &chl = world.addComponent<ECS::UILayoutComponent>(child);
    chl.offset = {0, 0};
    chl.size = {220, 100};
    auto &chw = world.addComponent<ECS::UIWidgetComponent>(child);
    chw.kind = ECS::UIWidgetKind::Panel;
    chw.bg_color = {0.1f, 0.95f, 0.2f, 1.0f};
    chw.border_width = 0.0f;

    gpu_test::Image img;
    CHECK(te.capture(img) && img.valid());
    uint8_t r, g, b, a;
    // Inside clip rect (x=60, y=40): must be bright green.
    img.at(60, 40, r, g, b, a);
    CHECK(g > 180 && r < 80);
    // Outside right of clip rect (x=180, y=40): must remain dark background.
    img.at(180, 40, r, g, b, a);
    CHECK(g < 40);
    // Outside bottom of clip rect (x=60, y=100): verifies OpenGL Y-flip matches Vulkan/Metal/WebGPU.
    img.at(60, 100, r, g, b, a);
    CHECK(g < 40);
}

TEST_GPU(ui_prefab, prefab_save_overrides_apply_revert_unpack_and_cycle_guard)
{
    gpu_test::TestEngine te;
    if (!te.init(320, 180)) return;
    auto &engine = te.engine;
    auto &world = engine.world();

    const auto tmp = fs::temp_directory_path() /
                     ("genesis_prefab_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(tmp / "prefabs");
    const std::string root_dir = tmp.string();

    // 1. Build an authored UI card subtree and save it as a `.prefab.json`.
    const auto proto = world.createEntity("Card");
    auto &pl = world.addComponent<ECS::UILayoutComponent>(proto);
    pl.size = {200, 90};
    pl.layout = ECS::UILayoutMode::Vertical;
    auto &pw = world.addComponent<ECS::UIWidgetComponent>(proto);
    pw.kind = ECS::UIWidgetKind::Panel;
    pw.bg_color = {0.1f, 0.2f, 0.3f, 1.0f};

    const auto lbl = world.createEntity("Title");
    world.setParent(lbl, proto);
    world.addComponent<ECS::UILayoutComponent>(lbl).size = {180, 30};
    auto &lw = world.addComponent<ECS::UIWidgetComponent>(lbl);
    lw.kind = ECS::UIWidgetKind::Label;
    lw.text = "Default";

    const std::string prefab_file = (tmp / "prefabs" / "card.prefab.json").string();
    std::string err;
    CHECK(Scene::savePrefabToFile(engine, proto, prefab_file, root_dir, "Card", &err));
    world.clear();

    // 2. Instantiate two linked instances with distinct overrides.
    const auto a = Scene::instantiatePrefabFromFile(
        engine, "prefabs/card.prefab.json", root_dir, ECS::nullEntity(), "CardA",
        nlohmann::json{{"Title", {{"ui_widget", {{"text", "Alpha"}}}}}});
    const auto b = Scene::instantiatePrefabFromFile(
        engine, "prefabs/card.prefab.json", root_dir, ECS::nullEntity(), "CardB",
        nlohmann::json{{"Title", {{"ui_widget", {{"text", "Beta"}}}}}});
    CHECK(a.ok && b.ok && a.root.valid() && b.root.valid());
    const auto a_title = Scene::findPrefabMember(world, a.root, "Title");
    const auto b_title = Scene::findPrefabMember(world, b.root, "Title");
    CHECK(a_title.valid() && b_title.valid());
    CHECK_EQ(world.getComponent<ECS::UIWidgetComponent>(a_title)->text, std::string("Alpha"));
    CHECK_EQ(world.getComponent<ECS::UIWidgetComponent>(b_title)->text, std::string("Beta"));

    // 3. computePrefabOverrides only records actual diffs, not default fields.
    const auto ov_a = Scene::computePrefabOverrides(engine, a.root, root_dir);
    CHECK(ov_a.is_object() && ov_a.size() == 1u && ov_a.contains("Title"));
    CHECK_EQ(ov_a["Title"]["components"]["ui_widget"]["text"].get<std::string>(), std::string("Alpha"));

    // 4. Modify bg_color on CardA and Apply to Prefab -> CardB inherits new bg_color while keeping "Beta".
    world.getComponent<ECS::UIWidgetComponent>(a.root)->bg_color = {0.8f, 0.2f, 0.1f, 1.0f};
    CHECK(Scene::applyInstanceToPrefab(engine, a.root, root_dir, &err));
    const auto b_reloaded = world.findEntity("CardB");
    CHECK(b_reloaded.valid());
    CHECK_NEAR(world.getComponent<ECS::UIWidgetComponent>(b_reloaded)->bg_color.r, 0.8f, 0.01f);
    const auto b_title2 = Scene::findPrefabMember(world, b_reloaded, "Title");
    CHECK(b_title2.valid() && world.getComponent<ECS::UIWidgetComponent>(b_title2)->text == "Beta");

    // 5. Revert CardB -> restores "Alpha" (the newly applied prefab template title).
    ECS::Entity b_handle = b_reloaded;
    CHECK(Scene::revertInstanceFromPrefab(engine, b_handle, root_dir, &err));
    const auto b_title3 = Scene::findPrefabMember(world, b_handle, "Title");
    CHECK(b_title3.valid() && world.getComponent<ECS::UIWidgetComponent>(b_title3)->text == "Alpha");

    // 6. Scene save/reload roundtrip preserves prefab links without duplicating owned children.
    world.getComponent<ECS::UIWidgetComponent>(b_title3)->text = "SavedOverride";
    const std::string scene_text = Scene::saveToText(engine, root_dir, "PrefabScene");
    const auto scene_doc = nlohmann::json::parse(scene_text);
    CHECK_EQ(scene_doc["entities"].size(), 2u);
    world.clear();
    CHECK(Scene::loadFromText(engine, scene_text, root_dir).ok);
    const auto b_after = world.findEntity("CardB");
    CHECK(b_after.valid() && world.hasComponent<ECS::PrefabInstanceComponent>(b_after));
    const auto bt_after = Scene::findPrefabMember(world, b_after, "Title");
    CHECK(bt_after.valid() && world.getComponent<ECS::UIWidgetComponent>(bt_after)->text == "SavedOverride");

    // 7. Unpack turns CardA into independent scene nodes.
    const auto a_after = world.findEntity("CardA");
    CHECK(Scene::unpackPrefab(world, a_after));
    CHECK(!world.hasComponent<ECS::PrefabInstanceComponent>(a_after));
    const auto at_after = Scene::findPrefabMember(world, a_after, "Title");
    CHECK(at_after.valid() && !world.hasComponent<ECS::PrefabMemberComponent>(at_after));

    // 8. Cyclic prefab reference (cyc_a -> cyc_b -> cyc_a) is rejected cleanly.
    {
        std::ofstream(tmp / "prefabs" / "cyc_a.prefab.json")
            << R"({"prefab_version":1,"name":"A","entities":[{"name":"A"},{"name":"B","parent":"A","prefab":{"source":"prefabs/cyc_b.prefab.json"}}]})";
        std::ofstream(tmp / "prefabs" / "cyc_b.prefab.json")
            << R"({"prefab_version":1,"name":"B","entities":[{"name":"B"},{"name":"A","parent":"B","prefab":{"source":"prefabs/cyc_a.prefab.json"}}]})";
        const auto cyc = Scene::instantiatePrefabFromFile(engine, "prefabs/cyc_a.prefab.json", root_dir);
        CHECK(!cyc.ok && cyc.error.find("cyclic") != std::string::npos);
    }

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_GPU(ui_prefab, command_deck_interactive_widgets_and_playthrough)
{
    gpu_test::TestEngine te;
    if (!te.init(960, 540, false, true)) return;
    auto &engine = te.engine;
    auto &world = engine.world();
    CHECK(Scene::loadFromFile(engine, gpu_test::assetPath("scenes/ui_prefab_studio.scene.json"), GENESIS_ASSET_DIR).ok);

    // Capture frame 1 and verify non-black rendered UI across all 4 backends.
    gpu_test::Image img;
    CHECK(te.capture(img) && img.valid());
    CHECK(img.averageLuminance() > 0.06f && img.countAbove(0.55f) > 500);

    auto centerOf = [&](const std::string &id) -> Math::Vec2 {
        const auto e = Game::findUIEntity(world, id);
        const auto *l = world.getComponent<ECS::UILayoutComponent>(e);
        return l ? Math::Vec2(l->clip_rect.x + l->clip_rect.z * 0.5f, l->clip_rect.y + l->clip_rect.w * 0.5f)
                 : Math::Vec2(-1, -1);
    };
    auto stepFrame = [&]() {
        engine.input().beginFrame();
        engine.input().flushSyntheticEvents();
        world.update(1.0f / 60.0f);
    };
    auto clickId = [&](const std::string &id) {
        const auto c = centerOf(id);
        CHECK(c.x > 0 && c.y > 0);
        engine.input().injectMouseMove(c.x, c.y);
        engine.input().injectMouseButton(0, true, c.x, c.y);
        stepFrame();
        engine.input().injectMouseButton(0, false, c.x, c.y);
        stepFrame();
    };

    engine.render().setSuppressPresentOverlays(true);
    stepFrame();

    // 1. Toggle switch flips checked state and updates Shield card.
    const auto shield_e = Game::findUIEntity(world, "shield_toggle");
    CHECK(world.getComponent<ECS::UIWidgetComponent>(shield_e)->checked == true);
    clickId("shield_toggle");
    CHECK(world.getComponent<ECS::UIWidgetComponent>(shield_e)->checked == false);
    CHECK_EQ(world.getComponent<ECS::UIWidgetComponent>(world.findEntity("CardShield/Metric"))->text,
             std::string("STANDBY 48%"));

    // 2. Slider click near right side raises power above 80.
    {
        const auto sl_e = Game::findUIEntity(world, "power_slider");
        const auto *sl_l = world.getComponent<ECS::UILayoutComponent>(sl_e);
        const float tx = sl_l->rect.x + sl_l->rect.z * 0.90f;
        const float ty = sl_l->rect.y + sl_l->rect.w * 0.5f;
        engine.input().injectMouseMove(tx, ty);
        engine.input().injectMouseButton(0, true, tx, ty);
        stepFrame();
        engine.input().injectMouseButton(0, false, tx, ty);
        stepFrame();
        CHECK(world.getComponent<ECS::UIWidgetComponent>(sl_e)->value > 80.f);
    }

    // 3. TextInput focus, backspace, UTF-8 text entry and Enter submit.
    clickId("squad_input");
    const auto inp_e = Game::findUIEntity(world, "squad_input");
    CHECK(world.getComponent<ECS::UIWidgetComponent>(inp_e)->focused);
    for (int i = 0; i < 8; ++i)
    {
        engine.input().injectKey(SDL_SCANCODE_BACKSPACE, true);
        stepFrame();
        engine.input().injectKey(SDL_SCANCODE_BACKSPACE, false);
        stepFrame();
    }
    engine.input().injectText("ORION");
    engine.input().injectKey(SDL_SCANCODE_RETURN, true);
    stepFrame();
    engine.input().injectKey(SDL_SCANCODE_RETURN, false);
    stepFrame();
    CHECK_EQ(world.getComponent<ECS::UIWidgetComponent>(inp_e)->text, std::string("ORION"));
    CHECK(world.getComponent<ECS::UIWidgetComponent>(Game::findUIEntity(world, "header_badge"))->text.find("ORION") !=
          std::string::npos);

    // 4. Spawn dynamic mission prefab via button + wheel scroll MissionScroll.
    const auto scroll_e = world.findEntity("MissionScroll");
    const size_t before_rows = world.childrenOf(scroll_e).size();
    clickId("spawn_mission");
    CHECK_EQ(world.childrenOf(scroll_e).size(), before_rows + 1u);

    const auto sc = centerOf("MissionScroll");
    engine.input().injectMouseMove(sc.x, sc.y);
    engine.input().injectWheel(-4.0f);
    stepFrame();
    CHECK(world.getComponent<ECS::UILayoutComponent>(scroll_e)->scroll_y > 10.f);

    // 5. Reset button restores deck state cleanly with zero script errors.
    clickId("reset_deck");
    CHECK(world.getComponent<ECS::UIWidgetComponent>(shield_e)->checked == true);
    CHECK_NEAR(world.getComponent<ECS::UILayoutComponent>(scroll_e)->scroll_y, 0.f, 0.01f);
    CHECK_EQ(engine.script().errorCount(), 0u);
}
