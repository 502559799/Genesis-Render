/*
 * Genesis Render Editor - Hybrid closure & transaction Undo/Redo manager
 *
 * Combines Godot's closure-based EditorUndoRedoManager (property/gizmo edits
 * mutate only the target component via stable UID without resetting active
 * particle pools) with gesture coalescing and save-point dirty tracking.
 */
#ifndef __GENESIS_EDITOR_CORE_UNDO_REDO_HPP__
#define __GENESIS_EDITOR_CORE_UNDO_REDO_HPP__

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Editor
    {
        class UndoRedoManager
        {
        public:
            struct Entry
            {
                uint64_t revision_id = 0;
                std::string label;
                std::function<bool()> undo;
                std::function<bool()> redo;
            };

            void push(const std::string &label, std::function<void()> undo_fn, std::function<void()> redo_fn);
            void pushChecked(const std::string &label, std::function<bool()> undo_fn, std::function<bool()> redo_fn,
                             const std::string &gesture = {});
            void endGesture() { gesture_.clear(); }
            // Unlike the dirty save point, a command token never rewinds on undo or reload.
            uint64_t generation() const { return generation_; }
            bool undo();
            bool redo();
            bool jumpTo(size_t target_cursor);
            void clear();

            bool canUndo() const { return cursor_ > 0; }
            bool canRedo() const { return cursor_ < entries_.size(); }
            std::string undoLabel() const { return canUndo() ? entries_[cursor_ - 1].label : ""; }
            std::string redoLabel() const { return canRedo() ? entries_[cursor_].label : ""; }

            size_t cursor() const { return cursor_; }
            size_t size() const { return entries_.size(); }
            const std::vector<Entry> &entries() const { return entries_; }

            void setLimit(size_t max_entries) { limit_ = max_entries < 8 ? 8 : max_entries; }

            // Save-point tracking so the titlebar dirty '*' clears automatically
            // when the user saves or undoes back to the last saved revision.
            void markSaved();
            void markExplicitDirty() { endGesture(); ++generation_; explicit_dirty_ = true; }
            bool isDirty() const;

        private:
            std::vector<Entry> entries_;
            size_t cursor_ = 0;
            size_t limit_ = 250;
            uint64_t next_revision_ = 1;
            uint64_t saved_revision_ = 0;
            uint64_t base_revision_ = 0;
            bool explicit_dirty_ = false;
            uint64_t generation_ = 0;
            std::string gesture_;

            uint64_t currentRevision() const { return cursor_ == 0 ? base_revision_ : entries_[cursor_ - 1].revision_id; }
        };

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_CORE_UNDO_REDO_HPP__ */
