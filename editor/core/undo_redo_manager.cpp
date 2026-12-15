/*
 * Genesis Render Editor - Hybrid closure & transaction Undo/Redo manager
 */
#include "editor/core/undo_redo_manager.hpp"

namespace Genesis
{
    namespace Editor
    {
        void UndoRedoManager::push(const std::string &label, std::function<void()> undo_fn,
                                   std::function<void()> redo_fn)
        {
            if (!undo_fn || !redo_fn) return;
            pushChecked(label, [fn = std::move(undo_fn)] { fn(); return true; },
                               [fn = std::move(redo_fn)] { fn(); return true; });
        }

        void UndoRedoManager::pushChecked(const std::string &label, std::function<bool()> undo_fn,
                                          std::function<bool()> redo_fn, const std::string &gesture)
        {
            if (!undo_fn || !redo_fn) return;
            ++generation_;
            if (!gesture.empty() && gesture == gesture_ && cursor_ && !canRedo())
            {
                entries_.back().redo = std::move(redo_fn);
                return;
            }
            gesture_ = gesture;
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
                base_revision_ = entries_.front().revision_id;
                entries_.erase(entries_.begin());
            }
            cursor_ = entries_.size();
        }

        bool UndoRedoManager::undo()
        {
            if (!canUndo() || !entries_[cursor_ - 1].undo()) return false;
            endGesture();
            ++generation_;
            --cursor_;
            return true;
        }

        bool UndoRedoManager::redo()
        {
            if (!canRedo() || !entries_[cursor_].redo()) return false;
            endGesture();
            ++generation_;
            ++cursor_;
            return true;
        }

        bool UndoRedoManager::jumpTo(size_t target_cursor)
        {
            if (target_cursor > entries_.size()) target_cursor = entries_.size();
            if (target_cursor == cursor_) return false;
            while (cursor_ > target_cursor)
            {
                if (!undo()) return false;
            }
            while (cursor_ < target_cursor)
            {
                if (!redo()) return false;
            }
            return true;
        }

        void UndoRedoManager::clear()
        {
            endGesture();
            ++generation_;
            entries_.clear();
            cursor_ = 0;
            saved_revision_ = 0;
            base_revision_ = 0;
            explicit_dirty_ = false;
        }

        void UndoRedoManager::markSaved()
        {
            endGesture();
            ++generation_;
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
