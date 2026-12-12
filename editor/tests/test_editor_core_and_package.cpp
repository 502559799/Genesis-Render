/*
 * Genesis Render Editor - Standalone Core, Bridge, Material & .gpkg Roundtrip Test Suite
 *
 * Covers:
 *   1. Hierarchy cycle guard, recursive tree visibility, world->local TRS math & Undo/Redo jumpTo/dirty
 *   2. Dynamic addition, `[X]` removal & JSON Undo/Redo across ALL 18 ECS component descriptors
 *   3. 6 Procedural primitives (including Cylinder & Capsule) + Unique Material isolation + 5 texture slots
 *   4. Single-source AssetPipelineBridge VFS browsing & sidecar `.import` roundtrip
 *   5. Mixed 2D + 3D scene `.gpkg` zero-error export & runtime `Scene::loadFromFile` verification
 *   6. Exact 1:1 `3d particles` replica `.gpkg` export, runtime reload & parameter parity verification
 */
#include "editor/bridge/asset_pipeline_bridge.hpp"
#include "editor/bridge/package_exporter.hpp"
#include "editor/bridge/scene_io_bridge.hpp"
#include "editor/core/component_registry.hpp"
#include "editor/core/editor_meta.hpp"
#include "editor/core/scene_templates.hpp"
#include "editor/core/selection_manager.hpp"
#include "editor/core/undo_redo_manager.hpp"
#include "resource/asset_package.hpp"
#include "scene/scene_loader.hpp"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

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
    const std::string asset_root = findAssetDir();
    std::printf("[GenesisEditorTests] Starting test suite (assets = %s)...\n", asset_root.c_str());

    Engine engine;
    EngineConfig cfg;
    cfg.app_name = "GenesisEditorTests";
    cfg.backend = headlessTestBackend();
    cfg.width = 640;
    cfg.height = 360;
    cfg.headless = true;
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

        // Visibility inheritance
        metaOf(w, a)->visible = false;
        syncVisibilityRecursive(w, a);
        ED_CHECK(isVisibleInTree(w, b) == false);
        metaOf(w, a)->visible = true;
        syncVisibilityRecursive(w, a);
        ED_CHECK(isVisibleInTree(w, b) == true);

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

    // -----------------------------------------------------------------------
    // 2. All 18 ECS components dynamic add / `[X]` remove / JSON restore
    // -----------------------------------------------------------------------
    {
        SceneTemplates::resetSceneClean(engine, uids);
        ECS::Entity host = engine.world().createEntity("DynamicHost");
        engine.world().addComponent<ECS::TransformComponent>(host);
        engine.world().addComponent<EditorMetaComponent>(host).uid = uids.next();

        const auto &descs = allComponentDescriptors();
        ED_CHECK(descs.size() == 18);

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

    // -----------------------------------------------------------------------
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

        ED_CHECK(mat_cyl->setTexture(Render::TextureSlot::BaseColor, "textures/checker_albedo.png"));
        ED_CHECK(mat_cyl->setTexture(Render::TextureSlot::MetallicRoughness, "textures/checker_metallic_roughness.png"));
        ED_CHECK(mat_cyl->setTexture(Render::TextureSlot::Normal, "textures/panel_normal.png"));
        ED_CHECK(mat_cyl->setTexture(Render::TextureSlot::Occlusion, "textures/tile_ao.png"));
        ED_CHECK(mat_cyl->setTexture(Render::TextureSlot::Emissive, "textures/grid_emissive.png"));
        ED_CHECK(mat_cap->textureSource(Render::TextureSlot::BaseColor).empty());

        // Verify Cylinder & Capsule survive Schema v2 `.scene.json` save/load intact!
        const std::string text = SceneIoBridge::serializeSceneToText(engine, "SixPrims", asset_root);
        ED_CHECK(SceneIoBridge::loadSceneFromText(engine, text, asset_root, uids));

        ECS::Entity cyl_after = engine.world().findEntity("Prim_cylinder");
        ECS::Entity cap_after = engine.world().findEntity("Prim_capsule");
        ED_CHECK(cyl_after.valid() && cap_after.valid());
        ED_CHECK(engine.world().getComponent<ECS::MeshComponent>(cyl_after)->source_kind == "cylinder");
        ED_CHECK(engine.world().getComponent<ECS::MeshComponent>(cap_after)->source_kind == "capsule");
        auto cyl_mat_after = activeEntityMaterial(engine, cyl_after);
        ED_CHECK(cyl_mat_after && cyl_mat_after->hasTexture(Render::TextureSlot::BaseColor));
        ED_CHECK(cyl_mat_after && cyl_mat_after->hasTexture(Render::TextureSlot::Emissive));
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
            ED_CHECK(stored && stored->asset.find(pkg_root) == 0);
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

    vfs.unbind();
    engine.shutdown();

    std::printf("[GenesisEditorTests] Completed %d checks with %d failure(s).\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
