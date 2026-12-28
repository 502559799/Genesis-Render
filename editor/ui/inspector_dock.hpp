/*
 * Genesis Render Editor - Godot 4 Style Full-Featured Inspector Dock
 */
#ifndef __GENESIS_EDITOR_UI_INSPECTOR_DOCK_HPP__
#define __GENESIS_EDITOR_UI_INSPECTOR_DOCK_HPP__

#include "editor/bridge/asset_pipeline_bridge.hpp"
#include "editor/core/component_registry.hpp"
#include "editor/core/selection_manager.hpp"
#include "editor/core/undo_redo_manager.hpp"
#include "engine/engine.hpp"
#include "navigation/bt_components.hpp"
#include "navigation/nav_components.hpp"

#include "editor/ui/vfx_editor_widgets.hpp"

#include <functional>
#include <string>

namespace Genesis
{
    namespace Editor
    {
        class AudioMixerPanel;
        class InspectorDock
        {
        public:
            void initialize(Engine *engine,
                            AssetPipelineBridge *asset_bridge,
                            SelectionManager *selection,
                            UndoRedoManager *undo_redo);

            void draw(AudioMixerPanel &mixer);

            std::function<void(const std::string &msg)> onLog;
            std::function<void(ECS::Entity root)> onApplyPrefab;
            std::function<void(ECS::Entity root)> onRevertPrefab;
            std::function<void(ECS::Entity root)> onUnpackPrefab;
            std::function<void(ECS::Entity root)> onSaveAsVfx;
            std::function<void(ECS::Entity entity)> onSaveAnimGraph;
            std::function<void()> onFocusAnimationEditor;
            std::function<void()> onFocusMaterialGraph;
            std::function<void(ECS::Entity entity)> onSaveBehaviorTree;
            std::function<void()> onFocusNavBtEditor;
            std::function<void(const std::string &)> onFocusAudioMixer;
            void drawMixerLink(const std::string &bus);
            void setAssetRoot(const std::string &root) { asset_root_ = root; }

        private:
            void drawNodeHeader(ECS::Entity entity, EditorMetaComponent &meta);
            void drawTransform3DSection(ECS::Entity entity);
            void drawCanvasItem2DSection(ECS::Entity entity, EditorMetaComponent &meta);
            void drawParametricMotionSection(ECS::Entity entity, EditorMetaComponent &meta);

            bool drawComponentHeader(const ComponentDescriptor &desc, ECS::Entity entity, bool &out_removed);
            void drawComponentBody(const ComponentDescriptor &desc, ECS::Entity entity);
            void drawMeshAndMaterialEditor(ECS::Entity entity);
            void drawMaterialTextureSlot(const char *label,
                                         ECS::Entity entity,
                                         Render::TextureSlot slot_kind);
            void drawParticleEmitterEditor(ECS::Entity entity, ECS::ParticleEmitterComponent &pe);
            void drawTrailRendererEditor(ECS::Entity entity, ECS::TrailRendererComponent &tr);
            void drawAnimationPlayerEditor(ECS::Entity entity, ECS::AnimationPlayerComponent &ap);
            void drawAnimationTreeEditor(ECS::Entity entity, ECS::AnimationTreeComponent &at);
            void drawNavMeshEditor(ECS::Entity entity, ECS::NavMeshVolumeComponent &nm);
            void drawNavObstacleEditor(ECS::Entity entity, ECS::NavObstacleComponent &no);
            void drawNavAgentEditor(ECS::Entity entity, ECS::NavAgentComponent &na);
            void drawBehaviorTreeEditor(ECS::Entity entity, ECS::BehaviorTreeComponent &bt);
            void drawAddComponentPopup(ECS::Entity entity);

            void beginCompEditIfActivated(const ComponentDescriptor &desc, ECS::Entity entity);
            void commitCompEditIfDeactivated(const ComponentDescriptor &desc, ECS::Entity entity, const char *action_label);

            Engine *engine_ = nullptr;
            AssetPipelineBridge *bridge_ = nullptr;
            SelectionManager *selection_ = nullptr;
            UndoRedoManager *undo_redo_ = nullptr;
            std::string asset_root_ = "assets";

            uint64_t active_edit_uid_ = 0;
            std::string active_comp_id_;
            std::string active_before_json_;
            void edit(ECS::Entity entity, const char *path, const nlohmann::json &value);

            std::string add_comp_search_;
            std::string tex_picker_search_;
            SurfaceFxEditor surface_fx_editor_;
            int vfx_grad_sel_ = 0;
            int vfx_size_sel_ = 0;
            int vfx_vel_sel_ = 0;
            int trail_grad_sel_ = 0;
            int trail_width_sel_ = 0;
        };

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_UI_INSPECTOR_DOCK_HPP__ */
