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

#include <functional>
#include <string>

namespace Genesis
{
    namespace Editor
    {
        class InspectorDock
        {
        public:
            void initialize(Engine *engine,
                            AssetPipelineBridge *asset_bridge,
                            SelectionManager *selection,
                            UndoRedoManager *undo_redo);

            void draw();

            std::function<void(const std::string &msg)> onLog;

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
            void drawAddComponentPopup(ECS::Entity entity);

            void beginCompEditIfActivated(const ComponentDescriptor &desc, ECS::Entity entity);
            void commitCompEditIfDeactivated(const ComponentDescriptor &desc, ECS::Entity entity, const char *action_label);

            Engine *engine_ = nullptr;
            AssetPipelineBridge *bridge_ = nullptr;
            SelectionManager *selection_ = nullptr;
            UndoRedoManager *undo_redo_ = nullptr;

            uint64_t active_edit_uid_ = 0;
            std::string active_comp_id_;
            std::string active_before_json_;
            Math::Vec3 trs_before_pos_{0.0f};
            Math::Quat trs_before_rot_ = Math::Quat::identity();
            Math::Vec3 trs_before_scl_{1.0f};
            bool trs_editing_ = false;

            std::string add_comp_search_;
            std::string tex_picker_search_;
        };

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_UI_INSPECTOR_DOCK_HPP__ */
