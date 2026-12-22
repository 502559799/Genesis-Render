/*
 * Genesis Render Editor - Visual Behavior Tree & Navigation (NavMesh) Editor (P4-3)
 */
#ifndef __GENESIS_EDITOR_UI_NAV_BT_EDITOR_HPP__
#define __GENESIS_EDITOR_UI_NAV_BT_EDITOR_HPP__

#include "editor/core/selection_manager.hpp"
#include "editor/core/undo_redo_manager.hpp"
#include "engine/engine.hpp"
#include "navigation/bt_components.hpp"
#include "navigation/nav_components.hpp"

#include <functional>
#include <string>

namespace Genesis
{
    namespace Editor
    {
        class NavBtEditor
        {
        public:
            void initialize(Engine *engine, SelectionManager *selection, UndoRedoManager *undo_redo);
            void setAssetRoot(const std::string &root) { asset_root_ = root; }

            void draw(bool &io_simulation_playing, std::function<void()> on_restart_sim);

            std::function<void(ECS::Entity entity)> onSaveBehaviorTree;
            std::function<void(const std::string &msg, int severity)> onLog;

            // Public preset builders (reused by SceneTemplates & tests)
            static void applyPatrolGuardPreset(Engine &engine, ECS::Entity entity,
                                               const std::vector<Math::Vec3> &waypoints,
                                               const std::string &chase_target = "TargetBeacon");
            static void applyChaserPreset(Engine &engine, ECS::Entity entity,
                                          const std::string &chase_target = "TargetBeacon");

        private:
            ECS::Entity resolveTargetEntity();
            std::string captureBtJson(ECS::Entity entity) const;
            void pushBtUndo(ECS::Entity entity, const std::string &label, const std::string &before_json);

            void drawBehaviorTreeTab(ECS::Entity entity, ECS::BehaviorTreeComponent &bt);
            void drawNavigationTab(ECS::Entity entity);

            Engine *engine_ = nullptr;
            SelectionManager *selection_ = nullptr;
            UndoRedoManager *undo_redo_ = nullptr;
            std::string asset_root_ = "assets";

            uint64_t pinned_uid_ = 0;
            float pan_x_ = 16.0f;
            float pan_y_ = 10.0f;
            float zoom_ = 1.0f;
            bool fit_requested_ = true;
            uint32_t selected_node_id_ = 0;
            uint32_t dragging_node_id_ = 0;
            std::string drag_before_json_;
            char new_bb_key_[64] = "alert";
            Math::Vec3 test_goal_ = Math::Vec3(0.0f, 0.0f, 0.0f);
        };
    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_UI_NAV_BT_EDITOR_HPP__ */
