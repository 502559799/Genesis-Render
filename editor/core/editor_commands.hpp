#pragma once

#include "editor/core/component_registry.hpp"
#include "editor/core/selection_manager.hpp"
#include "editor/core/undo_redo_manager.hpp"

namespace Genesis::Editor
{
    // Local UI commands may change locks. Remote edits always respect them.
    bool editProperty(Engine &, UndoRedoManager &, ECS::Entity, const std::string &path,
                      const nlohmann::json &value, bool gesture = false);

    class EditorCommands
    {
    public:
        EditorCommands(Engine &, SelectionManager &, UndoRedoManager &);
        void observeSelection();
        using Save = std::function<std::string()>; // empty on success
        nlohmann::json execute(const nlohmann::json &request, const std::string &scene,
                               bool busy, const Save &save);
    private:
        Engine &engine_;
        SelectionManager &selection_;
        UndoRedoManager &history_;
        std::string session_;
        uint64_t selection_generation_ = 0;
        std::vector<uint64_t> last_selection_;
        std::string version() const;
    };
}
