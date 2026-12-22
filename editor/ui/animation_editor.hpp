/*
 * Genesis Render Editor - Visual Animation State Machine, BlendSpace & Event Timeline Editor (P4-2)
 */
#ifndef __GENESIS_EDITOR_UI_ANIMATION_EDITOR_HPP__
#define __GENESIS_EDITOR_UI_ANIMATION_EDITOR_HPP__

#include "editor/core/selection_manager.hpp"
#include "editor/core/undo_redo_manager.hpp"
#include "engine/engine.hpp"

#include <functional>
#include <string>

namespace Genesis
{
    namespace Editor
    {
        class AnimationEditor
        {
        public:
            void initialize(Engine *engine, SelectionManager *selection, UndoRedoManager *undo_redo);
            void setAssetRoot(const std::string &root) { asset_root_ = root; }

            void draw(bool &io_simulation_playing, std::function<void()> on_restart_sim);

            std::function<void(ECS::Entity entity)> onSaveAnimGraph;
            std::function<void(const std::string &msg, int severity)> onLog;

            // Public preset builders (also reused by SceneTemplates and unit tests).
            static void applyLocomotionPreset(Engine &engine, ECS::Entity entity, bool with_upper_body_layer = true);
            static void applyBlendSpace1DPreset(Engine &engine, ECS::Entity entity);
            static void applyBlendSpace2DPreset(Engine &engine, ECS::Entity entity);

        private:
            ECS::Entity resolveTargetEntity();
            void pushTreeUndo(ECS::Entity entity, const std::string &label, const std::string &before_json);
            std::string captureTreeJson(ECS::Entity entity) const;

            void drawStateMachineTab(ECS::Entity entity,
                                     ECS::AnimationPlayerComponent *ap,
                                     ECS::AnimationTreeComponent &at,
                                     Animation::AnimationStateMachine &sm);
            void drawBlendSpaceAndLayersTab(ECS::Entity entity,
                                            ECS::AnimationPlayerComponent *ap,
                                            ECS::AnimationTreeComponent &at);
            void drawClipsAndEventsTab(ECS::Entity entity,
                                       ECS::AnimationPlayerComponent *ap,
                                       ECS::AnimationTreeComponent *at,
                                       bool &io_simulation_playing);

            Engine *engine_ = nullptr;
            SelectionManager *selection_ = nullptr;
            UndoRedoManager *undo_redo_ = nullptr;
            std::string asset_root_ = "assets";

            uint64_t pinned_entity_uid_ = 0;
            int active_subtab_ = 0; // 0 = State Machine, 1 = BlendSpace & Layers, 2 = Clips & Events

            // State machine canvas state
            float canvas_pan_x_ = 12.0f;
            float canvas_pan_y_ = 6.0f;
            float canvas_zoom_ = 1.0f;
            int selected_state_idx_ = -1;
            int selected_trans_idx_ = -1;
            int dragging_state_idx_ = -1;
            std::string drag_before_json_;

            // BlendSpace / Layer selection
            int selected_blend_node_idx_ = 0;
            int selected_bs_point_idx_ = 0;

            // Clip & event editor state
            std::string selected_clip_name_;
            int selected_event_idx_ = -1;
            char new_param_name_[64] = "speed";
            char new_trigger_name_[64] = "wave";
            char new_event_name_[64] = "footstep";
        };
    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_UI_ANIMATION_EDITOR_HPP__ */
