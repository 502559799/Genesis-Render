/*
 * Genesis Render Editor - Hybrid closure & transaction Undo/Redo manager
 */
#include "editor/core/undo_redo_manager.hpp"

namespace Genesis
{
    namespace Editor
    {
        void UndoRedoManager::push(const std::string &label, std::function<void()> undo_fn, std::function<void()> redo_fn)
        {
            if (!undo_fn || !redo_fn) return;
            if (cursor_ < entries_.size())
            {
                // If saved_revision_ was in the discarded redo branch, it can never be reached again.
                for (size_t i = cursor_; i < entries_.size(); ++i)
                {
                    if (entries_[i].revision_id == saved_revision_)
                        saved_revision_ = UINT64_MAX;
                }
                entries_.erase(entries_.begin() + (std::ptrdiff_t)cursor_, entries_.end());
            }
            Entry e;
            e.revision_id = next_revision_++;
            e.label = label.empty() ? "Edit" : label;
            e.undo = std::move(undo_fn);
            e.redo = std::move(redo_fn);
            entries_.push_back(std::move(e));

            if (entries_.size() > limit_)
            {
                if (entries_.front().revision_id == saved_revision_)
                    saved_revision_ = UINT64_MAX;
                entries_.erase(entries_.begin());
            }
            cursor_ = entries_.size();
        }

        bool UndoRedoManager::undo()
        {
            if (!canUndo()) return false;
            --cursor_;
            entries_[cursor_].undo();
            return true;
        }

        bool UndoRedoManager::redo()
        {
            if (!canRedo()) return false;
            entries_[cursor_].redo();
            ++cursor_;
            return true;
        }

        bool UndoRedoManager::jumpTo(size_t target_cursor)
        {
            if (target_cursor > entries_.size()) target_cursor = entries_.size();
            if (target_cursor == cursor_) return false;
            while (cursor_ > target_cursor)
            {
                if (!undo()) break;
            }
            while (cursor_ < target_cursor)
            {
                if (!redo()) break;
            }
            return true;
        }

        void UndoRedoManager::clear()
        {
            entries_.clear();
            cursor_ = 0;
            saved_revision_ = 0;
            explicit_dirty_ = false;
        }

        void UndoRedoManager::markSaved()
        {
            saved_revision_ = currentRevision();
            explicit_dirty_ = false;
        }

        bool UndoRedoManager::isDirty() const
        {
            if (explicit_dirty_) return true;
            return currentRevision() != saved_revision_;
        }

    } // namespace Editor
} // namespace Genesis
