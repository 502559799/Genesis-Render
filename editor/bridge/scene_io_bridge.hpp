/*
 * Genesis Render Editor - Unified Schema v2 Scene IO Bridge
 *
 * Uses `Genesis::Scene::saveToText` / `Genesis::Scene::loadFromText` as the
 * SINGLE canonical scene format (`.scene.json` Schema v2) — zero private
 * `.vfxscene.json` or `.geffect` dialects.  Editor-specific viewport state,
 * node visibility/locks, 2D CanvasItem geometry and parametric motion tracks
 * are stored in a top-level `"editor"` extension object that the runtime
 * `SceneLoader` safely ignores when loading directly.
 */
#ifndef __GENESIS_EDITOR_BRIDGE_SCENE_IO_HPP__
#define __GENESIS_EDITOR_BRIDGE_SCENE_IO_HPP__

#include "editor/core/editor_meta.hpp"
#include "engine/engine.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Editor
    {
        struct EditorCameraPersistState
        {
            Math::Vec3 orbit_target = Math::Vec3(0.0f, 1.2f, 0.0f);
            float orbit_distance = 9.0f;
            float orbit_yaw_deg = 26.0f;
            float orbit_pitch_deg = 20.0f;
            float fov_deg = 55.0f;
            bool orthographic = false;
            float ortho_size = 6.0f;

            Math::Vec2 canvas2d_pan = Math::Vec2(40.0f, 40.0f);
            float canvas2d_zoom = 1.0f;
            int active_workspace = 0; // 0: 3D, 1: 2D, 2: Pipeline, 3: Game
        };

        class SceneIoBridge
        {
        public:
            // Serializes the live `Engine` world into a portable Schema v2 `.scene.json`
            // string, optionally baking 2D CanvasItems & parametric motion into runtime
            // ECS components when `bake_runtime_fallbacks == true` (for `.gpkg` export).
            static std::string serializeSceneToText(Engine &engine,
                                                    const std::string &scene_name,
                                                    const std::string &asset_root,
                                                    const EditorCameraPersistState *view_state = nullptr,
                                                    bool bake_runtime_fallbacks = false,
                                                    const std::string &generated_motion_script_rel = "");

            static bool saveSceneToFile(Engine &engine,
                                        const std::string &file_path,
                                        const std::string &scene_name,
                                        const std::string &asset_root,
                                        const EditorCameraPersistState *view_state = nullptr,
                                        std::string *error = nullptr);

            // Clears `engine.world()` + `engine.render().scene()` (after GPU waitIdle),
            // loads ANY Schema v2 `.scene.json` via `Scene::loadFromText`, and restores
            // or infers `EditorMetaComponent` + `EditorCameraPersistState`.
            static bool loadSceneFromText(Engine &engine,
                                          const std::string &json_text,
                                          const std::string &asset_root,
                                          UidGenerator &uids,
                                          std::string *out_scene_name = nullptr,
                                          EditorCameraPersistState *out_view_state = nullptr,
                                          std::string *error = nullptr,
                                          const std::function<void()> &before_replace = {});

            static bool loadSceneFromFile(Engine &engine,
                                          const std::string &file_path,
                                          const std::string &asset_root,
                                          UidGenerator &uids,
                                          std::string *out_scene_name = nullptr,
                                          EditorCameraPersistState *out_view_state = nullptr,
                                          std::string *error = nullptr,
                                          const std::function<void()> &before_replace = {});

            // Captures / restores a single entity subtree (for Duplicate & Delete Undo).
            static std::string serializeEntitySubtree(Engine &engine, ECS::Entity root,
                                                      const std::string &asset_root);
            static ECS::Entity instantiateEntitySubtree(Engine &engine,
                                                        const std::string &subtree_json,
                                                        const std::string &asset_root,
                                                        UidGenerator &uids,
                                                        bool preserve_exact_uids);

            // Generates standalone Lua script code for any entities with `motion.enabled`.
            static std::string buildParametricMotionLua(const ECS::World &world);
            static bool hasParametricMotionNodes(const ECS::World &world);
        };

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_BRIDGE_SCENE_IO_HPP__ */
