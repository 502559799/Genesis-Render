/*
 * Genesis Render Editor - Standalone Core, Bridge, Material & .gpkg Roundtrip Test Suite
 *
 * Covers:
 *   1. Hierarchy cycle guard, recursive tree visibility, world->local TRS math & Undo/Redo jumpTo/dirty
 *   2. Dynamic addition, `[X]` removal & JSON Undo/Redo across all ECS component descriptors
 *   3. 6 Procedural primitives (including Cylinder & Capsule) + Unique Material isolation + 5 texture slots
 *   4. Single-source AssetPipelineBridge VFS browsing & sidecar `.import` roundtrip
 *   5. Mixed 2D + 3D scene `.gpkg` zero-error export & runtime `Scene::loadFromFile` verification
 *   6. Exact 1:1 `3d particles` replica `.gpkg` export, runtime reload & parameter parity verification
 *   7. Standalone game scripts, transitive require() modules & script-only assets
 *   8. Switch Studio projects A -> B -> A on one graphics device
 *   9. Game preview audio and script suspension
 *  10. Game clock, physics, animation, particles and independent editor playback
 */
#include "editor/bridge/asset_pipeline_bridge.hpp"
#include "editor/bridge/package_exporter.hpp"
#include "editor/bridge/scene_io_bridge.hpp"
#include "editor/core/component_registry.hpp"
#include "editor/core/editor_commands.hpp"
#include "editor/core/editor_meta.hpp"
#include "editor/core/game_studio.hpp"
#include "editor/core/scene_templates.hpp"
#include "editor/core/selection_manager.hpp"
#include "editor/core/undo_redo_manager.hpp"
#include "editor/ui/editor_app.hpp"
#include "editor/ui/scene_tree_dock.hpp"
#include "debug/profiler.hpp"
#include "animation/animation_system.hpp"
#include "animation/animation_io.hpp"
#include "animation/skeleton.hpp"
#include "navigation/navigation_system.hpp"
#include "navigation/behavior_tree_system.hpp"
#include "game/terrain.hpp"
#include "audio/audio.hpp"
#include "game/game_ui.hpp"
#include "game/project_manifest.hpp"
#include "particles/particle_system.hpp"
#include "particles/vfx_asset.hpp"
#include "resource/asset_package.hpp"
#include "renderer/material_graph.hpp"
#include "scene/scene_loader.hpp"
#include "game/world_2d.hpp"
#include "game/ui_layout.hpp"
#include "scene/prefab.hpp"
#include "script/js_system.hpp"
#include "vision/vision_components.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using namespace Genesis;
using namespace Genesis::Editor;

namespace
{
    int g_failures = 0;
    int g_checks = 0;

#define ED_CHECK(expr)                                                                         \
    do                                                                                         \
    {                                                                                          \
        ++g_checks;                                                                            \
        if (!(expr))                                                                           \
        {                                                                                      \
            ++g_failures;                                                                      \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #expr);             \
        }                                                                                      \
    } while (0)

    std::string findAssetDir()
    {
        const char *cands[] = {GENESIS_ASSET_DIR, "assets", "../assets", "../../assets"};
        for (const char *c : cands)
        {
            if (c && fs::exists(c) && fs::is_directory(c))
                return fs::weakly_canonical(c).string();
        }
        return "assets";
    }

    RHI::BackendType headlessTestBackend()
    {
#if defined(__APPLE__)
        return RHI::BackendType::Metal;
#else
        return RHI::BackendType::OpenGL;
#endif
    }
} // namespace

int main()
{
    {
        if (!Profile::tracyConnected())
        {
            int evaluated = 0;
            GS_ZONE_DYNAMIC(std::string("inactive") + std::to_string(++evaluated));
            ED_CHECK(evaluated == 0);
            Profile::Capture disabled;
            ED_CHECK(!Profile::current);
        }
        FrameHistory history;
        history.threshold = 25.f;
        auto first = std::make_shared<FrameSample>();
        first->index = 1;
        first->workspace = "3D";
        first->wall_ms = -1;
        first->gpu = std::make_shared<Profile::GPU>();
        {
            Profile::Capture capture(first);
            {
                Profile::Capture nested;
                ED_CHECK(Profile::current == first.get());
            }
            ED_CHECK(Profile::current == first.get());
            Profile::Scope upload(GS_PROFILE_SITE(Upload), 128);
            for (unsigned i = 0; i <= Profile::maxPasses; ++i)
            {
                first->beginPass("test", 7);
                Profile::measure(GS_PROFILE_SITE(TransferWait), [] {});
                first->endPass();
            }
        }
        ED_CHECK(!Profile::current);
        ED_CHECK(first->wall_ms >= first->counters[Profile::Upload].ms);
        first->wall_ms = 25;
        ED_CHECK(first->dropped == 1 && first->passes.size() == Profile::maxPasses);
        ED_CHECK(first->counters[Profile::Upload].units == 128);
        ED_CHECK(first->counters[Profile::TransferWait].calls == Profile::maxPasses + 1);
        ED_CHECK(first->json()["gpu_ms"].is_null() && first->json()["gpu_state"] == "pending");
        history.append(first);
        history.pinned = first;
        history.threshold = 30;
        for (unsigned i = 0; i < 350; ++i)
        {
            auto f = std::make_shared<FrameSample>();
            f->index = i + 2;
            f->wall_ms = i;
            f->workspace = "Pipeline";
            history.append(f);
        }
        ED_CHECK(history.recent.size() == 300 && history.slow.size() == 32);
        ED_CHECK(history.last_3d_slow == first && history.selected() == first && first->slow());
        ED_CHECK(history.worst->wall_ms == 349 && history.recent.front()->index == 52);
        first->gpu->ms = 4.5;
        first->gpu->passes[0] = 2.1;
        first->gpu->ready.store(true);
        auto row = history.selected()->json();
        ED_CHECK(row["gpu_ms"] == 4.5 && row["passes"][0]["gpu_ms"] == 2.1);
        history.pinned.reset();
        ED_CHECK(history.selected()->index == 351 && !history.selected()->result());
        history.clear();
        ED_CHECK(history.slow.empty() && !history.selected() && !history.last_3d_slow && !history.worst);
    }
    const std::string asset_root = findAssetDir();
    std::printf("[GenesisEditorTests] Starting test suite (assets = %s)...\n", asset_root.c_str());

    Engine engine;
    EngineConfig cfg;
    cfg.app_name = "GenesisEditorTests";
    cfg.backend = headlessTestBackend();
    cfg.width = 640;
    cfg.height = 360;
    cfg.headless = true;
    cfg.fixed_delta_time = 1.f / 60.f;
    cfg.enable_ui = false;
    cfg.quit_on_escape = false;
    if (!engine.initialize(cfg))
    {
        std::fprintf(stderr, "[GenesisEditorTests] Failed to initialize headless Engine\n");
        return 1;
    }
    if (engine.hasAssets())
        engine.assets().mountRoot(asset_root);

    UidGenerator uids;
    SelectionManager selection;
    UndoRedoManager undo;
    AssetPipelineBridge vfs(&engine);
    vfs.bind(&engine);

    // -----------------------------------------------------------------------
    // 1. Hierarchy cycle protection, visibility propagation, TRS & Undo/Redo
    // -----------------------------------------------------------------------
    {
        SceneTemplates::resetSceneClean(engine, uids);
        ECS::World &w = engine.world();

        ECS::Entity a = w.createEntity("ParentA");
        w.addComponent<ECS::TransformComponent>(a).setPosition(Math::Vec3(10.0f, 0.0f, 0.0f));
        w.addComponent<EditorMetaComponent>(a).uid = uids.next();

        ECS::Entity b = w.createEntity("ChildB");
        w.addComponent<ECS::TransformComponent>(b).setPosition(Math::Vec3(2.0f, 3.0f, 0.0f));
        w.addComponent<EditorMetaComponent>(b).uid = uids.next();
        w.setParent(b, a);

        ED_CHECK(wouldCreateCycle(w, a, b) == true);
        ED_CHECK(wouldCreateCycle(w, a, a) == true);
        ED_CHECK(wouldCreateCycle(w, b, a) == false);

        // World matrix & inverse parent writeback
        const Math::Mat4 wb = computeEntityWorldMatrix(w, b);
        ED_CHECK(std::fabs(wb.translation().x - 12.0f) < 1e-4f);
        setEntityWorldTRS(w, b, Math::Vec3(15.0f, 4.0f, -2.0f), Math::Quat::identity(), Math::Vec3(1.0f));
        ED_CHECK(std::fabs(w.getComponent<ECS::TransformComponent>(b)->position.x - 5.0f) < 1e-4f);

        // Media on a Node3D use the component, not the fallback CanvasItem fields.
        auto &video = w.addComponent<ECS::VideoComponent>(b);
        video.screen_position = Math::Vec3(25.f, 35.f, 7.f);
        video.size = 320.f;
        video.rotation_degrees = -30.f;
        video.z_index = -5;
        video.tint = Math::Color(0.25f, 1.f, 1.f, 0.5f);
        auto &sprite = w.addComponent<ECS::SpriteAnimationComponent>(b);
        sprite.visible = false;
        CanvasItem2D item;
        ED_CHECK(readCanvasItem2D(w, b, item) && item.source == CanvasSource::Video);
        ED_CHECK(item.transform.position == Math::Vec2(25.f, 35.f));
        ED_CHECK(item.extent(16.f / 9.f) == Math::Vec2(320.f, 180.f));
        ED_CHECK(item.transform.rotation_degrees == -30.f && item.z_index == -5);
        ED_CHECK(item.tint.r == 0.25f && item.tint.a == 0.5f);
        const auto original_canvas_pos = metaOf(w, b)->canvas_pos;
        setCanvasTransform2D(w, b, item.source, {{80.f, 45.f}, {400.f, 0.f}, 12.f});
        ED_CHECK(video.screen_position.x == 80.f && video.screen_position.y == 45.f && video.screen_position.z == 7.f);
        ED_CHECK(video.size == 400.f && video.rotation_degrees == 12.f);
        ED_CHECK(metaOf(w, b)->canvas_pos == original_canvas_pos && metaOf(w, b)->kind == EditorNodeKind::Node3D);

        // Both parent and local eye switches are independent from component visibility.
        metaOf(w, a)->visible = false;
        syncVisibilityRecursive(w, a);
        ED_CHECK(isVisibleInTree(w, b) == false);
        ED_CHECK(!video.tree_visible && video.visible && !sprite.tree_visible && !sprite.visible);
        ED_CHECK(!readCanvasItem2D(w, b, item));
        metaOf(w, a)->visible = true;
        syncVisibilityRecursive(w, a);
        ED_CHECK(isVisibleInTree(w, b) == true);
        ED_CHECK(video.tree_visible && video.visible && sprite.tree_visible && !sprite.visible);
        metaOf(w, b)->visible = false;
        syncAllVisibility(w);
        ED_CHECK(!video.tree_visible && video.visible && !sprite.tree_visible && !sprite.visible);
        metaOf(w, b)->visible = true;
        syncVisibilityRecursive(w, b);
        video.screen_space = false;
        ED_CHECK(!readCanvasItem2D(w, b, item));
        sprite.visible = true;
        ED_CHECK(readCanvasItem2D(w, b, item) && item.source == CanvasSource::Sprite);
        setCanvasTransform2D(w, b, item.source, {{15.f, 20.f}, {128.f, 0.f}, 90.f});
        ED_CHECK(sprite.screen_position.x == 15.f && sprite.size == 128.f && sprite.rotation_degrees == 90.f);
        ED_CHECK(video.screen_position.x == 80.f && video.size == 400.f);
        const auto snap = SceneIoBridge::serializeEntitySubtree(engine, b, asset_root);
        const auto dup = SceneIoBridge::instantiateEntitySubtree(engine, snap, asset_root, uids, false);
        ED_CHECK(readCanvasItem2D(w, dup, item) && item.transform.position == Math::Vec2(39.f, 44.f));
        ED_CHECK(item.transform.rotation_degrees == 90.f && item.extent(2.f) == Math::Vec2(128.f, 64.f));

        // UndoRedo save-point tracking & jumpTo
        int val = 0;
        undo.clear();
        undo.markSaved();
        ED_CHECK(!undo.isDirty());
        undo.push("Step 1", [&]() { val = 0; }, [&]() { val = 1; });
        val = 1;
        undo.push("Step 2", [&]() { val = 1; }, [&]() { val = 2; });
        val = 2;
        ED_CHECK(undo.isDirty());
        undo.markSaved();
        ED_CHECK(!undo.isDirty());
        undo.jumpTo(0);
        ED_CHECK(val == 0);
        ED_CHECK(undo.isDirty());
        undo.jumpTo(2);
        ED_CHECK(val == 2);
        ED_CHECK(!undo.isDirty());
    }

    // GS-2. Use the same VFS import and create command as a drop into the 3D viewport.
    {
        using GS = ECS::GaussianSplatComponent;
        SceneTemplates::resetSceneClean(engine, uids);
        const auto previous_dir = engine.config().asset_dir;
        const auto previous_settings = engine.render().settings();
        const auto temp = fs::temp_directory_path() / ("genesis_gs2_" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
        const auto root = (temp / "project").string();
        fs::create_directories(root);
        engine.setAssetDir(root);
        engine.assets().mountRoot(root);
        std::string error;
        const auto path = vfs.importExternalFile(ResourceIO::joinPath(asset_root, "splats/genesis_gaussians.ply"),
                                                 true, "", &error);
        ED_CHECK(path == "res://splats/genesis_gaussians.ply");
        const auto source = vfs.toPhysical(path);
        ED_CHECK(engine.assets().reimport(path, &error));
        const auto *record = engine.assets().findAsset(path);
        ED_CHECK(record && record->import_type == Assets::ImportResourceType::GaussianSplat &&
                 record->metadata.value("splat_count", 0) == 12000);

        auto &world = engine.world();
        const auto camera = world.createEntity("MainCamera");
        world.addComponent<ECS::TransformComponent>(camera).setPosition({0, 1.8f, 6});
        world.addComponent<EditorMetaComponent>(camera).uid = uids.next();
        world.addComponent<ECS::CameraComponent>(camera);
        engine.render().settings().show_skybox = false;
        selection.selectEntity(world, camera);
        SceneTreeDock tree;
        tree.initialize(&engine, &uids, &selection, &undo);
        tree.setAssetRoot(root);
        undo.clear();
        auto e = tree.createGaussianSplat(source, {.25f, 0, 0});
        const auto uid = uidOf(world, e);
        ED_CHECK(uid && selection.primaryUid() == uid && undo.size() == 1);
        ED_CHECK(undo.undo() && !world.isAlive(e) && selection.primaryEntity(world) == camera);
        ED_CHECK(undo.redo());
        e = selection.primaryEntity(world);
        auto component = [&] { return world.getComponent<GS>(e); };
        ED_CHECK(uidOf(world, e) == uid && component() && component()->source_path == source);
        ED_CHECK(world.getComponent<ECS::TransformComponent>(e) &&
                 world.getComponent<ECS::TransformComponent>(e)->position.x == .25f);
        ED_CHECK(editProperty(engine, undo, e, "gaussian_splat.size_scale", 1.25, true));
        ED_CHECK(editProperty(engine, undo, e, "gaussian_splat.size_scale", 1.5, true));
        undo.endGesture();
        ED_CHECK(undo.size() == 2 && undo.undo() && component() && component()->size_scale == 1.f);
        ED_CHECK(undo.redo() && component() && component()->size_scale == 1.5f);
        ED_CHECK(!editProperty(engine, undo, e, "gaussian_splat.max_splats", -1));
        ED_CHECK(!editProperty(engine, undo, e, "gaussian_splat.lod_distance", -1));
        ED_CHECK(editProperty(engine, undo, e, "gaussian_splat.lod_distance", 3.5));
        ED_CHECK(component()->lod_distance == 3.5f);
        ED_CHECK(undo.undo() && component()->lod_distance == 0.f);
        ED_CHECK(!editProperty(engine, undo, e, "gaussian_splat.large_splat_sigma", 1.49));
        ED_CHECK(!editProperty(engine, undo, e, "gaussian_splat.large_splat_sigma", 3.34));
        ED_CHECK(editProperty(engine, undo, e, "gaussian_splat.large_splat_sigma", 2.2));
        ED_CHECK(component()->large_splat_sigma == 2.2f);
        ED_CHECK(undo.undo() && component()->large_splat_sigma == 3.33f);
        ED_CHECK(editProperty(engine, undo, e, "gaussian_splat.path", "missing.spz"));
        ED_CHECK(undo.undo() && component() && component()->source_path == source);
        ED_CHECK(editProperty(engine, undo, e, "node.visible", false));
        ED_CHECK(component() && !component()->tree_visible && component()->visible);
        const auto baked = SceneIoBridge::serializeSceneToText(engine, "GS visibility", root, nullptr, true);
        ED_CHECK(baked.find("media_visible") != std::string::npos);
        ED_CHECK(undo.undo() && component() && component()->tree_visible);
        tree.duplicateSelection();
        auto dup = selection.primaryEntity(world);
        ED_CHECK(dup != e && world.hasComponent<GS>(dup));
        tree.deleteSelection();
        ED_CHECK(!world.isAlive(dup) && undo.undo() && world.hasComponent<GS>(selection.primaryEntity(world)));
        ED_CHECK(undo.redo());

        const auto scene = (temp / "studio.scene.json").string();
        ED_CHECK(SceneIoBridge::saveSceneToFile(engine, scene, "GS Studio", root, nullptr, &error));
        ED_CHECK(SceneIoBridge::loadSceneFromFile(engine, scene, root, uids, nullptr, nullptr, &error));
        e = findEntityByUid(world, uid);
        ED_CHECK(component() && component()->size_scale == 1.5f && ResourceIO::samePhysicalFile(component()->source_path, source));
        uint32_t width = 0, height = 0;
        std::vector<uint8_t> before, after, hidden;
        ED_CHECK(engine.captureFrame(before, width, height) && engine.render().lastGaussianStats().drawn > 0);
        PackageExportOptions opts;
        opts.asset_root = root;
        opts.package_name = "GS2_Standalone";
        opts.package_path = (temp / "studio.gpkg").string();
        const auto result = PackageExporter::exportSceneToGpkg(engine, opts);
        ED_CHECK(result.ok);
        // The package cannot depend on either the original file or the renderer's warm cache.
        std::error_code ec;
        fs::rename(source, temp / "moved.ply", ec);
        ED_CHECK(!ec && !fs::exists(source));
        auto missing = opts;
        missing.package_path = (temp / "broken.gpkg").string();
        const auto failed = PackageExporter::exportSceneToGpkg(engine, missing);
        ED_CHECK(!failed.ok && !failed.error.empty() && !fs::exists(missing.package_path));
        SceneTemplates::resetSceneClean(engine, uids);
        if (auto pkg = result.ok ? engine.loadAssetPackage(opts.package_path) : nullptr)
        {
            const auto manifest = nlohmann::json::parse(pkg->manifestJson());
            std::string text;
            ED_CHECK(pkg->readText(manifest.at("scene").get<std::string>(), text));
            ED_CHECK(text.find(root) == std::string::npos);
            ED_CHECK(Scene::loadFromText(engine, text, engine.packageRoot(), "gs2_package").ok);
            e = world.findEntity("genesis_gaussians");
            ED_CHECK(component() && component()->source_path.find(engine.packageRoot()) == 0 &&
                     fs::is_regular_file(component()->source_path));
            ED_CHECK(engine.captureFrame(after, width, height) && !after.empty() && before == after);
            if (component()) component()->visible = false;
            ED_CHECK(engine.captureFrame(hidden, width, height) && hidden != after);
            engine.unloadAssetPackage();
        }
        else ED_CHECK(false);
        undo.clear();
        selection.clear();
        SceneTemplates::resetSceneClean(engine, uids);
        engine.render().settings() = previous_settings;
        engine.setAssetDir(previous_dir);
        engine.assets().mountRoot(asset_root);
        fs::remove_all(temp, ec);
    }

    // UI and remote edits share one timeline, including a multi-frame drag.
    {
        using Json = nlohmann::json;
        SceneTemplates::resetSceneClean(engine, uids);
        auto &w = engine.world();
        auto a = w.createEntity("A");
        auto b = w.createEntity("B");
        auto id = uids.next();
        w.addComponent<EditorMetaComponent>(a).uid = id;
        w.addComponent<ECS::TransformComponent>(a);
        auto &label = w.addComponent<EditorMetaComponent>(b);
        label.uid = uids.next();
        label.kind = EditorNodeKind::Label2D;
        label.canvas_text = "old";
        w.setParent(b, a);
        w.addComponent<ECS::TextComponent>(b);
        undo.clear();
        selection.selectSingle(id);
        EditorCommands commands(engine, selection, undo);
        auto run = [&](const Json &request) { return commands.execute(request, "", false, {}); };
        auto snapshot = [&] { return run({{"op", "snapshot"}}); };
        auto old = snapshot()["version"];
        ED_CHECK(editProperty(engine, undo, a, "transform.position", {1, 2, 3}, true));
        ED_CHECK(editProperty(engine, undo, a, "transform.position", {4, 5, 6}, true));
        undo.endGesture();
        ED_CHECK(undo.size() == 1 && undo.isDirty());
        ED_CHECK(run({{"op", "undo"}, {"version", old}})["error"] == "version_conflict");
        ED_CHECK(run({{"op", "undo"}, {"version", snapshot()["version"]}})["ok"] == true);
        ED_CHECK(w.getComponent<ECS::TransformComponent>(a)->position.x == 0 && !undo.isDirty());
        ED_CHECK(snapshot()["version"] != old && undo.redo());
        Json batch = {{"op", "apply"}, {"edits", Json::array({
            {{"uid", std::to_string(id)}, {"path", "node.visible"}, {"value", false}},
            {{"uid", std::to_string(label.uid)}, {"path", "canvas.text"}, {"value", "new"}}
        })}};
        ED_CHECK(editProperty(engine, undo, b, "node.locked", true));
        batch["version"] = snapshot()["version"];
        ED_CHECK(run(batch)["error"] == "locked");
        ED_CHECK(metaOf(w, a)->visible && undo.size() == 2);
        ED_CHECK(undo.undo());
        batch["version"] = snapshot()["version"];
        selection.clear();
        ED_CHECK(run(batch)["error"] == "version_conflict");
        batch["version"] = snapshot()["version"];
        ED_CHECK(commands.execute(batch, "", true, {})["error"] == "editor_busy");
        ED_CHECK(run(batch)["changed"] == 2 && undo.size() == 2);
        ED_CHECK(!w.getComponent<ECS::TextComponent>(b)->visible && label.canvas_text == "new");
        ED_CHECK(undo.undo() && label.canvas_text == "old" && w.getComponent<ECS::TextComponent>(b)->visible);
        ED_CHECK(w.getComponent<ECS::TransformComponent>(a)->position.x == 4 && undo.isDirty());
        old = snapshot()["version"];
        ED_CHECK(run({{"op", "save"}, {"version", old}})["error"] == "save_as_required");
        w.destroyEntity(b);
        ED_CHECK(run({{"op", "redo"}, {"version", old}})["error"] == "history_target_changed");
        ED_CHECK(metaOf(w, a)->visible && undo.cursor() == 1 && snapshot()["version"] == old);
        undo.clear();
        ED_CHECK(snapshot()["version"] != old);
        UndoRedoManager bounded;
        bounded.setLimit(8);
        for (int i = 0; i < 9; ++i) bounded.push("Edit", [] {}, [] {});
        ED_CHECK(bounded.jumpTo(0) && bounded.isDirty());
    }

    // -----------------------------------------------------------------------
    // 2. All registered ECS descriptors: dynamic add / `[X]` remove / JSON restore
    // -----------------------------------------------------------------------
    {
        SceneTemplates::resetSceneClean(engine, uids);
        ECS::Entity host = engine.world().createEntity("DynamicHost");
        engine.world().addComponent<ECS::TransformComponent>(host);
        engine.world().addComponent<EditorMetaComponent>(host).uid = uids.next();

        const auto &descs = allComponentDescriptors();
        ED_CHECK(descs.size() == 39);
        ED_CHECK(findComponentDescriptor("GaussianSplat") == findComponentDescriptor("gaussian_splat"));
        ED_CHECK(findComponentDescriptor("multiplayer_sync") != nullptr);
        ED_CHECK(findComponentDescriptor("audio_reverb_zone") != nullptr);
        ED_CHECK(findComponentDescriptor("terrain3d") != nullptr);
        ED_CHECK(findComponentDescriptor("CameraCapture") == findComponentDescriptor("camera_capture"));
        ED_CHECK(findComponentDescriptor("FaceTrackerComponent") == findComponentDescriptor("face_tracker"));
        ED_CHECK(findComponentDescriptor("HandTracker") == findComponentDescriptor("hand_tracker"));
        ED_CHECK(findComponentDescriptor("frame_animation") == findComponentDescriptor("sprite"));
        ED_CHECK(findComponentDescriptor("video_player") == findComponentDescriptor("video"));

        for (const auto &d : descs)
        {
            ED_CHECK(!d.has(engine, host));
            d.add_default(engine, host);
            ED_CHECK(d.has(engine, host));
            const nlohmann::json snap = d.capture_json(engine, host);
            d.remove(engine, host);
            ED_CHECK(!d.has(engine, host));
            d.restore_json(engine, host, snap);
            ED_CHECK(d.has(engine, host));
            d.remove(engine, host);
            ED_CHECK(!d.has(engine, host));
        }
    }

    // Vision components share a node without opening a device. Only the request survives reload.
    {
        using Json = nlohmann::json;
        const auto text = R"({"entities":[
            {"name":"Rig","components":{
                "CameraCapture":{"device":2,"width":640,"height":480,"fps":24,"inference_fps":12,
                    "mirror":false,"background":false,"live":true,"tree_visible":false},
                "FaceTrackerComponent":{"source":"Rig","pucker_threshold":0.625,"tracked":true},
                "HandTracker":{"hand_index":1,"gesture":"ignored"}}}
        ]})";
        ED_CHECK(SceneIoBridge::loadSceneFromText(engine, text, asset_root, uids));
        auto &world = engine.world();
        auto rig = world.findEntity("Rig");
        auto *capture = world.getComponent<ECS::CameraCaptureComponent>(rig);
        auto *face = world.getComponent<ECS::FaceTrackerComponent>(rig);
        auto *hand = world.getComponent<ECS::HandTrackerComponent>(rig);
        ED_CHECK(capture && face && hand);
        if (capture && face && hand)
        {
            ED_CHECK(capture->tree_visible && !capture->live && !face->tracked && hand->gesture.empty());
            capture->frame_id = 99;
            face->landmarks.emplace_back();
            hand->gesture = "pinch";
            undo.clear();
            ED_CHECK(editProperty(engine, undo, rig, "face_tracker.pucker_threshold", 0.25));
            ED_CHECK(undo.undo() && face->pucker_threshold == 0.625f);
            ED_CHECK(undo.redo() && face->pucker_threshold == 0.25f && face->landmarks.size() == 1);
            ED_CHECK(!editProperty(engine, undo, rig, "hand_tracker.hand_index", 2));
            ED_CHECK(!editProperty(engine, undo, rig, "camera_capture.live", true));
            ED_CHECK(editProperty(engine, undo, rig, "node.visible", false));
            ED_CHECK(!capture->tree_visible && capture->enabled);
            const auto saved = SceneIoBridge::serializeSceneToText(engine, "Vision", asset_root);
            const auto components = Json::parse(saved).at("entities").at(0).at("components");
            const Json expected = {{"enabled", true}, {"device", 2}, {"width", 640}, {"height", 480},
                                   {"fps", 24}, {"inference_fps", 12}, {"mirror", false}, {"background", false}};
            ED_CHECK(components.at("camera_capture") == expected);
            ED_CHECK(components.at("face_tracker") == Json({{"enabled", true}, {"source", "Rig"}, {"pucker_threshold", 0.25}}));
            ED_CHECK(components.at("hand_tracker") == Json({{"enabled", true}, {"source", ""}, {"hand_index", 1}}));
            ED_CHECK(SceneIoBridge::loadSceneFromText(engine, saved, asset_root, uids));
            rig = world.findEntity("Rig");
            capture = world.getComponent<ECS::CameraCaptureComponent>(rig);
            face = world.getComponent<ECS::FaceTrackerComponent>(rig);
            hand = world.getComponent<ECS::HandTrackerComponent>(rig);
            ED_CHECK(capture && capture->enabled && !capture->tree_visible && !capture->frame_id);
            ED_CHECK(face && face->source == "Rig" && face->pucker_threshold == 0.25f && face->landmarks.empty());
            ED_CHECK(hand && hand->source.empty() && hand->hand_index == 1 && hand->gesture.empty());
            const auto baked = SceneIoBridge::serializeSceneToText(engine, "Vision", asset_root, nullptr, true);
            ED_CHECK(Json::parse(baked)["entities"][0]["components"]["camera_capture"]["enabled"] == false);
            ED_CHECK(SceneIoBridge::loadSceneFromText(engine, baked, asset_root, uids));
            rig = world.findEntity("Rig");
            capture = world.getComponent<ECS::CameraCaptureComponent>(rig);
            ED_CHECK(capture && capture->enabled && !capture->tree_visible);
            undo.clear();
        }
        for (const char *invalid : {R"({"camera_capture":{"width":-1}})", R"({"CameraCapture":{"device":0.5}})",
                                    R"({"face_tracker":{"pucker_threshold":1.01}})", R"({"HandTracker":{"hand_index":2}})",
                                    R"({"face_tracker":{"source":false}})"})
        {
            const std::string bad = std::string(R"({"entities":[{"components":)") + invalid + "}]}";
            ED_CHECK(!Scene::loadFromText(engine, bad, asset_root, "invalid_vision").ok);
            ED_CHECK(!SceneIoBridge::loadSceneFromText(engine, bad, asset_root, uids));
            ED_CHECK(world.findEntity("Rig") == rig);
        }
    }

    // -----------------------------------------------------------------------
    // World nodes use authored positions on the canvas, even after preview.
    {
        SceneTemplates::resetSceneClean(engine, uids);
        auto &world = engine.world();
        const auto host = world.createEntity("Runner");
        world.addComponent<EditorMetaComponent>(host).uid = uids.next();
        auto &b = world.addComponent<ECS::Body2DComponent>(host);
        b.reset();
        b.current = {901, 421};
        CanvasItem2D item;
        ED_CHECK(readCanvasItem2D(world, host, item));
        ED_CHECK(item.source == CanvasSource::Physics2D && item.transform.position.x == b.position.x);
        const auto camera = world.createEntity("PortraitCamera");
        world.addComponent<EditorMetaComponent>(camera).uid = uids.next();
        auto &lens = world.addComponent<ECS::Camera2DComponent>(camera);
        lens.view_height = 640.f;
        lens.zoom = 1.f;
        ED_CHECK(readCanvasItem2D(world, camera, item, CanvasSource::CanvasItem, {360, 640}));
        ED_CHECK(item.source == CanvasSource::Camera2D && item.transform.size == Math::Vec2(360, 640));
        GamePreviewPlayback preview;
        preview.sync(engine, false, WorkspaceTab::Space2D);
        ED_CHECK(engine.simulationSuspended());
        preview.sync(engine, false, WorkspaceTab::GamePreview);
        ED_CHECK(!engine.simulationSuspended());
    }

    // UI Layout, Widget & Prefab .gpkg export + runtime reload roundtrip
    {
        SceneTemplates::resetSceneClean(engine, uids);
        std::string loaded_name, err;
        const std::string ui_scene = ResourceIO::joinPath(asset_root, "scenes/ui_prefab_studio.scene.json");
        ED_CHECK(SceneIoBridge::loadSceneFromFile(engine, ui_scene, asset_root, uids, &loaded_name, nullptr, &err));
        ED_CHECK(Game::hasUICanvas(engine.world()));
        Game::computeUILayout(engine.world(), Math::Vec2(1280.0f, 720.0f));
        const ECS::Entity card = engine.world().findEntity("CardReactor");
        ED_CHECK(card.valid() && engine.world().hasComponent<ECS::PrefabInstanceComponent>(card));
        CanvasItem2D item;
        ED_CHECK(readCanvasItem2D(engine.world(), card, item));
        ED_CHECK(item.source == CanvasSource::UILayout && item.transform.size.x > 100.0f);

        const auto gpkg_path = (fs::temp_directory_path() / "genesis_editor_p12_ui_prefab.gpkg").string();
        PackageExportOptions opts;
        opts.package_name = "UIPrefabStudio";
        opts.package_path = gpkg_path;
        opts.asset_root = asset_root;
        opts.source_scene = ui_scene;
        const auto exp = PackageExporter::exportSceneToGpkg(engine, opts);
        ED_CHECK(exp.ok);
        if (exp.ok)
        {
            SceneTemplates::resetSceneClean(engine, uids);
            auto pkg = engine.loadAssetPackage(gpkg_path);
            ED_CHECK(pkg != nullptr);
            if (pkg)
            {
                std::string prefab_txt, scene_txt;
                ED_CHECK(pkg->readText("prefabs/stat_card.prefab.json", prefab_txt));
                ED_CHECK(pkg->readText("prefabs/mission_row.prefab.json", prefab_txt));
                const auto mf = nlohmann::json::parse(pkg->manifestJson());
                const std::string scene_rel = mf.value("scene", std::string());
                ED_CHECK(pkg->readText(scene_rel, scene_txt));
                ED_CHECK(Scene::loadFromText(engine, scene_txt, engine.packageRoot(), "ui_prefab_runtime").ok);
                const ECS::Entity card_rt = engine.world().findEntity("CardReactor");
                ED_CHECK(card_rt.valid() && engine.world().hasComponent<ECS::PrefabInstanceComponent>(card_rt));
                const ECS::Entity title_rt = Scene::findPrefabMember(engine.world(), card_rt, "Title");
                ED_CHECK(title_rt.valid() && engine.world().getComponent<ECS::UIWidgetComponent>(title_rt)->text == "REACTOR CORE");
            }
        }
        std::error_code ec;
        fs::remove(gpkg_path, ec);
    }

    // 2b. Video + Sequence Frame component scene roundtrip
    // -----------------------------------------------------------------------
    {
        SceneTemplates::resetSceneClean(engine, uids);
        ECS::Entity host = engine.world().createEntity("VideoSpriteHost");
        engine.world().addComponent<ECS::TransformComponent>(host);
        auto &meta = engine.world().addComponent<EditorMetaComponent>(host);
        meta.uid = uids.next();
        meta.kind = EditorNodeKind::Sprite2D;

        ECS::SpriteAnimationComponent sp;
        sp.texture = "textures/sprite_sheet.png";
        sp.columns = 4;
        sp.rows = 2;
        sp.frame_count = 8;
        sp.fps = 16.0f;
        sp.speed = 1.5f;
        sp.play_mode = ECS::SpritePlayMode::PingPong;
        sp.loop = false;
        sp.frame_id = 3;
        sp.screen_space = true;
        sp.size = 220.0f;
        sp.rotation_degrees = -18.f;
        sp.z_index = -4;
        sp.visible = false;
        sp.screen_position = Math::Vec3(40.0f, 120.0f, 0.0f);
        engine.world().addComponent<ECS::SpriteAnimationComponent>(host, sp);

        ECS::VideoComponent vid;
        vid.path = "media/sample.mp4";
        vid.loop = true;
        vid.speed = 1.25f;
        vid.screen_space = true;
        vid.size = 480.0f;
        vid.rotation_degrees = 60.f;
        vid.z_index = 9;
        vid.initial_frame = 4;
        vid.frame_id = vid.last_frame_id = 12; // playback cursor must not replace the authored pose
        vid.audio_enabled = true;
        vid.volume = 0.5f;
        vid.bus = "Dialog";
        vid.max_dimension = 640;
        vid.keep_aspect = true;
        vid.screen_position = Math::Vec3(40.0f, 300.0f, 0.0f);
        engine.world().addComponent<ECS::VideoComponent>(host, vid);

        const std::string text = SceneIoBridge::serializeSceneToText(engine, "VideoSpriteRoundtrip", asset_root);
        ED_CHECK(text.find("\"video\"") != std::string::npos);
        ED_CHECK(text.find("\"sprite\"") != std::string::npos);
        ED_CHECK(text.find("\"frame_animation\"") == std::string::npos);
        ED_CHECK(text.find("\"video_player\"") == std::string::npos);
        ED_CHECK(text.find("\"play_mode\"") != std::string::npos);
        ED_CHECK(SceneIoBridge::loadSceneFromText(engine, text, asset_root, uids));

        ECS::Entity restored = engine.world().findEntity("VideoSpriteHost");
        ED_CHECK(restored.valid());
        const auto *sp2 = engine.world().getComponent<ECS::SpriteAnimationComponent>(restored);
        ED_CHECK(sp2 != nullptr);
        if (sp2)
        {
            ED_CHECK(sp2->columns == 4 && sp2->rows == 2 && sp2->frame_count == 8);
            ED_CHECK(std::fabs(sp2->speed - 1.5f) < 1e-5f);
            ED_CHECK(sp2->play_mode == ECS::SpritePlayMode::PingPong);
            ED_CHECK(sp2->initial_frame == 3 && sp2->frame_id == 3);
            ED_CHECK(sp2->screen_space && !sp2->visible && sp2->tree_visible);
            ED_CHECK(sp2->rotation_degrees == -18.f && sp2->z_index == -4);
        }
        const auto *v2 = engine.world().getComponent<ECS::VideoComponent>(restored);
        ED_CHECK(v2 != nullptr);
        if (v2)
        {
            ED_CHECK(v2->loop);
            ED_CHECK(std::fabs(v2->speed - 1.25f) < 1e-5f);
            ED_CHECK(v2->path.find("sample.mp4") != std::string::npos);
            ED_CHECK(v2->screen_space);
            ED_CHECK(v2->rotation_degrees == 60.f && v2->z_index == 9);
            ED_CHECK(v2->initial_frame == 4 && v2->frame_id == 4 && v2->last_frame_id == 4);
            ED_CHECK(v2->audio_enabled && v2->volume == 0.5f && v2->bus == "Dialog" && v2->max_dimension == 640);
        }

        auto &world = engine.world();
        const auto group = world.createEntity("HiddenGroup");
        world.addComponent<ECS::TransformComponent>(group);
        world.addComponent<EditorMetaComponent>(group).uid = uids.next();
        world.setParent(restored, group);
        const auto panel = world.createEntity("HiddenPanel");
        world.addComponent<ECS::TransformComponent>(panel);
        world.addComponent<EditorMetaComponent>(panel).uid = uids.next();
        metaOf(world, panel)->kind = EditorNodeKind::ColorRect2D;
        world.setParent(panel, group);
        metaOf(world, group)->visible = false; // export without another visibility sync

        const auto movie_only = world.createEntity("VideoOnly");
        world.addComponent<ECS::TransformComponent>(movie_only);
        world.addComponent<ECS::VideoComponent>(movie_only, vid);
        world.addComponent<EditorMetaComponent>(movie_only).uid = uids.next();
        metaOf(world, movie_only)->kind = EditorNodeKind::Sprite2D;
        metaOf(world, movie_only)->canvas_texture = "textures/missing-inactive-fallback.png";
        ED_CHECK(inferNodeKindFromComponents(world, movie_only) == EditorNodeKind::Sprite2D);

        const auto plain = world.createEntity("PlainSprite");
        world.addComponent<ECS::TransformComponent>(plain);
        auto &canvas = world.addComponent<EditorMetaComponent>(plain);
        canvas.uid = uids.next();
        canvas.kind = EditorNodeKind::Sprite2D;
        canvas.canvas_texture = "textures/checker_albedo.png";
        canvas.canvas_size = Math::Vec2(64.f, 128.f);
        canvas.canvas_scale = Math::Vec2(1.5f, 2.f);
        canvas.canvas_rot_deg = 15.f;
        canvas.z_index = 2;

        // Export before any playback. Require portable references, then reopen
        // the same package in the editor to exercise real Sprite2D preservation.
        auto *seq = engine.world().getComponent<ECS::SpriteAnimationComponent>(restored);
        if (seq) seq->sequence = ResourceIO::joinPath(asset_root, "textures/sequence_demo/demo.sprite.json");
        PackageExportOptions opts;
        opts.asset_root = asset_root;
        opts.package_name = "EditorMediaRoundtrip";
        opts.package_path = (fs::temp_directory_path() / "genesis_media_roundtrip.gpkg").string();
        const auto result = PackageExporter::exportSceneToGpkg(engine, opts);
        ED_CHECK(result.ok);
        if (result.ok)
        {
            auto pkg = engine.loadAssetPackage(opts.package_path);
            ED_CHECK(pkg != nullptr);
            if (pkg)
            {
                const auto manifest = nlohmann::json::parse(pkg->manifestJson());
                std::string scene;
                ED_CHECK(pkg->readText(manifest.at("scene").get<std::string>(), scene));
                ED_CHECK(scene.find(asset_root) == std::string::npos);
                ED_CHECK(scene.find(".genesis/") == std::string::npos);
                ED_CHECK(scene.find("missing-inactive-fallback") == std::string::npos);
                SceneTemplates::resetSceneClean(engine, uids);
                ED_CHECK(Scene::loadFromText(engine, scene, engine.packageRoot(), "media_runtime").ok);
                const auto runtime_host = world.findEntity("VideoSpriteHost");
                const auto *runtime_movie = world.getComponent<ECS::VideoComponent>(runtime_host);
                const auto *runtime_sprite = world.getComponent<ECS::SpriteAnimationComponent>(runtime_host);
                ED_CHECK(runtime_movie && !runtime_movie->visible && runtime_movie->z_index == 9);
                ED_CHECK(runtime_sprite && !runtime_sprite->visible && runtime_sprite->rotation_degrees == -18.f);
                ED_CHECK(!world.hasComponent<ECS::SpriteAnimationComponent>(world.findEntity("HiddenPanel")));
                ED_CHECK(!world.hasComponent<ECS::SpriteAnimationComponent>(world.findEntity("VideoOnly")));
                ED_CHECK(world.hasComponent<ECS::VideoComponent>(world.findEntity("VideoOnly")));
                const auto *baked = world.getComponent<ECS::SpriteAnimationComponent>(world.findEntity("PlainSprite"));
                ED_CHECK(baked && baked->size == 96.f && baked->rotation_degrees == 15.f && baked->z_index == 2);

                ED_CHECK(SceneIoBridge::loadSceneFromText(engine, scene, engine.packageRoot(), uids));
                const auto plain_restored = world.findEntity("PlainSprite");
                ED_CHECK(!world.hasComponent<ECS::SpriteAnimationComponent>(plain_restored));
                CanvasItem2D item;
                ED_CHECK(readCanvasItem2D(world, plain_restored, item) && item.source == CanvasSource::CanvasItem);
                ED_CHECK(item.extent(1.f) == Math::Vec2(96.f, 256.f));
                const auto entity = engine.world().findEntity("VideoSpriteHost");
                const auto *sprite = engine.world().getComponent<ECS::SpriteAnimationComponent>(entity);
                const auto *movie = engine.world().getComponent<ECS::VideoComponent>(entity);
                ED_CHECK(sprite && ResourceIO::fileExists(sprite->sequence));
                ED_CHECK(movie && ResourceIO::fileExists(movie->path));
                ED_CHECK(movie && movie->visible && !movie->tree_visible);
                ED_CHECK(sprite && !sprite->visible && !sprite->tree_visible);
                const auto parent = world.findEntity("HiddenGroup");
                ED_CHECK(world.parentOf(entity) == parent && metaOf(world, parent));
                if (auto *m = metaOf(world, parent)) m->visible = true;
                syncVisibilityRecursive(world, parent);
                ED_CHECK(movie && movie->visible && movie->tree_visible);
                ED_CHECK(sprite && !sprite->visible && sprite->tree_visible);
#if GENESIS_ENABLE_FFMPEG
                ED_CHECK(movie && ResourceIO::fileExists(movie->poster));
#endif
                if (sprite)
                {
                    std::string descriptor;
                    ED_CHECK(ResourceIO::readFileTextDirect(sprite->sequence, descriptor));
                    const auto j = nlohmann::json::parse(descriptor, nullptr, false);
                    ED_CHECK(j.is_object() && !j.contains("source") && !j.contains("frames"));
                    if (j.is_object())
                        ED_CHECK(fs::is_regular_file(fs::path(sprite->sequence).parent_path() /
                                                     j.value("atlas", "")));
                }
                engine.unloadAssetPackage();
            }
        }
        std::error_code ec;
        fs::remove(opts.package_path, ec);
    }

#if GENESIS_ENABLE_FFMPEG
    // Compare engine pixels before export and after the standalone loader.
    // Overlap the two components on purpose; descriptor paths, Z, transforms,
    // initial frames and alpha must all survive without editor metadata.
    {
        SceneTemplates::resetSceneClean(engine, uids);
        const auto json = R"({"entities":[
            {"name":"Clip","components":{"video":{"path":"media/sample.mp4","playing":false,
                "size":420,"frame":34,"screen_position":[12,24],"rotation_degrees":3,"z_index":2}}},
            {"name":"Effect","components":{"sprite":{"sequence":"textures/sequence_demo/demo.sprite.json",
                "frame":3,"playing":false,"size":154,"screen_position":[270,108],"flip_h":true,"z_index":9}}}
        ]})";
        ED_CHECK(SceneIoBridge::loadSceneFromText(engine, json, asset_root, uids));
        auto capture = [&](std::vector<uint8_t> &pixels) {
            auto &world = engine.world();
            const auto *movie = world.getComponent<ECS::VideoComponent>(world.findEntity("Clip"));
            const auto *effect = world.getComponent<ECS::SpriteAnimationComponent>(world.findEntity("Effect"));
            if (!movie || !effect) return false;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
            while (!movie->has_video && movie->last_error.empty() && std::chrono::steady_clock::now() < deadline)
            {
                if (!engine.tick()) return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            uint32_t width = 0, height = 0;
            return movie->has_video && movie->frame_id == 34 && effect->frame_id == 3 &&
                   effect->frame_count == 6 && engine.captureFrame(pixels, width, height) && !pixels.empty();
        };
        std::vector<uint8_t> source, packaged, hidden;
        ED_CHECK(capture(source));
        if (auto *effect = engine.world().getComponent<ECS::SpriteAnimationComponent>(engine.world().findEntity("Effect")))
        {
            effect->visible = false;
            ED_CHECK(capture(hidden) && hidden != source);
            effect->visible = true;
        }
        PackageExportOptions opts;
        opts.asset_root = asset_root;
        opts.package_name = "MediaPixels";
        opts.package_path = (fs::temp_directory_path() / "genesis_media_pixels.gpkg").string();
        const auto result = PackageExporter::exportSceneToGpkg(engine, opts);
        ED_CHECK(result.ok);
        SceneTemplates::resetSceneClean(engine, uids);
        if (auto package = result.ok ? engine.loadAssetPackage(opts.package_path) : nullptr)
        {
            const auto manifest = nlohmann::json::parse(package->manifestJson());
            std::string text;
            ED_CHECK(package->readText(manifest.at("scene").get<std::string>(), text));
            ED_CHECK(Scene::loadFromText(engine, text, engine.packageRoot(), "media_pixels").ok);
            ED_CHECK(capture(packaged));
            ED_CHECK(!source.empty() && source == packaged);
            engine.unloadAssetPackage();
        }
        else ED_CHECK(false);
        std::error_code ec;
        fs::remove(opts.package_path, ec);
    }
#endif

    // -----------------------------------------------------------------------
    // Cached materials from a previous scene must neither shadow the next
    // document nor multiply when it is opened and saved repeatedly.
    {
        SceneTemplates::resetSceneClean(engine, uids);
        auto &library = engine.render().scene();
        library.createMaterial("previous_document");
        library.createMaterial("paint")->base_color = Math::Color::red();
        std::string text = R"({"materials":[{"name":"paint","base_color":[0,1,0,1]}],
            "entities":[{"name":"Hidden","mesh":{"kind":"box","visible":false},"material":"paint"}]})";
        for (int round = 0; round < 4; ++round)
        {
            ED_CHECK(SceneIoBridge::loadSceneFromText(engine, text, asset_root, uids));
            auto &world = engine.world();
            auto mesh = world.findEntity("Hidden");
            auto *mc = world.getComponent<ECS::MeshComponent>(mesh);
            ED_CHECK(mc && !mc->visible && !isVisibleInTree(world, mesh));
            auto mat = activeEntityMaterial(engine, mesh);
            ED_CHECK(mat && mat->base_color.g == 1 && mat->base_color.r == 0);
            text = SceneIoBridge::serializeSceneToText(engine, "scoped", asset_root);
            const auto doc = nlohmann::json::parse(text);
            ED_CHECK(text.find("previous_document") == std::string::npos);
            ED_CHECK(doc["materials"].size() <= 2);
            ED_CHECK(doc["entities"][0]["mesh"].value("visible", true) == false);
        }
    }

    // Loading, duplicating or saving a model must not flatten its submeshes
    // into the first material. An explicit entity override still takes priority.
    {
        const auto root = (fs::path(asset_root).parent_path() / "games/ion_overpass").string();
        // Like EditorApp, switch the asset pipeline too: undo snapshots use
        // project-relative model paths.
        engine.assets().mountRoot(root);
        std::string text = R"({"materials":[{"name":"Paint"}],"entities":[
            {"name":"Stock","mesh":{"model":"models/apex.glb"}},
            {"name":"Custom","mesh":{"model":"models/apex.glb"},"material":"Paint"}]})";
        auto &world = engine.world();
        const auto checkStock = [&](ECS::Entity entity) {
            const auto *mc = world.getComponent<ECS::MeshComponent>(entity);
            const auto *binding = engine.render().binding(entity);
            ED_CHECK(mc && usesModelMaterials(*mc) && mc->material_overrides.empty());
            ED_CHECK(binding && binding->mesh_indices.size() > 1 && binding->material_overrides.empty());
        };
        for (int round = 0; round < 2; ++round)
        {
            ED_CHECK(SceneIoBridge::loadSceneFromText(engine, text, root, uids));
            const auto stock = world.findEntity("Stock");
            const auto custom = world.findEntity("Custom");
            checkStock(stock);
            const auto mat = activeEntityMaterial(engine, custom);
            ED_CHECK(mat && mat->name == "Paint");
            text = SceneIoBridge::serializeSceneToText(engine, "materials", root);
            const auto doc = nlohmann::json::parse(text);
            for (const auto &item : doc.at("entities"))
                if (item["name"] == "Stock") ED_CHECK(!item.contains("material"));
            const std::string snap = SceneIoBridge::serializeEntitySubtree(engine, stock, root);
            const auto copy = SceneIoBridge::instantiateEntitySubtree(engine, snap, root, uids, false);
            checkStock(copy);
            const auto *desc = findComponentDescriptor("mesh");
            const auto original = desc->capture_json(engine, copy);
            ED_CHECK(makeEntityMaterialUnique(engine, copy) != nullptr);
            ED_CHECK(desc->capture_json(engine, copy).contains("material"));
            desc->restore_json(engine, copy, original);
            checkStock(copy);
            ED_CHECK(setEntityModelMesh(engine, copy, "res://models/comet.glb", true));
            checkStock(copy);
            ED_CHECK(setEntityModelMesh(engine, custom, "res://models/comet.glb", true));
            ED_CHECK(mat == activeEntityMaterial(engine, custom));
        }
        engine.assets().mountRoot(asset_root);
    }

    // Terrain snapshots must never serialize the streaming cache or Jolt IDs.
    {
        const std::string scene = R"({"physics":{"backend":"jolt"},"entities":[{"name":"Hills",
            "components":{"terrain3d":{"radius":3,"density":17,"seed":99,"budget":3}}}]})";
        ED_CHECK(SceneIoBridge::loadSceneFromText(engine,scene,asset_root,uids));
        const auto e = engine.world().findEntity("Hills");
        const auto *desc = findComponentDescriptor("terrain3d");
        ED_CHECK(desc && desc->has(engine,e));
        auto saved = desc->capture_json(engine,e);
        ED_CHECK(saved.at("seed")==99 && !saved.contains("resident"));
        UndoRedoManager terrain_edits;
        ED_CHECK(!editProperty(engine,terrain_edits,e,"terrain3d.radius",5));
        ED_CHECK(editProperty(engine,terrain_edits,e,"terrain3d.radius",1));
        ED_CHECK(desc->capture_json(engine,e).at("radius")==1);
        ED_CHECK(terrain_edits.undo() && desc->capture_json(engine,e)==saved);
        engine.world().removeComponent<ECS::Terrain3DComponent>(e);
        desc->restore_json(engine,e,saved);
        ED_CHECK(desc->capture_json(engine,e)==saved);
        const auto text = SceneIoBridge::serializeSceneToText(engine,"highland",asset_root);
        ED_CHECK(SceneIoBridge::loadSceneFromText(engine,text,asset_root,uids));
        ED_CHECK(engine.physics().settings().backend==Physics::Backend::Jolt);
        ED_CHECK(desc->capture_json(engine,engine.world().findEntity("Hills"))==saved);
    }

    // Mesh snapshots restore authored skeleton settings, not cached poses.
    {
        const std::string scene = R"({"entities":[{"name":"Rig","mesh":{"model":"models/genesis_humanoid.glb"},
            "components":{"skeleton":{"gpu_skinning":true,"animation_lod":true,"lod_near":5,"lod_far":15,
            "ik":{"enabled":true,"tip":9,"weight":0.7,"target":[0.8,1.9,0.2]}}}}]})";
        ED_CHECK(SceneIoBridge::loadSceneFromText(engine, scene, asset_root, uids));
        auto &world = engine.world();
        const auto e = world.findEntity("Rig");
        const auto *desc = findComponentDescriptor("mesh");
        const auto saved = desc->capture_json(engine, e);
        ED_CHECK(saved.contains("skeleton"));
        const auto snap = SceneIoBridge::serializeEntitySubtree(engine, e, asset_root);
        const auto copy = SceneIoBridge::instantiateEntitySubtree(engine, snap, asset_root, uids, false);
        const auto *clone = world.getComponent<ECS::SkeletonComponent>(copy);
        ED_CHECK(clone && clone->ik.enabled && clone->ik.tip == 9 && clone->gpu_skinning && clone->animation_lod);
        ED_CHECK(setEntityPrimitiveMesh(engine, e, "box", 1.f, 16));
        ED_CHECK(!world.hasComponent<ECS::SkeletonComponent>(e));
        ED_CHECK(!world.hasComponent<ECS::AnimationPlayerComponent>(e));
        desc->restore_json(engine, e, saved);
        const auto restored = desc->capture_json(engine, e);
        ED_CHECK(saved.contains("skeleton") && restored.contains("skeleton") &&
                 saved.at("skeleton") == restored.at("skeleton"));
        ED_CHECK(world.hasComponent<ECS::AnimationPlayerComponent>(e));
        removeEntityMesh(engine, e);
        ED_CHECK(!world.hasComponent<ECS::SkeletonComponent>(e) && world.hasComponent<ECS::SkeletonComponent>(copy));
    }

    // 3. 6 Primitives (incl. Cylinder & Capsule) + Unique Material + 5 Tex Slots
    // -----------------------------------------------------------------------
    {
        SceneTemplates::resetSceneClean(engine, uids);
        const char *shapes[6] = {"sphere", "box", "plane", "torus", "cylinder", "capsule"};
        ECS::Entity meshes[6];

        for (int i = 0; i < 6; ++i)
        {
            meshes[i] = engine.world().createEntity(std::string("Prim_") + shapes[i]);
            engine.world().addComponent<ECS::TransformComponent>(meshes[i]);
            engine.world().addComponent<EditorMetaComponent>(meshes[i]).uid = uids.next();
            ED_CHECK(setEntityPrimitiveMesh(engine, meshes[i], shapes[i], 1.2f, 24));
            auto m = makeEntityMaterialUnique(engine, meshes[i]);
            ED_CHECK(m != nullptr);
            m->base_color = Math::Color(0.1f * (float)(i + 1), 0.3f, 0.7f, 1.0f);
        }

        // Verify material isolation + 5 texture slots on Cylinder without bleeding onto Capsule!
        auto mat_cyl = activeEntityMaterial(engine, meshes[4]);
        auto mat_cap = activeEntityMaterial(engine, meshes[5]);
        ED_CHECK(mat_cyl != mat_cap);
        mat_cyl->clearcoat = .84f;
        mat_cyl->clearcoat_roughness = .07f;
        mat_cyl->ior = 1.33f;
        mat_cyl->transmission = .72f;
        mat_cyl->transmission_thickness = .24f;
        mat_cyl->anisotropy = .56f;
        mat_cyl->anisotropy_rotation = -.87f;
        mat_cyl->fx.layer = mat_cyl->fx.loop = true;
        mat_cyl->fx.fresnel = 2.f;
        mat_cyl->fx.duration = 4.f;
        mat_cyl->fx.curve = {{0, 0}, {.5f, 1}, {1, 0}};
        const auto *desc = findComponentDescriptor("mesh");
        const auto snapshot = desc->capture_json(engine, meshes[4]);
        mat_cyl->transmission = mat_cyl->clearcoat = mat_cyl->anisotropy = 0.f;
        mat_cyl->fx = {};
        desc->restore_json(engine, meshes[4], snapshot);
        mat_cyl = activeEntityMaterial(engine, meshes[4]);
        ED_CHECK(mat_cyl->transmission == .72f && mat_cyl->clearcoat == .84f && mat_cyl->anisotropy == .56f);
        ED_CHECK(mat_cyl->usesSurfaceLayer() && mat_cyl->fx.curve.size() == 3 && mat_cyl->fx.sample(5.f) == .5f);
        ED_CHECK(!mat_cap->hasAdvancedLobes());
        mat_cap->shading = Render::MaterialShading::SurfaceFx;
        mat_cap->fx.dissolve = .43f;
        mat_cap->fx.depth_fade = .28f;
        mat_cap->fx.edge_color = {3, .2f, .1f, 1};
        const auto fx_snapshot = desc->capture_json(engine, meshes[5]);
        mat_cap->fx = {};
        desc->restore_json(engine, meshes[5], fx_snapshot);
        mat_cap = activeEntityMaterial(engine, meshes[5]);
        ED_CHECK(mat_cap->fx.dissolve == .43f && mat_cap->fx.edge_color.r == 3);

        ED_CHECK(mat_cyl->setTexture(Render::TextureSlot::BaseColor, "textures/checker_albedo.png"));
        ED_CHECK(mat_cyl->setTexture(Render::TextureSlot::MetallicRoughness, "textures/checker_metallic_roughness.png"));
        ED_CHECK(mat_cyl->setTexture(Render::TextureSlot::Normal, "textures/panel_normal.png"));
        ED_CHECK(mat_cyl->setTexture(Render::TextureSlot::Occlusion, "textures/tile_ao.png"));
        ED_CHECK(mat_cyl->setTexture(Render::TextureSlot::Emissive, "textures/grid_emissive.png"));
        ED_CHECK(mat_cap->textureSource(Render::TextureSlot::BaseColor).empty());

        // Verify Cylinder & Capsule survive Schema v2 `.scene.json` save/load intact!
        auto &od_s = engine.render().settings();
        od_s.transparent_particle_resolution = Render::TransparentResolution::Auto;
        od_s.transparent_auto_half_res_fill = 1.4f;
        od_s.transparent_transmittance_cull = true;
        od_s.transparent_max_particle_screen_size = 0.42f;
        od_s.transparent_overdraw_budget = 8;
        const std::string text = SceneIoBridge::serializeSceneToText(engine, "SixPrims", asset_root);
        od_s = Render::RenderSettings{};
        ED_CHECK(SceneIoBridge::loadSceneFromText(engine, text, asset_root, uids));
        ED_CHECK(engine.render().settings().transparent_particle_resolution == Render::TransparentResolution::Auto &&
                 std::fabs(engine.render().settings().transparent_auto_half_res_fill - 1.4f) < 1e-4f &&
                 engine.render().settings().transparent_transmittance_cull &&
                 std::fabs(engine.render().settings().transparent_max_particle_screen_size - 0.42f) < 1e-4f &&
                 engine.render().settings().transparent_overdraw_budget == 8u);

        ECS::Entity cyl_after = engine.world().findEntity("Prim_cylinder");
        ECS::Entity cap_after = engine.world().findEntity("Prim_capsule");
        ED_CHECK(cyl_after.valid() && cap_after.valid());
        auto fx_after = activeEntityMaterial(engine, cap_after);
        ED_CHECK(fx_after && fx_after->shading == Render::MaterialShading::SurfaceFx &&
                 fx_after->fx.depth_fade == .28f && fx_after->fx.dissolve == .43f);
        ED_CHECK(engine.world().getComponent<ECS::MeshComponent>(cyl_after)->source_kind == "cylinder");
        ED_CHECK(engine.world().getComponent<ECS::MeshComponent>(cap_after)->source_kind == "capsule");
        auto cyl_mat_after = activeEntityMaterial(engine, cyl_after);
        ED_CHECK(cyl_mat_after && cyl_mat_after->usesSurfaceLayer() && cyl_mat_after->fx.loop &&
                 cyl_mat_after->fx.duration == 4.f && cyl_mat_after->fx.sample(5.f) == .5f);
        ED_CHECK(cyl_mat_after && cyl_mat_after->hasTexture(Render::TextureSlot::BaseColor));
        ED_CHECK(cyl_mat_after && cyl_mat_after->hasTexture(Render::TextureSlot::Emissive));
        ED_CHECK(cyl_mat_after && cyl_mat_after->transmission == .72f && cyl_mat_after->ior == 1.33f &&
                 cyl_mat_after->transmission_thickness == .24f && cyl_mat_after->clearcoat == .84f &&
                 cyl_mat_after->clearcoat_roughness == .07f && cyl_mat_after->anisotropy == .56f &&
                 cyl_mat_after->anisotropy_rotation == -.87f);
    }

    // -----------------------------------------------------------------------
    // 4. AssetPipelineBridge VFS browsing
    // -----------------------------------------------------------------------
    {
        const auto root_entries = vfs.listDirectory("res://");
        ED_CHECK(!root_entries.empty());
        const auto tex_records = vfs.queryTextures(true);
        ED_CHECK(!tex_records.empty());
    }

    // -----------------------------------------------------------------------
    // An invalid active graph must not replace the current world or saved file.
    {
        const auto sentinel = engine.world().createEntity("keep-on-failure");
        const auto bad = R"({"render":{"pipeline":"graph","pipeline_graph":{"nodes":[{"id":1,"type":"hybrid_trace"}]}}})";
        std::string error;
        bool switched = false;
        ED_CHECK(!SceneIoBridge::loadSceneFromText(engine, bad, asset_root, uids, nullptr, nullptr,
                                                    &error, [&] { switched = true; }));
        ED_CHECK(!switched && error.find("Viewport Output") != std::string::npos);
        ED_CHECK(!SceneIoBridge::loadSceneFromText(engine,
            R"({"entities":[{"name":"A","parent":"B"},{"name":"B","parent":"A"}]})",
            asset_root, uids, nullptr, nullptr, &error, [&] { switched = true; }));
        ED_CHECK(!switched && error.find("cyclic parent") != std::string::npos);
        ED_CHECK(engine.world().isAlive(sentinel));
        ED_CHECK(!SceneIoBridge::loadSceneFromText(engine,
            R"({"entities":[{"components":{"ui_widget":{"kind":"not_a_widget"}}}]})",
            asset_root, uids, nullptr, nullptr, &error, [&] { switched = true; }));
        ED_CHECK(!switched && engine.world().isAlive(sentinel));
        ED_CHECK(!SceneIoBridge::loadSceneFromText(engine,
            R"({"render":{"pipeline":"graph","pipeline_graph":{"solo_node":1,"nodes":[{"id":1,"type":"hybrid_trace"}]}}})",
            asset_root, uids));
        ED_CHECK(!SceneIoBridge::loadSceneFromText(engine,
            R"({"editor":{"nodes":{"old":{"uid":"invalid"}}}})", asset_root, uids));
        ED_CHECK(engine.world().findEntity("keep-on-failure").id == sentinel.id);
        ED_CHECK(!SceneIoBridge::loadSceneFromText(engine, R"({"entities":[{"mesh":{"model":"missing-test.glb"}}]})",
                                                    asset_root, uids));
        ED_CHECK(engine.world().findEntity("keep-on-failure").id == sentinel.id);
        auto &graph = engine.render().pipelineGraph();
        graph.clear();
        graph.setName("draft");
        const auto source = graph.addNode(Render::GraphNodeKind::HybridTrace, {});
        graph.setSoloNode(source);
        ED_CHECK(graph.compile());
        auto &settings = engine.render().settings();
        settings.use_pipeline_graph = true;
        const auto path = (fs::temp_directory_path() / "genesis_editor_protect.scene.json").string();
        ED_CHECK(ResourceIO::writeFile(path, "original", 8));
        ED_CHECK(!SceneIoBridge::saveSceneToFile(engine, path, "test", asset_root, nullptr, &error));
        std::string original;
        ED_CHECK(ResourceIO::readFileTextDirect(path, original) && original == "original");
        PackageExportOptions opts;
        opts.package_path = path + ".gpkg";
        ED_CHECK(!PackageExporter::exportSceneToGpkg(engine, opts).ok);
        ED_CHECK(graph.soloNode() == source);
        settings.use_pipeline_graph = false;
        ED_CHECK(SceneIoBridge::saveSceneToFile(engine, path, "test", asset_root));
        graph.clear();
        ED_CHECK(SceneIoBridge::loadSceneFromFile(engine, path, asset_root, uids));
        ED_CHECK(!settings.use_pipeline_graph && graph.name() == "draft" && graph.nodes().size() == 1);
        ED_CHECK(graph.soloNode() == 0);
        ED_CHECK(SceneIoBridge::loadSceneFromText(engine, R"({"entities":[{"name":"Fallback","mesh":{"model":"missing-test.glb","fallback_model":"models/webgpu_validation.glb"}}]})", asset_root, uids));
        ED_CHECK(graph.name() != "draft");
        const auto saved = SceneIoBridge::serializeSceneToText(engine, "portable", asset_root);
        ED_CHECK(saved.find("missing-test.glb") != std::string::npos &&
                 saved.find("models/webgpu_validation.glb") != std::string::npos);
        ED_CHECK(SceneIoBridge::loadSceneFromText(engine, saved, asset_root, uids));
        ED_CHECK(engine.world().getComponent<ECS::MeshComponent>(engine.world().findEntity("Fallback")) != nullptr);
        fs::remove(path);
    }

    // -----------------------------------------------------------------------
    // 5. Mixed 2D + 3D Scene zero-error `.gpkg` export & runtime reload
    // -----------------------------------------------------------------------
    {
        SceneTemplates::buildAuroraShowcase(engine, uids);
        // Add an extra Sprite2D node to exercise both Label2D & Sprite2D baking!
        ECS::Entity sp2d = engine.world().createEntity("HUD Corner Logo");
        engine.world().addComponent<ECS::TransformComponent>(sp2d);
        auto &sm = engine.world().addComponent<EditorMetaComponent>(sp2d);
        sm.uid = uids.next();
        sm.kind = EditorNodeKind::Sprite2D;
        sm.canvas_pos = Math::Vec2(960.0f, 32.0f);
        sm.canvas_size = Math::Vec2(96.0f, 96.0f);
        sm.canvas_texture = "textures/checker_albedo.png";

        auto &graph = engine.render().pipelineGraph();
        graph.loadPreset(Render::PipelinePreset::CinematicPbr);
        const auto cloud = graph.addNode(Render::GraphNodeKind::GaussianSplats, {});
        graph.findNode(cloud)->asset = ResourceIO::joinPath(asset_root, "splats/genesis_gaussians.ply");
        engine.render().settings().use_pipeline_graph = true;

        const fs::path mixed_gpkg = fs::temp_directory_path() / "genesis_test_mixed_2d_3d.gpkg";
        PackageExportOptions opts;
        opts.package_path = mixed_gpkg.string();
        opts.package_name = "Mixed 2D+3D Showcase";
        opts.asset_root = asset_root;
        const PackageExportResult exp = PackageExporter::exportSceneToGpkg(engine, opts);
        ED_CHECK(exp.ok);
        ED_CHECK(exp.package_bytes > 256);

        // Load into engine via runtime AssetPackage path (identical to GenesisDemo Asset Package Browser!)
        std::string pkg_err;
        auto pkg = engine.loadAssetPackage(mixed_gpkg.string(), &pkg_err);
        ED_CHECK(pkg != nullptr);
        if (pkg)
        {
            const std::string pkg_root = engine.packageRoot();
            const nlohmann::json mf = nlohmann::json::parse(pkg->manifestJson(), nullptr, false);
            const std::string scene_rel = mf.value("scene", std::string());
            ED_CHECK(!scene_rel.empty());

            SceneTemplates::resetSceneClean(engine, uids);
            const auto lr = Scene::loadFromFile(engine, ResourceIO::joinPath(pkg_root, scene_rel), pkg_root);
            ED_CHECK(lr.ok);

            ED_CHECK(engine.render().settings().use_pipeline_graph);
            const auto *stored = graph.findNode(cloud);
            ED_CHECK(stored && ResourceIO::fileExists(stored->asset));
            ED_CHECK(stored && ResourceIO::samePhysicalFile(stored->asset,
                ResourceIO::joinPath(pkg_root, "splats/genesis_gaussians.ply")));
            engine.render().settings().use_pipeline_graph = false;
            ECS::Entity banner = engine.world().findEntity("HUD Studio Banner");
            ECS::Entity logo = engine.world().findEntity("HUD Corner Logo");
            ED_CHECK(banner.valid() && engine.world().hasComponent<ECS::TextComponent>(banner));
            ED_CHECK(logo.valid() && engine.world().hasComponent<ECS::SpriteAnimationComponent>(logo));
            engine.unloadAssetPackage();
        }
        std::error_code ec;
        fs::remove(mixed_gpkg, ec);
    }

    // -----------------------------------------------------------------------
    // 6. 1:1 `3d particles` Replica `.gpkg` export & runtime parity check
    // -----------------------------------------------------------------------
    {
        SceneTemplates::buildOriginalParticlesReplica(engine, uids, asset_root);
        const fs::path rep_gpkg = fs::temp_directory_path() / "genesis_test_particles_replica.gpkg";
        PackageExportOptions opts;
        opts.package_path = rep_gpkg.string();
        opts.package_name = "3D Particles Replica";
        opts.asset_root = asset_root;
        const PackageExportResult exp = PackageExporter::exportSceneToGpkg(engine, opts);
        ED_CHECK(exp.ok);

        std::string pkg_err;
        auto pkg = engine.loadAssetPackage(rep_gpkg.string(), &pkg_err);
        ED_CHECK(pkg != nullptr);
        if (pkg)
        {
            ED_CHECK(pkg->find("textures/particle_soft.png") != nullptr);
            const std::string pkg_root = engine.packageRoot();
            const nlohmann::json mf = nlohmann::json::parse(pkg->manifestJson(), nullptr, false);
            const std::string scene_rel = mf.value("scene", std::string());

            SceneTemplates::resetSceneClean(engine, uids);
            const auto lr = Scene::loadFromFile(engine, ResourceIO::joinPath(pkg_root, scene_rel), pkg_root);
            ED_CHECK(lr.ok);
            ED_CHECK(lr.scripts >= 1); // Parametric motion Lua script attached!

            ECS::World &w = engine.world();
            ED_CHECK(w.findEntity("MainCamera").valid());
            ED_CHECK(w.findEntity("Sun").valid());
            ED_CHECK(w.findEntity("Particle Ground").valid());
            ED_CHECK(w.findEntity("Particle Occluder 0").valid());
            ED_CHECK(w.findEntity("Particle Occluder 1").valid());

            ECS::Entity fount = w.findEntity("Particle Fountain");
            ECS::Entity burst = w.findEntity("Particle One Shot");
            ECS::Entity local = w.findEntity("Particle Moving Local");
            ECS::Entity ring = w.findEntity("Particle World Ring");
            ED_CHECK(fount.valid() && burst.valid() && local.valid() && ring.valid());

            const auto *pf = w.getComponent<ECS::ParticleEmitterComponent>(fount);
            ED_CHECK(pf && pf->capacity == 1400 && pf->collision_enabled && pf->additive);
            ED_CHECK(pf && pf->color_gradient.size() == 3 && pf->size_curve.size() == 3);
            ED_CHECK(w.hasComponent<ECS::TextComponent>(fount));

            const auto *pl = w.getComponent<ECS::ParticleEmitterComponent>(local);
            ED_CHECK(pl && pl->local_coords == true && pl->shape == ECS::EmissionShape::Box);

            const auto *pr = w.getComponent<ECS::ParticleEmitterComponent>(ring);
            ED_CHECK(pr && pr->local_coords == false && pr->shape == ECS::EmissionShape::Ring);

            // Verify generated `__EditorMotionDriver` Lua script compiles, executes cleanly,
            // and drives both `Particle Moving Local` (sine trajectory) and `Particle World Ring` (Y spin)!
            ECS::Entity driver = w.findEntity("__EditorMotionDriver");
            ED_CHECK(driver.valid() && w.hasComponent<ECS::ScriptComponent>(driver));
            if (engine.hasScript())
            {
                const uint32_t errs_before = engine.script().errorCount();
                engine.script().update(w, 0.5f);
                ED_CHECK(engine.script().errorCount() == errs_before);

                const auto *tl = w.getComponent<ECS::TransformComponent>(local);
                const float exp_x = 2.0f + std::sin(0.5f * 1.2f) * 0.8f;
                const float exp_y = 1.0f + std::sin(0.5f * 1.7f) * 0.2f;
                ED_CHECK(tl && std::fabs(tl->position.x - exp_x) < 1e-3f);
                ED_CHECK(tl && std::fabs(tl->position.y - exp_y) < 1e-3f);

                const auto *tr = w.getComponent<ECS::TransformComponent>(ring);
                const float exp_yaw = Math::toDegrees(0.35f) * 0.5f;
                ED_CHECK(tr && std::fabs(tr->eulerAnglesDegrees().y - exp_yaw) < 1e-2f);
            }

            engine.unloadAssetPackage();
        }
        std::error_code ec;
        fs::remove(rep_gpkg, ec);
    }

    // 7. Load a project as the Editor does, then run the package with no source tree.
    {
        SceneTemplates::resetSceneClean(engine, uids);
        const auto tmp = fs::temp_directory_path() /
                         ("genesis_editor_game_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        const auto project = tmp / "project";
        auto write = [&](const std::string &rel, const std::string &text) {
            const auto path = project / rel;
            fs::create_directories(path.parent_path());
            ED_CHECK(ResourceIO::writeFile(path.string(), text.data(), text.size()));
        };
        write("genesis.project.json", R"json({"name":"Driver","entry_scene":"scenes/main.scene.json",
            "scenes":{"main":"scenes/main.scene.json","other":"scenes/not-exported.scene.json"},
            "input_actions":{"pause":["p","escape"]},"storage_namespace":"driver"})json");
        write("scenes/main.scene.json", R"json({"entities":[
            {"name":"GameController","components":{"script":{"path":"res://scripts/main.lua"}}},
            {"name":"Inline","components":{"script":{"code":"require('lib/juice.lua')"}}},
            {"name":"JsController","components":{"script":{"path":"scripts/controller.js","language":"js"}}}
        ]})json");
        write("scripts/main.lua", R"lua(
            -- require("lib.unused")
            --[=[require("missing")]=]
            local example = "require('missing')"
            local score = require('lib.studio')
            local level = require "lib.level1_data"
            function start(id)
                genesis.set_position(id, score, #asset_text(level.texture), #asset_text("audio/jump.wav"))
            end
        )lua");
        write("scripts/lib/studio.lua", "return require('lib.math_util') + 2");
        write("scripts/lib/level1_data.lua", "return {texture = 'textures/hero.png'}");
        write("scripts/lib/juice.lua", "return {}");
        write("scripts/controller.js", "/* require('missing') */ var math = require('./lib/math_util');");
        write("scripts/lib/math_util.js", "exports.value = 40;");
        write("scripts/lib/unused.lua", "return 0");
        write("scripts/.genesis/cache.lua", "return 0");
        write("scripts/main.lua.import", "metadata");
        write("textures/hero.png", "hero");
        write("textures/unused.png", "unused");
        write("audio/jump.wav", "sfx");
        ED_CHECK(SceneIoBridge::loadSceneFromFile(engine, (project / "scenes/main.scene.json").string(),
                                                  project.string(), uids));
        PackageExportOptions opts;
        opts.asset_root = project.string();
        opts.source_scene = (project / "scenes/main.scene.json").string();
        opts.package_name = "EditorGameModules";
        opts.package_path = (tmp / "game.gpkg").string();
        opts.staging_dir = (tmp / "stage").string();

        const auto missing = PackageExporter::exportSceneToGpkg(engine, opts);
        ED_CHECK(!missing.ok && missing.error.find("lib/math_util.lua") != std::string::npos);
        ED_CHECK(!fs::exists(opts.package_path));
        std::error_code ec;
        const auto helper = project / "scripts/lib/math_util.lua";
        fs::create_symlink(project / "scripts/lib/unused.lua", helper, ec);
        if (!ec)
        {
            const auto linked = PackageExporter::exportSceneToGpkg(engine, opts);
            ED_CHECK(!linked.ok && linked.error.find("lib/math_util.lua") != std::string::npos);
            fs::remove(helper);
        }
        for (const char *invalid : {"return require('../outside')", "return require('lib.' .. name)"})
        {
            write("scripts/lib/math_util.lua", invalid);
            const auto rejected = PackageExporter::exportSceneToGpkg(engine, opts);
            ED_CHECK(!rejected.ok && rejected.error.find("require") != std::string::npos);
            ED_CHECK(!fs::exists(opts.package_path));
        }
        write("scripts/lib/math_util.lua", "return 40");
        const auto result = PackageExporter::exportSceneToGpkg(engine, opts);
        ED_CHECK(result.ok);
        SceneTemplates::resetSceneClean(engine, uids);
        fs::remove_all(project);
        fs::remove_all(opts.staging_dir);
        auto pkg = result.ok ? engine.loadAssetPackage(opts.package_path) : nullptr;
        ED_CHECK(pkg != nullptr);
        if (pkg)
        {
            for (const char *rel : {"scripts/main.lua", "scripts/lib/studio.lua", "scripts/lib/math_util.lua",
                                    "scripts/lib/level1_data.lua", "scripts/controller.js", "scripts/lib/math_util.js",
                                    "scripts/lib/juice.lua", "textures/hero.png", "audio/jump.wav"})
                ED_CHECK(pkg->find(rel) != nullptr);
            for (const char *rel : {"scripts/lib/unused.lua", "scripts/.genesis/cache.lua",
                                    "scripts/main.lua.import", "textures/unused.png"})
                ED_CHECK(pkg->find(rel) == nullptr);
            const auto manifest = nlohmann::json::parse(pkg->manifestJson());
            const auto &root = engine.packageRoot();
            const auto scene = ResourceIO::joinPath(root, manifest.at("scene").get<std::string>());
            Game::ProjectManifest game;
            ED_CHECK(pkg->find("genesis.project.json") != nullptr);
            ED_CHECK(Game::ProjectManifest::loadFromPath(root, game));
            ED_CHECK(game.resolvedEntryScene() == scene && game.scenes.size() == 1);
            ED_CHECK(game.input_actions["pause"] == std::vector<std::string>({"p", "escape"}));
            ED_CHECK(game.storage_namespace == "driver");
            const auto loaded = Scene::loadFromFile(engine, scene, root);
            ED_CHECK(loaded.ok && loaded.scripts == 3);
            auto &world = engine.world();
            const auto entity = world.findEntity("GameController");
            const auto *sc = world.getComponent<ECS::ScriptComponent>(entity);
            ED_CHECK(sc && sc->asset_root == root && sc->script_path == ResourceIO::joinPath(root, "scripts/main.lua"));
            if (engine.hasScript())
            {
                engine.script().clearModuleCache();
                const auto errors = engine.script().errorCount();
                engine.script().update(world, 1.f / 60.f);
                ED_CHECK(sc && sc->loaded && engine.script().errorCount() == errors);
                const auto *t = world.getComponent<ECS::TransformComponent>(entity);
                ED_CHECK(t && t->position == Math::Vec3(42.f, 4.f, 3.f));
            }
            engine.unloadAssetPackage();
        }
        fs::remove_all(tmp, ec);
    }

    // 8. Reuse the engine and GPU, as the editor does when switching games.
    {
        const auto tmp = fs::temp_directory_path() /
                         ("genesis_switch_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        Studio::Project dodge, cards;
        std::string error;
        ED_CHECK(Studio::create((tmp / "A").string(), "Dodge", {"2d_top_down"}, dodge, error));
        ED_CHECK(Studio::create((tmp / "B").string(), "Cards", {"2d_ui_card"}, cards, error));

        using Event = Render::CameraEvent;
        GamePreviewPlayback preview;
        auto play = [&](const Studio::Project &project) {
            const auto root = fs::path(project.scene).parent_path().parent_path().string();
            const bool opened = SceneIoBridge::loadSceneFromFile(
                engine, project.scene, root, uids, nullptr, nullptr, &error, [&] {
                    engine.setAssetDir(root);
                    engine.assets().mountRoot(root);
                });
            ED_CHECK(opened);
            if (!opened) return;
            preview.onGameReplaced(engine);
            preview.sync(engine, true, WorkspaceTab::GamePreview);
            ED_CHECK(!engine.hasPendingSceneLoad() && !engine.physics().paused());
            ED_CHECK(engine.gameUI().widgets().empty());
            ED_CHECK(engine.render().commandBuffers(Event::AfterPost).empty());
            ED_CHECK(engine.render().commandBuffers(Event::Overlay).empty());
            const auto frame = engine.render().stats().frame_index;
            ED_CHECK(engine.tick() && engine.tick());
            ED_CHECK(engine.render().stats().frame_index > frame);
            ED_CHECK(!engine.input().spaceDown());
            ED_CHECK(engine.collectScriptErrors().empty());
            const bool is_dodge = project.design.archetype == "2d_top_down";
            const auto &post = engine.render().commandBuffers(Event::AfterPost);
            ED_CHECK(is_dodge ? post.size() == 1 && post.front()->name() == "neon_dodge" : post.empty());
            ED_CHECK(engine.render().commandBuffers(Event::Overlay).size() == 1);
            const auto &widgets = engine.gameUI().widgets();
            ED_CHECK(!widgets.empty() && widgets.back().id == (is_dodge ? "launch" : "start"));
        };

        play(dodge);
        engine.input().injectKey(SDL_SCANCODE_SPACE, true);
        ED_CHECK(engine.tick() && engine.input().spaceDown()); // Leave a held key in A.
        engine.physics().setPaused(true);
        engine.requestLoadScene(dodge.scene);
        preview.sync(engine, true, WorkspaceTab::GameLibrary);
        ED_CHECK(engine.tick() && engine.hasPendingSceneLoad());
        play(cards);
        engine.input().injectKey(SDL_SCANCODE_SPACE, true); // Leave a queued event in B.
        play(dodge);
        SceneTemplates::resetSceneClean(engine, uids);
        engine.setAssetDir(asset_root);
        engine.assets().mountRoot(asset_root);
        std::error_code ec;
        fs::remove_all(tmp, ec);
    }

    // 9. Backgrounding a game freezes playback without changing authored flags.
    {
        GamePreviewPlayback preview;
        ED_CHECK(engine.hasAudio() && engine.hasScript());
        if (engine.hasAudio() && engine.hasScript())
        {
            auto &server = engine.audio();
            auto &world = engine.world();
            auto &music = world.addComponent<ECS::AudioStreamPlayerComponent>(world.createEntity("Music"));
            music.stream = std::make_shared<Audio::AudioStreamGenerator>(Audio::AudioWaveform::SynthChord,
                                                                         220.f, 0.4f, 0.0, 48000);
            music.autoplay = music.loop = true;
            preview.sync(engine, true, WorkspaceTab::GamePreview);
            ED_CHECK(engine.tick());
            const auto id = music.runtime_voice;
            ED_CHECK(id != Audio::kInvalidVoiceId && server.isPlaying(id));
            server.mixFramesToVector(512);
            const auto position = server.playbackPosition(id);
            ED_CHECK(position > 0.0);
            const auto lua_frame = engine.script().frameIndex();
            const auto js_frame = engine.hasJS() ? engine.js().frameIndex() : 0;
            for (const auto tab : {WorkspaceTab::GameLibrary, WorkspaceTab::GameStudio, WorkspaceTab::Space3D,
                                   WorkspaceTab::Space2D, WorkspaceTab::Pipeline})
            {
                preview.sync(engine, true, tab);
                ED_CHECK(engine.tick() && engine.script().enabled && engine.script().frameIndex() == lua_frame);
                if (engine.hasJS()) ED_CHECK(engine.js().enabled && engine.js().frameIndex() == js_frame);
                ED_CHECK(server.activeVoiceCount() == 0);
                ED_CHECK(music.playing && !music.paused && music.runtime_voice == id);
                ED_CHECK(server.playbackPosition(id) == position);
            }
            preview.sync(engine, true, WorkspaceTab::GamePreview);
            ED_CHECK(engine.script().enabled && server.activeVoiceCount() == 1);
            ED_CHECK(server.playbackPosition(id) == position);
            server.mixFramesToVector(512);
            ED_CHECK(server.playbackPosition(id) > position);
            ED_CHECK(engine.tick() && engine.script().frameIndex() == lua_frame + 1);
            if (engine.hasJS()) ED_CHECK(engine.js().frameIndex() == js_frame + 1);

            server.setSuspended(true);
            preview.sync(engine, true, WorkspaceTab::GameStudio);
            preview.sync(engine, true, WorkspaceTab::GamePreview);
            ED_CHECK(server.activeVoiceCount() == 0);
            server.setSuspended(false);
            ED_CHECK(server.activeVoiceCount() == 1);

            // Switching to a non-game scene must neither revive the old track
            // nor leave the next scene's mixer suspended.
            preview.sync(engine, true, WorkspaceTab::GameLibrary);
            SceneTemplates::resetSceneClean(engine, uids);
            preview.onGameReplaced(engine);
            preview.sync(engine, false, WorkspaceTab::Space3D);
            ED_CHECK(engine.script().enabled && !server.isPlaying(id));
            const auto next = server.play(std::make_shared<Audio::AudioStreamGenerator>());
            ED_CHECK(server.activeVoiceCount() == 1);
            server.stop(next);
        }
    }

    // 10. Full engine ticks and captures must pause gameplay, not the viewport.
    {
        GamePreviewPlayback preview;
        auto &world = engine.world();
        auto &physics = engine.physics();
        physics.settings() = Physics::PhysicsSettings{};
        physics.resetAccumulator();
        const auto e = world.createEntity("Moving sprite");
        auto &transform = world.addComponent<ECS::TransformComponent>(e);
        auto &body = world.addComponent<ECS::RigidBodyComponent>(e);
        body.use_gravity = false;
        body.linear_damping = 0.f;
        body.linear_velocity = Math::Vec3(6.f, 0.f, 0.f);
        auto &sprite = world.addComponent<ECS::SpriteAnimationComponent>(e);
        sprite.texture = ResourceIO::joinPath(asset_root, "textures/particle_soft.png");
        sprite.fps = 60.f;
        auto &emitter = world.addComponent<ECS::ParticleEmitterComponent>(e);
        emitter.emission_rate = 120.f;

        preview.sync(engine, true, WorkspaceTab::GamePreview);
        ED_CHECK(engine.tick());
        ED_CHECK(std::fabs(transform.position.x - 0.1f) < 1e-5f && sprite.frame == 1);
        ED_CHECK(emitter.fixed_steps == 1 && emitter.alive_count > 0);
        const auto time = engine.uptimeSeconds();
        const auto steps = physics.stepCount();
        const auto frame = engine.render().stats().frame_index;
        const float phase = sprite.time;
        const auto x = transform.position.x;
        transform.setPosition(Math::Vec3(x, 3.f, 0.f));
        sprite.size = 42.f;
        for (const auto tab : {WorkspaceTab::Space3D, WorkspaceTab::Space2D, WorkspaceTab::GameStudio})
        {
            preview.sync(engine, true, tab);
            ED_CHECK(engine.tick() && engine.simulationDelta() == 0.f);
            ED_CHECK(transform.position.x == x && transform.world_matrix.translation().y == 3.f);
            ED_CHECK(sprite.playing && sprite.frame == 1 && sprite.time == phase);
            const auto &items = engine.animation().screenItems();
            ED_CHECK(items.size() == 1 && items.front().width == 42.f);
            ED_CHECK(emitter.enabled && emitter.emitting && emitter.fixed_steps == 1);
        }
        ED_CHECK(engine.render().stats().frame_index > frame);
        std::vector<uint8_t> pixels;
        uint32_t width = 0, height = 0;
        ED_CHECK(engine.captureFrame(pixels, width, height) && !pixels.empty());
        ED_CHECK(engine.uptimeSeconds() == time && physics.stepCount() == steps);
        ED_CHECK(sprite.frame == 1 && emitter.fixed_steps == 1);

        // Resume with exactly one simulation frame, not the time spent away.
        preview.sync(engine, true, WorkspaceTab::GamePreview);
        ED_CHECK(engine.tick() && engine.uptimeSeconds() == time + cfg.fixed_delta_time);
        ED_CHECK(std::fabs(transform.position.x - 0.2f) < 1e-5f && physics.stepCount() == steps + 2);
        ED_CHECK(sprite.frame == 2 && emitter.fixed_steps == 2);

        // Changing the timeline switch while away affects only automatic VFX.
        preview.sync(engine, true, WorkspaceTab::GameLibrary);
        preview.vfx_playing = false;
        preview.sync(engine, true, WorkspaceTab::GamePreview);
        ED_CHECK(engine.tick() && sprite.frame == 3 && emitter.fixed_steps == 2);
        ED_CHECK(engine.particles().enabled && physics.stepCount() == steps + 4);

        physics.setPaused(true);
        sprite.playing = false;
        engine.particles().enabled = false;
        if (engine.hasScript()) engine.script().enabled = false;
        preview.sync(engine, true, WorkspaceTab::Pipeline);
        preview.vfx_playing = true;
        preview.sync(engine, true, WorkspaceTab::GamePreview);
        ED_CHECK(engine.tick() && physics.paused() && physics.stepCount() == steps + 4);
        ED_CHECK(!sprite.playing && sprite.frame == 3 && !engine.particles().enabled && emitter.fixed_steps == 2);
        if (engine.hasScript()) ED_CHECK(!engine.script().enabled);
        engine.animation().enabled = false;
        preview.sync(engine, true, WorkspaceTab::Space2D);
        ED_CHECK(engine.tick());
        preview.sync(engine, true, WorkspaceTab::GamePreview);
        ED_CHECK(!engine.animation().enabled && !engine.particles().enabled && physics.paused());
        engine.animation().enabled = engine.particles().enabled = true;
        if (engine.hasScript()) engine.script().enabled = true;

        // The same tabs in an ordinary editing scene have no workspace pause.
        preview.sync(engine, true, WorkspaceTab::GameStudio);
        SceneTemplates::resetSceneClean(engine, uids);
        preview.onGameReplaced(engine);
        BottomPanels timeline;
        SelectionManager fx_selection;
        UndoRedoManager fx_history;
        timeline.initialize(&engine, &fx_selection, &fx_history);
        timeline.scrubTimelineTo(23.5f);
        timeline.tick(.1f, false);
        ED_CHECK(timeline.timelineTime() == 23.5f);
        timeline.scrubTimelineTo(0.f);
        timeline.tick(.25f, true);
        ED_CHECK(timeline.timelineTime() == .25f);
        timeline.shutdown();
        const auto next = world.createEntity("Editor effect");
        auto &effect = world.addComponent<ECS::SpriteAnimationComponent>(next);
        effect.fps = 60.f;
        auto &particles = world.addComponent<ECS::ParticleEmitterComponent>(next);
        preview.sync(engine, false, WorkspaceTab::Space3D);
        ED_CHECK(engine.tick() && effect.frame == 1 && particles.fixed_steps == 1);
        preview.sync(engine, false, WorkspaceTab::GameLibrary);
        ED_CHECK(engine.tick() && effect.frame == 2 && particles.fixed_steps == 2);
        preview.vfx_playing = false;
        preview.sync(engine, false, WorkspaceTab::Space2D);
        ED_CHECK(engine.tick() && effect.frame == 3 && particles.fixed_steps == 2);
        engine.particles().update(world, cfg.fixed_delta_time); // Manual timeline scrub.
        ED_CHECK(particles.fixed_steps == 3);
    }

    // 13. P1-4: PackageExporter embeds config/dependency_closure.json & enforces max_package_bytes
    {
        SceneTemplates::resetSceneClean(engine, uids);
        const std::string p14_scene = (fs::path(asset_root) / "scenes/p14_resource_budget_showcase.scene.json").string();
        std::string load_err;
        ED_CHECK(SceneIoBridge::loadSceneFromFile(engine, p14_scene, asset_root, uids, nullptr, nullptr, &load_err));

        const std::string gpkg_ok = (fs::temp_directory_path() / "genesis_p14_closure_ok.gpkg").string();
        PackageExportOptions ok_opts;
        ok_opts.package_path = gpkg_ok;
        ok_opts.package_name = "P14ClosureCheck";
        ok_opts.asset_root = asset_root;
        ok_opts.emit_closure_manifest = true;
        const auto ok_res = PackageExporter::exportSceneToGpkg(engine, ok_opts);
        ED_CHECK(ok_res.ok);
        ED_CHECK(ok_res.closure_node_count >= 14u);
        ED_CHECK(ok_res.closure_missing_count == 0u);
        ED_CHECK(ok_res.closure_cycle_count == 0u);
        ED_CHECK(ok_res.estimated_gpu_bytes > 0u);

        AssetPackage pkg;
        ED_CHECK(pkg.loadFromFile(gpkg_ok));
        std::string closure_json;
        ED_CHECK(pkg.readText("config/dependency_closure.json", closure_json));
        const auto cdoc = nlohmann::json::parse(closure_json, nullptr, false);
        ED_CHECK(cdoc.is_object() && cdoc.value("complete", false));

        // Enforcing a tiny max_package_bytes budget rejects oversized packages cleanly.
        const std::string gpkg_over = (fs::temp_directory_path() / "genesis_p14_over_budget.gpkg").string();
        PackageExportOptions tight_opts = ok_opts;
        tight_opts.package_path = gpkg_over;
        tight_opts.max_package_bytes = 1024;
        const auto over_res = PackageExporter::exportSceneToGpkg(engine, tight_opts);
        ED_CHECK(!over_res.ok);
        ED_CHECK(!fs::exists(gpkg_over));
        std::error_code rm_ec;
        fs::remove(gpkg_ok, rm_ec);
    }

    // 14. P4-1: TrailRenderer3D component, MCP VFX edits, VFX Showcase & .vfx.json .gpkg closure
    {
        SceneTemplates::buildVfxShowcase(engine, uids, asset_root);
        ECS::World &w = engine.world();
        const ECS::Entity exp_root = w.findEntity("VFX_Explosion");
        const ECS::Entity comet = w.findEntity("VFX_CometTrail");
        ED_CHECK(exp_root.valid() && comet.valid());
        ED_CHECK(w.hasComponent<ECS::ParticleEmitterComponent>(exp_root));
        ED_CHECK(w.hasComponent<ECS::TrailRendererComponent>(comet));

        // Verify TrailRenderer descriptor JSON capture/restore and object-level MCP property edits.
        const auto *tdesc = findComponentDescriptor("trail_renderer");
        ED_CHECK(tdesc && tdesc->has(engine, comet));
        const auto snap_before = tdesc->capture_json(engine, comet);
        ED_CHECK(snap_before.is_object() && snap_before.contains("width_start"));

        SelectionManager sel;
        UndoRedoManager hist;
        EditorCommands cmds(engine, sel, hist);
        const std::string exp_uid = std::to_string(uidOf(w, exp_root));
        const std::string comet_uid = std::to_string(uidOf(w, comet));
        const auto insp = cmds.execute({{"op", "inspect"}, {"uids", {exp_uid, comet_uid}}}, "", false, {});
        ED_CHECK(insp.value("ok", false));
        const std::string ver = insp.at("version").get<std::string>();
        const auto applied = cmds.execute({
            {"op", "apply"},
            {"version", ver},
            {"edits", {
                {{"uid", exp_uid}, {"path", "particles.vortex_strength"}, {"value", 4.5}},
                {{"uid", exp_uid}, {"path", "particles.gpu_simulation"}, {"value", true}},
                {{"uid", exp_uid}, {"path", "particles.render_mode"}, {"value", 4}},
                {{"uid", exp_uid}, {"path", "particles.mesh_source"}, {"value", "Ring Geometry"}},
                {{"uid", exp_uid}, {"path", "particles.soft_distance"}, {"value", .52}},
                {{"uid", comet_uid}, {"path", "trail_renderer.width_start"}, {"value", 0.44}},
            }},
        }, "", false, {});
        ED_CHECK(applied.value("ok", false));
        ED_CHECK(std::fabs(w.getComponent<ECS::ParticleEmitterComponent>(exp_root)->vortex_strength - 4.5f) < 1e-4f);
        ED_CHECK(std::fabs(w.getComponent<ECS::TrailRendererComponent>(comet)->width_start - 0.44f) < 1e-4f);

        // Save VFX asset & re-instantiate into the scene.
        const fs::path tmp_vfx = fs::temp_directory_path() / "genesis_editor_p41_test.vfx.json";
        std::string verr;
        ED_CHECK(Particles::saveVfxToFile(w, exp_root, tmp_vfx.string(), asset_root, "SavedBoom", &verr));
        const auto spawned = Particles::instantiateVfxFromFile(w, tmp_vfx.string(), asset_root);
        ED_CHECK(spawned.ok && spawned.root.valid() && spawned.entities.size() == 4u);
        const auto *copy = w.getComponent<ECS::ParticleEmitterComponent>(spawned.root);
        ED_CHECK(copy && copy->gpu_simulation && !copy->gpu.id);
        ED_CHECK(copy && copy->render_mode == ECS::ParticleRenderMode::Mesh && copy->mesh_source == "Ring Geometry");
        ED_CHECK(copy && std::fabs(copy->soft_distance - .52f) < 1e-5f);
        const auto *desc = findComponentDescriptor("particles");
        const auto snapshot = desc->capture_json(engine, exp_root);
        ED_CHECK(snapshot.value("gpu_simulation", false) && !snapshot.contains("gpu_active"));
        desc->restore_json(engine, exp_root, snapshot);
        ED_CHECK(w.getComponent<ECS::ParticleEmitterComponent>(exp_root)->gpu_simulation);
        std::error_code ec;
        fs::remove(tmp_vfx, ec);

        // Load assets/scenes/vfx_studio.scene.json, export to .gpkg, verify .vfx.json files are packaged!
        SceneTemplates::resetSceneClean(engine, uids);
        const std::string vfx_scene = ResourceIO::joinPath(asset_root, "scenes/vfx_studio.scene.json");
        std::string lname, lerr;
        ED_CHECK(SceneIoBridge::loadSceneFromFile(engine, vfx_scene, asset_root, uids, &lname, nullptr, &lerr));
        const fs::path vfx_gpkg = fs::temp_directory_path() / "genesis_editor_p41_vfx_studio.gpkg";
        PackageExportOptions vopts;
        vopts.package_name = "VfxStudioP41";
        vopts.package_path = vfx_gpkg.string();
        vopts.asset_root = asset_root;
        vopts.source_scene = vfx_scene;
        const auto vexp = PackageExporter::exportSceneToGpkg(engine, vopts);
        ED_CHECK(vexp.ok);
        if (vexp.ok)
        {
            AssetPackage pkg;
            ED_CHECK(pkg.loadFromFile(vfx_gpkg.string()));
            ED_CHECK(pkg.exists("vfx/explosion.vfx.json"));
            ED_CHECK(pkg.exists("vfx/hit_impact.vfx.json"));
            ED_CHECK(pkg.exists("scripts/vfx_studio.lua"));
            SceneTemplates::resetSceneClean(engine, uids);
            const fs::path extract_dir = fs::temp_directory_path() / "genesis_editor_p41_vfx_extract";
            fs::remove_all(extract_dir, ec);
            ED_CHECK(pkg.extractAll(extract_dir.string()));
            const auto rl = Scene::loadFromFile(engine, (extract_dir / "scenes/VfxStudioP41.scene.json").string(),
                                                extract_dir.string());
            ED_CHECK(rl.ok && engine.world().findEntity("VFX_CometTrail").valid());
            ED_CHECK(engine.world().hasComponent<ECS::TrailRendererComponent>(
                engine.world().findEntity("VFX_CometTrail")));
            fs::remove_all(extract_dir, ec);
        }
        fs::remove(vfx_gpkg, ec);
    }

    // 15. P4-2: AnimationTree component, MCP edits, Animation Showcase, .animgraph.json & .gpkg closure
    {
        const auto ast = SceneTemplates::buildAnimationShowcase(engine, uids, asset_root);
        ED_CHECK(ast.orbit_distance > 1.0f);
        ECS::World &w = engine.world();
        ECS::Entity hero_sm = w.findEntity("Hero_StateMachine");
        ECS::Entity hero_bs2 = w.findEntity("Hero_BlendSpace2D");
        ED_CHECK(hero_sm.valid() && hero_bs2.valid());
        ED_CHECK(w.hasComponent<ECS::AnimationTreeComponent>(hero_sm));
        ED_CHECK(w.hasComponent<ECS::AnimationTreeComponent>(hero_bs2));

        const auto *adesc = findComponentDescriptor("animation_tree");
        ED_CHECK(adesc != nullptr && adesc->has(engine, hero_sm));
        // Standalone AnimationPlayer component: add to a non-skeletal Box node, edit via MCP + Undo/Redo, serialize/reload!
        const auto *apdesc = findComponentDescriptor("animation_player");
        ED_CHECK(apdesc != nullptr && apdesc->has(engine, hero_sm));
        ECS::Entity solo_box = w.createEntity("SoloAnimBox");
        w.addComponent<ECS::TransformComponent>(solo_box).position = Math::Vec3(0.0f, 1.0f, 0.0f);
        w.addComponent<EditorMetaComponent>(solo_box).uid = uids.next();
        setEntityPrimitiveMesh(engine, solo_box, "box", 1.0f, 4);
        ED_CHECK(!apdesc->has(engine, solo_box));
        apdesc->add_default(engine, solo_box);
        ED_CHECK(apdesc->has(engine, solo_box));
        const auto ap_snap = apdesc->capture_json(engine, solo_box);
        ED_CHECK(ap_snap.value("initial_clip", "") == "Hover");
        {
            UndoRedoManager ap_undo;
            SelectionManager ap_sel;
            EditorCommands apcmds(engine, ap_sel, ap_undo);
            const std::string box_uid = std::to_string(uidOf(w, solo_box));
            const auto insp = apcmds.execute({{"op", "inspect"}, {"uids", {box_uid}}}, "", false, {});
            ED_CHECK(insp.value("ok", false));
            const auto applied = apcmds.execute({
                {"op", "apply"}, {"version", insp.at("version")},
                {"edits", {
                    {{"uid", box_uid}, {"path", "animation_player.speed"}, {"value", 2.25}},
                    {{"uid", box_uid}, {"path", "animation_player.auto_play"}, {"value", false}}
                }}
            }, "", false, {});
            ED_CHECK(applied.value("ok", false));
            ED_CHECK(std::fabs(w.getComponent<ECS::AnimationPlayerComponent>(solo_box)->player.speed() - 2.25f) < 1e-4f);
            ED_CHECK(!w.getComponent<ECS::AnimationPlayerComponent>(solo_box)->auto_play);
            ED_CHECK(ap_undo.undo());
            ED_CHECK(w.getComponent<ECS::AnimationPlayerComponent>(solo_box)->auto_play);
        }
        apdesc->remove(engine, solo_box);
        ED_CHECK(!apdesc->has(engine, solo_box));
        w.destroyEntity(solo_box);
        const auto snap = adesc->capture_json(engine, hero_sm);
        ED_CHECK(snap.is_object() && snap.value("kind", "") == "Genesis.AnimationTree");
        adesc->remove(engine, hero_sm);
        ED_CHECK(!adesc->has(engine, hero_sm));
        adesc->restore_json(engine, hero_sm, snap);
        ED_CHECK(adesc->has(engine, hero_sm));

        // MCP property edit + Undo/Redo on animation_tree.active and animation_tree.initial_state
        UndoRedoManager anim_undo;
        SelectionManager anim_sel;
        EditorCommands acmds(engine, anim_sel, anim_undo);
        const std::string hero_uid = std::to_string(uidOf(w, hero_sm));
        const auto ainsp = acmds.execute({{"op", "inspect"}, {"uids", {hero_uid}}}, "", false, {});
        ED_CHECK(ainsp.value("ok", false));
        const std::string aver = ainsp.at("version").get<std::string>();
        const auto edit_res = acmds.execute({
            {"op", "apply"},
            {"version", aver},
            {"edits", {
                {{"uid", hero_uid}, {"path", "animation_tree.active"}, {"value", false}},
                {{"uid", hero_uid}, {"path", "animation_tree.initial_state"}, {"value", "Wave"}}
            }}
        }, "", false, {});
        ED_CHECK(edit_res.value("ok", false));
        ED_CHECK(!w.getComponent<ECS::AnimationTreeComponent>(hero_sm)->tree.active);
        ED_CHECK(w.getComponent<ECS::AnimationTreeComponent>(hero_sm)->tree.initial_state == "Wave");
        ED_CHECK(anim_undo.undo());
        ED_CHECK(w.getComponent<ECS::AnimationTreeComponent>(hero_sm)->tree.active);
        ED_CHECK(w.getComponent<ECS::AnimationTreeComponent>(hero_sm)->tree.initial_state == "Locomotion");

        // Save & reload .animgraph.json
        const fs::path tmp_ag = fs::temp_directory_path() / "genesis_editor_p42_test.animgraph.json";
        std::string ag_err;
        ED_CHECK(Animation::saveTree(tmp_ag.string(), w.getComponent<ECS::AnimationTreeComponent>(hero_sm)->tree, &ag_err));
        Animation::AnimationTree reloaded;
        ED_CHECK(Animation::loadTreeFromResource(tmp_ag.string(), asset_root, reloaded, &ag_err));
        ED_CHECK(Animation::findStateMachine(reloaded.root) != nullptr);
        std::error_code ec;
        fs::remove(tmp_ag, ec);

        // Load assets/scenes/animation_studio.scene.json, export to .gpkg, verify .animgraph.json closure & re-load!
        const std::string anim_scene = ResourceIO::joinPath(asset_root, "scenes/animation_studio.scene.json");
        std::string lname, lerr;
        ED_CHECK(SceneIoBridge::loadSceneFromFile(engine, anim_scene, asset_root, uids, &lname, nullptr, &lerr));
        const fs::path anim_gpkg = fs::temp_directory_path() / "genesis_editor_p42_anim_studio.gpkg";
        PackageExportOptions aopts;
        aopts.package_name = "AnimStudioP42";
        aopts.package_path = anim_gpkg.string();
        aopts.asset_root = asset_root;
        aopts.source_scene = anim_scene;
        const auto aexp = PackageExporter::exportSceneToGpkg(engine, aopts);
        ED_CHECK(aexp.ok);
        if (aexp.ok)
        {
            AssetPackage pkg;
            ED_CHECK(pkg.loadFromFile(anim_gpkg.string()));
            ED_CHECK(pkg.exists("animations/humanoid_locomotion.animgraph.json"));
            ED_CHECK(pkg.exists("animations/humanoid_directional_2d.animgraph.json"));
            ED_CHECK(pkg.exists("models/genesis_humanoid.glb"));
            ED_CHECK(pkg.exists("scripts/animation_studio.lua"));
            SceneTemplates::resetSceneClean(engine, uids);
            const fs::path extract_dir = fs::temp_directory_path() / "genesis_editor_p42_anim_extract";
            fs::remove_all(extract_dir, ec);
            ED_CHECK(pkg.extractAll(extract_dir.string()));
            const auto rl = Scene::loadFromFile(engine, (extract_dir / "scenes/AnimStudioP42.scene.json").string(),
                                                extract_dir.string());
            ED_CHECK(rl.ok && engine.world().findEntity("Hero_StateMachine").valid());
            ED_CHECK(engine.world().hasComponent<ECS::AnimationTreeComponent>(
                engine.world().findEntity("Hero_StateMachine")));
            fs::remove_all(extract_dir, ec);
        }
        fs::remove(anim_gpkg, ec);
    }

    // 16. P4-3: Navigation & Behavior Tree components, MCP edits, Showcase, .bt.json & .gpkg closure
    {
        const auto nst = SceneTemplates::buildNavBtShowcase(engine, uids, asset_root);
        ED_CHECK(nst.orbit_distance > 5.0f);
        ECS::World &w = engine.world();
        ECS::Entity g1 = w.findEntity("Guard_Alpha");
        ECS::Entity gate = w.findEntity("DynamicGate");
        ECS::Entity vol = w.findEntity("NavMeshVolume");
        ED_CHECK(g1.valid() && gate.valid() && vol.valid());
        ED_CHECK(w.hasComponent<ECS::NavAgentComponent>(g1));
        ED_CHECK(w.hasComponent<ECS::BehaviorTreeComponent>(g1));
        ED_CHECK(w.hasComponent<ECS::NavObstacleComponent>(gate));
        ED_CHECK(w.hasComponent<ECS::NavMeshVolumeComponent>(vol));

        const auto *btdesc = findComponentDescriptor("behavior_tree");
        ED_CHECK(btdesc != nullptr && btdesc->has(engine, g1));
        const auto btsnap = btdesc->capture_json(engine, g1);
        ED_CHECK(btsnap.is_object() && btsnap.value("kind", "") == "Genesis.BehaviorTree");
        btdesc->remove(engine, g1);
        ED_CHECK(!btdesc->has(engine, g1));
        btdesc->restore_json(engine, g1, btsnap);
        ED_CHECK(btdesc->has(engine, g1));

        // MCP edits + Undo/Redo on nav_agent.max_speed, nav_obstacle.carve, behavior_tree.active
        UndoRedoManager nav_undo;
        SelectionManager nav_sel;
        EditorCommands ncmds(engine, nav_sel, nav_undo);
        const std::string g1_uid = std::to_string(uidOf(w, g1));
        const std::string gate_uid = std::to_string(uidOf(w, gate));
        const auto ninsp = ncmds.execute({{"op", "inspect"}, {"uids", {g1_uid, gate_uid}}}, "", false, {});
        ED_CHECK(ninsp.value("ok", false));
        const std::string nver = ninsp.at("version").get<std::string>();
        const auto napplied = ncmds.execute({
            {"op", "apply"},
            {"version", nver},
            {"edits", {
                {{"uid", g1_uid}, {"path", "nav_agent.max_speed"}, {"value", 5.5}},
                {{"uid", g1_uid}, {"path", "behavior_tree.active"}, {"value", false}},
                {{"uid", gate_uid}, {"path", "nav_obstacle.carve"}, {"value", false}}
            }}
        }, "", false, {});
        ED_CHECK(napplied.value("ok", false));
        ED_CHECK(std::fabs(w.getComponent<ECS::NavAgentComponent>(g1)->max_speed - 5.5f) < 1e-4f);
        ED_CHECK(!w.getComponent<ECS::BehaviorTreeComponent>(g1)->active);
        ED_CHECK(!w.getComponent<ECS::NavObstacleComponent>(gate)->carve);
        ED_CHECK(nav_undo.undo());
        ED_CHECK(w.getComponent<ECS::BehaviorTreeComponent>(g1)->active);
        ED_CHECK(w.getComponent<ECS::NavObstacleComponent>(gate)->carve);

        // Save & reload .bt.json
        const fs::path tmp_bt = fs::temp_directory_path() / "genesis_editor_p43_test.bt.json";
        std::string bterr;
        ED_CHECK(Navigation::saveBehaviorTree(tmp_bt.string(), w.getComponent<ECS::BehaviorTreeComponent>(g1)->tree, &bterr));
        Navigation::BehaviorTree reloaded_bt;
        ED_CHECK(Navigation::loadBehaviorTreeFromResource(tmp_bt.string(), asset_root, reloaded_bt, &bterr));
        ED_CHECK(reloaded_bt.root != nullptr);
        std::error_code ec;
        fs::remove(tmp_bt, ec);

        // Load assets/scenes/navigation_bt_studio.scene.json -> export .gpkg -> verify .bt.json closure & reload!
        const std::string nav_scene = ResourceIO::joinPath(asset_root, "scenes/navigation_bt_studio.scene.json");
        std::string lname, lerr;
        ED_CHECK(SceneIoBridge::loadSceneFromFile(engine, nav_scene, asset_root, uids, &lname, nullptr, &lerr));
        const fs::path nav_gpkg = fs::temp_directory_path() / "genesis_editor_p43_nav_studio.gpkg";
        PackageExportOptions nopts;
        nopts.package_name = "NavBtStudioP43";
        nopts.package_path = nav_gpkg.string();
        nopts.asset_root = asset_root;
        nopts.source_scene = nav_scene;
        const auto nexp = PackageExporter::exportSceneToGpkg(engine, nopts);
        ED_CHECK(nexp.ok);
        if (nexp.ok)
        {
            AssetPackage pkg;
            ED_CHECK(pkg.loadFromFile(nav_gpkg.string()));
            ED_CHECK(pkg.exists("ai/patrol_guard.bt.json"));
            ED_CHECK(pkg.exists("ai/target_chaser.bt.json"));
            ED_CHECK(pkg.exists("animations/humanoid_locomotion.animgraph.json"));
            ED_CHECK(pkg.exists("models/genesis_humanoid.glb"));
            ED_CHECK(pkg.exists("scripts/navigation_bt_studio.lua"));
            SceneTemplates::resetSceneClean(engine, uids);
            const fs::path extract_dir = fs::temp_directory_path() / "genesis_editor_p43_nav_extract";
            fs::remove_all(extract_dir, ec);
            ED_CHECK(pkg.extractAll(extract_dir.string()));
            const auto rl = Scene::loadFromFile(engine, (extract_dir / "scenes/NavBtStudioP43.scene.json").string(),
                                                extract_dir.string());
            ED_CHECK(rl.ok && engine.world().findEntity("Chaser_Gamma").valid());
            ED_CHECK(engine.world().hasComponent<ECS::BehaviorTreeComponent>(
                engine.world().findEntity("Chaser_Gamma")));
            ED_CHECK(engine.world().hasComponent<ECS::NavAgentComponent>(
                engine.world().findEntity("Chaser_Gamma")));
            fs::remove_all(extract_dir, ec);
        }
        fs::remove(nav_gpkg, ec);
    }

    // 17. P4-4: Spatial Audio & Mixer Showcase, audio_reverb_zone/audio_player_3d MCP, .bus.json & .gpkg closure
    {
        const auto ast = SceneTemplates::buildAudioShowcase(engine, uids, asset_root);
        ED_CHECK(ast.orbit_distance > 5.0f);
        ECS::World &w = engine.world();
        ECS::Entity beacon = w.findEntity("OrbitingBeacon");
        ECS::Entity zone = w.findEntity("HallReverbZone");
        ECS::Entity wall = w.findEntity("AcousticWall");
        ED_CHECK(beacon.valid() && zone.valid() && wall.valid());
        ED_CHECK(w.hasComponent<ECS::AudioStreamPlayer3DComponent>(beacon));
        ED_CHECK(w.hasComponent<ECS::AudioReverbZoneComponent>(zone));
        ED_CHECK(engine.hasAudio() && engine.audio().busCount() == 6);
        ED_CHECK(engine.audio().hasSnapshot("ConcertHall"));
        ED_CHECK(engine.audio().getBusDucking(engine.audio().getBusIndex("Music")).source_bus == "SFX");

        const auto *rzdesc = findComponentDescriptor("audio_reverb_zone");
        ED_CHECK(rzdesc != nullptr && rzdesc->has(engine, zone));
        const auto rzsnap = rzdesc->capture_json(engine, zone);
        ED_CHECK(rzsnap.is_object() && rzsnap.value("reverb_bus", "") == "Reverb");
        rzdesc->remove(engine, zone);
        ED_CHECK(!rzdesc->has(engine, zone));
        rzdesc->restore_json(engine, zone, rzsnap);
        ED_CHECK(rzdesc->has(engine, zone));

        // MCP edits + Undo/Redo on audio_player_3d & audio_reverb_zone
        UndoRedoManager aud_undo;
        SelectionManager aud_sel;
        AudioMixerPanel mixer;
        mixer.initialize(&engine, &aud_sel, &aud_undo);
        aud_sel.selectEntity(w, beacon);
        auto *player = w.getComponent<ECS::AudioStreamPlayer3DComponent>(beacon);
        auto *reactive = w.getComponent<ECS::AudioReactiveComponent>(w.findEntity("SpectrumPillar_HighMid"));
        auto *master_link = w.getComponent<ECS::AudioReactiveComponent>(w.findEntity("SpectrumPillar_Bass"));
        mixer.inspectBus(player->bus);
        ED_CHECK(aud_sel.empty() && aud_sel.inspectedAudioBus() == "SFX");
        ED_CHECK(mixer.renameInspectedBus("Impacts"));
        ED_CHECK(player->bus == "Impacts" && reactive && reactive->bus == "Impacts");
        ED_CHECK(aud_undo.undo() && player->bus == "SFX" && aud_sel.inspectedAudioBus() == "SFX");
        ED_CHECK(aud_undo.redo() && player->bus == "Impacts" && aud_sel.inspectedAudioBus() == "Impacts");
        ED_CHECK(aud_undo.undo());
        ED_CHECK(mixer.removeInspectedBus());
        ED_CHECK(player->bus == "Master" && reactive && reactive->bus == "Master");
        ED_CHECK(aud_sel.inspectedAudioBus() == "Master" && !mixer.removeInspectedBus());
        ED_CHECK(aud_undo.undo() && player->bus == "SFX" && reactive && reactive->bus == "SFX");
        ED_CHECK(master_link && master_link->bus == "Master");
        ED_CHECK(aud_undo.redo() && player->bus == "Master");
        ED_CHECK(aud_undo.undo() && player->bus == "SFX");
        ED_CHECK(engine.audio().getBusDucking(engine.audio().getBusIndex("Music")).source_bus == "SFX");
        aud_sel.selectEntity(w, beacon);
        ED_CHECK(aud_sel.primaryEntity(w) == beacon && aud_sel.inspectedAudioBus().empty());
        mixer.inspectBus("Reverb");
        aud_sel.setUids({uidOf(w, zone)});
        ED_CHECK(aud_sel.inspectedAudioBus().empty() && aud_sel.primaryEntity(w) == zone);
        mixer.inspectBus("Missing");
        ED_CHECK(!mixer.removeInspectedBus() && !mixer.renameInspectedBus("Another"));
        aud_sel.clear();
        aud_undo.clear();
        EditorCommands acmds(engine, aud_sel, aud_undo);
        const std::string beacon_uid = std::to_string(uidOf(w, beacon));
        const std::string zone_uid = std::to_string(uidOf(w, zone));
        const auto ainsp = acmds.execute({{"op", "inspect"}, {"uids", {beacon_uid, zone_uid}}}, "", false, {});
        ED_CHECK(ainsp.value("ok", false));
        const std::string aver = ainsp.at("version").get<std::string>();
        const auto aapplied = acmds.execute({
            {"op", "apply"},
            {"version", aver},
            {"edits", {
                {{"uid", beacon_uid}, {"path", "audio_player_3d.occlusion_damp_db"}, {"value", -20.0}},
                {{"uid", beacon_uid}, {"path", "audio_player_3d.occlusion_enabled"}, {"value", false}},
                {{"uid", zone_uid}, {"path", "audio_reverb_zone.wet"}, {"value", 0.92}}
            }}
        }, "", false, {});
        ED_CHECK(aapplied.value("ok", false));
        ED_CHECK(std::fabs(w.getComponent<ECS::AudioStreamPlayer3DComponent>(beacon)->occlusion_damp_db + 20.0f) < 1e-4f);
        ED_CHECK(!w.getComponent<ECS::AudioStreamPlayer3DComponent>(beacon)->occlusion_enabled);
        ED_CHECK(std::fabs(w.getComponent<ECS::AudioReverbZoneComponent>(zone)->wet - 0.92f) < 1e-4f);
        ED_CHECK(aud_undo.undo());
        ED_CHECK(w.getComponent<ECS::AudioStreamPlayer3DComponent>(beacon)->occlusion_enabled);

        // Export audio_spatial_studio.scene.json -> .gpkg -> verify .bus.json & streams closure & reload!
        const std::string aud_scene = ResourceIO::joinPath(asset_root, "scenes/audio_spatial_studio.scene.json");
        std::string lname, lerr;
        ED_CHECK(SceneIoBridge::loadSceneFromFile(engine, aud_scene, asset_root, uids, &lname, nullptr, &lerr));
        const fs::path aud_gpkg = fs::temp_directory_path() / "genesis_editor_p44_audio_studio.gpkg";
        PackageExportOptions aopts;
        aopts.package_name = "AudioStudioP44";
        aopts.package_path = aud_gpkg.string();
        aopts.asset_root = asset_root;
        aopts.source_scene = aud_scene;
        const auto aexp = PackageExporter::exportSceneToGpkg(engine, aopts);
        ED_CHECK(aexp.ok);
        std::error_code ec;
        if (aexp.ok)
        {
            AssetPackage pkg;
            ED_CHECK(pkg.loadFromFile(aud_gpkg.string()));
            ED_CHECK(pkg.exists("audio/spatial_studio.bus.json"));
            ED_CHECK(pkg.exists("audio/spatial_chime.mp3"));
            ED_CHECK(pkg.exists("audio/neon_pulse.mp3"));
            ED_CHECK(pkg.exists("scripts/audio_spatial_studio.lua"));
            SceneTemplates::resetSceneClean(engine, uids);
            engine.audio().resetDefaultBusLayout();
            const fs::path extract_dir = fs::temp_directory_path() / "genesis_editor_p44_audio_extract";
            fs::remove_all(extract_dir, ec);
            ED_CHECK(pkg.extractAll(extract_dir.string()));
            const auto rl = Scene::loadFromFile(engine, (extract_dir / "scenes/AudioStudioP44.scene.json").string(),
                                                extract_dir.string());
            ED_CHECK(rl.ok && engine.world().findEntity("HallReverbZone").valid());
            ED_CHECK(engine.world().hasComponent<ECS::AudioReverbZoneComponent>(
                engine.world().findEntity("HallReverbZone")));
            ED_CHECK(engine.audio().busCount() == 6);
            ED_CHECK(engine.audio().hasSnapshot("DialogueFocus"));
            fs::remove_all(extract_dir, ec);
        }
        fs::remove(aud_gpkg, ec);
    }

    // P4-5: runtime state and connection details must never leak into a saved asset.
    {
        using Sync = ECS::MultiplayerSyncComponent;
        const std::string scene = ResourceIO::joinPath(asset_root, "scenes/relay_arena.scene.json");
        std::string name, error;
        ED_CHECK(SceneIoBridge::loadSceneFromFile(engine, scene, asset_root, uids, &name, nullptr, &error));
        auto &w = engine.world();
        auto cyan = w.findEntity("Cyan");
        auto cam = w.findEntity("MainCamera");
        const auto *desc = findComponentDescriptor("multiplayer_sync");
        ED_CHECK(desc && desc->has(engine, cyan) && cam.valid());
        if (desc && desc->has(engine, cyan) && cam.valid())
        {
            ED_CHECK(!engine.multiplayer().active());
            desc->add_default(engine, cam);
            ED_CHECK(desc->capture_json(engine, cam).value("network_id", 0) == 4);
            desc->remove(engine, cam);
            ED_CHECK(!desc->has(engine, cam));
            const auto saved = desc->capture_json(engine, cyan);
            desc->remove(engine, cyan);
            desc->restore_json(engine, cyan, saved);
            ED_CHECK(findEditorProperty(engine, cyan, "multiplayer_sync.smooth_ms"));
            ED_CHECK(findEditorProperty(engine, cyan, "multiplayer_sync.network_id"));
            ED_CHECK(!findEditorProperty(engine, cyan, "multiplayer_sync.state"));
            w.getComponent<Sync>(cyan)->state = 77;
            ED_CHECK(desc->capture_json(engine, cyan) == saved && saved.size() == 2);
            PackageExportOptions opts;
            const auto path = fs::temp_directory_path() / "genesis_editor_p45_relay.gpkg";
            opts.package_name = "RelayArena";
            opts.package_path = path.string();
            opts.asset_root = asset_root;
            opts.source_scene = scene;
            const auto result = PackageExporter::exportSceneToGpkg(engine, opts);
            ED_CHECK(result.ok);
            if (result.ok)
            {
                AssetPackage pkg;
                ED_CHECK(pkg.loadFromFile(path.string()));
                ED_CHECK(pkg.exists("scripts/relay_arena.lua"));
                const auto dir = fs::temp_directory_path() / "genesis_editor_p45_extract";
                ED_CHECK(pkg.extractAll(dir.string()));
                SceneTemplates::resetSceneClean(engine, uids);
                ED_CHECK(Scene::loadFromFile(engine, (dir / "scenes/RelayArena.scene.json").string(), dir.string()).ok);
                cyan = w.findEntity("Cyan");
                ED_CHECK(desc->capture_json(engine, cyan) == saved);
                ED_CHECK(w.getComponent<Sync>(cyan) && w.getComponent<Sync>(cyan)->state == 0);
                ED_CHECK(!engine.multiplayer().active());
                std::error_code ec;
                fs::remove_all(dir, ec);
                fs::remove(path, ec);
            }
        }
    }

    // M1-4: a live edit must survive component restore, scene save and the
    // exporter's separate materials file. A failed open must keep the world.
    {
        const std::string scene = ResourceIO::joinPath(asset_root, "scenes/material_graph_lab.scene.json");
        ED_CHECK(SceneIoBridge::loadSceneFromFile(engine, scene, asset_root, uids));
        auto entity = [&] { return engine.world().findEntity("01 / Polar rim"); };
        auto material = [&] { return activeEntityMaterial(engine, entity()); };
        auto mat = material();
        const auto *desc = findComponentDescriptor("mesh");
        ED_CHECK(desc && mat && mat->usesGraph());
        if (desc && mat && mat->usesGraph())
        {
            auto graph = mat->graph()->graph;
            graph.nodes.at(1).expression = "a * 0.35";
            std::string error;
            mat->setGraph(Render::compileMaterialGraph(graph, error));
            const auto expected = graph.serialize();
            const auto snap = desc->capture_json(engine, entity());
            ED_CHECK(snap.at("material").at("graph") == expected);
            mat->setGraph(nullptr);
            desc->restore_json(engine, entity(), snap);
            auto restored = [&] {
                auto current = material();
                ED_CHECK(current && current->usesGraph() && current->graph()->graph.serialize() == expected);
            };
            restored();
            // A scene-level warmup survives both Editor serialization and
            // the exporter's material split. It must not run on a failed open.
            ED_CHECK(!engine.render().settings().prewarm_pipelines);
            engine.render().settings().prewarm_pipelines = true;
            engine.render().settings().effect_tier = Render::EffectTier::Auto;
            const auto text = SceneIoBridge::serializeSceneToText(engine, "Graph", asset_root);
            ED_CHECK(SceneIoBridge::loadSceneFromText(engine, text, asset_root, uids));
            ED_CHECK(engine.render().settings().prewarm_pipelines);
            ED_CHECK(engine.render().settings().effect_tier == Render::EffectTier::Auto);
            const auto &warm = engine.render().pipelineWarmup();
            ED_CHECK(warm.requested && warm.warm.created + warm.warm.hits > 0 && !warm.warm.failed);
            const auto prepared = engine.render().pipelines().counts();
            restored();
            mat = material();
            bool replaced = false;
            ED_CHECK(!SceneIoBridge::loadSceneFromText(engine,
                R"({"materials":[{"name":"Bad","graph":{"version":1,"nodes":[],"outputs":{"metallic":42}}}],"entities":[]})",
                asset_root, uids, nullptr, nullptr, &error, [&] { replaced = true; }));
            ED_CHECK(!replaced && error.find("Bad") != std::string::npos && material() == mat);
            ED_CHECK(engine.render().pipelines().counts().hits == prepared.hits);
            ED_CHECK(engine.render().pipelines().counts().created == prepared.created);

            PackageExportOptions opts;
            const auto dir = fs::temp_directory_path() /
                ("genesis_graph_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            fs::create_directories(dir);
            opts.package_name = "GraphLab";
            opts.package_path = (dir / "GraphLab.gpkg").string();
            opts.asset_root = asset_root;
            opts.source_scene = scene;
            const auto result = PackageExporter::exportSceneToGpkg(engine, opts);
            ED_CHECK(result.ok);
            if (result.ok)
            {
                AssetPackage pkg;
                ED_CHECK(pkg.loadFromFile(opts.package_path));
                ED_CHECK(pkg.exists("materials/GraphLab.materials.json") && pkg.exists("textures/small_equirect.hdr"));
                ED_CHECK(pkg.extractAll(dir.string()));
                SceneTemplates::resetSceneClean(engine, uids);
                ED_CHECK(engine.render().settings().effect_tier == Render::EffectTier::Inherit);
                ED_CHECK(Scene::loadFromFile(engine, (dir / "scenes/GraphLab.scene.json").string(), dir.string()).ok);
                ED_CHECK(engine.render().settings().prewarm_pipelines);
                ED_CHECK(engine.render().settings().effect_tier == Render::EffectTier::Auto);
                ED_CHECK(engine.render().pipelineWarmup().requested && !engine.render().pipelineWarmup().warm.failed);
                restored();
            }
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    }

    vfs.unbind();
    engine.shutdown();

    std::printf("[GenesisEditorTests] Completed %d checks with %d failure(s).\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
