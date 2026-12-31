/*
 * Genesis Render Editor - Godot 4 Style Scene Hierarchy Dock
 */
#ifndef __GENESIS_EDITOR_UI_SCENE_TREE_DOCK_HPP__
#define __GENESIS_EDITOR_UI_SCENE_TREE_DOCK_HPP__

#include "editor/core/editor_meta.hpp"
#include "editor/core/selection_manager.hpp"
#include "editor/core/undo_redo_manager.hpp"
#include "engine/engine.hpp"

#include <functional>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Editor
    {
        class SceneTreeDock
        {
        public:
            void initialize(Engine *engine,
                            UidGenerator *uids,
                            SelectionManager *selection,
                            UndoRedoManager *undo_redo);

            void setAssetRoot(const std::string &root) { asset_root_ = root; }
            void draw();
            void reveal(ECS::Entity entity);

            void openAddNodePopup(ECS::Entity parent = ECS::nullEntity());

            ECS::Entity createNodeInteractive(EditorNodeKind kind,
                                              const std::string &custom_name = "",
                                              const std::string &extra_preset = "",
                                              ECS::Entity parent = ECS::nullEntity(),
                                              const std::function<void(ECS::Entity)> &setup = {});
            ECS::Entity createGaussianSplat(const std::string &path, const Math::Vec3 &position);

            void duplicateSelection();
            void deleteSelection();

            std::function<void()> onFocusRequested;
            std::function<void(const std::string &msg)> onLog;
            std::function<void(ECS::Entity root)> onSaveAsPrefab;
            std::function<void(ECS::Entity root)> onApplyPrefab;
            std::function<void(ECS::Entity root)> onRevertPrefab;
            std::function<void(ECS::Entity root)> onUnpackPrefab;
            std::function<void(ECS::Entity root)> onSaveAsVfx;

        private:
            void drawEntityRow(ECS::Entity entity);
            void drawAddNodeModal();
            void reparentWithUndo(ECS::Entity child, ECS::Entity new_parent);

            Engine *engine_ = nullptr;
            UidGenerator *uids_ = nullptr;
            SelectionManager *selection_ = nullptr;
            UndoRedoManager *undo_redo_ = nullptr;
            std::string asset_root_ = "assets";

            std::string filter_text_;
            std::vector<uint64_t> reveal_path_;
            std::string modal_search_;
            bool open_add_modal_ = false;
            uint64_t add_parent_uid_ = 0;

            uint64_t renaming_uid_ = 0;
            char rename_buf_[128] = {};
        };

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_UI_SCENE_TREE_DOCK_HPP__ */
