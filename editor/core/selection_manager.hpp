/*
 * Genesis Render Editor - Ordered UID-backed selection set
 *
 * Stores stable node UIDs rather than transient ECS::Entity handles so
 * selection automatically survives structural undo/redo and scene reloads.
 * The last selected item is the primary selection inspected in the Inspector.
 */
#ifndef __GENESIS_EDITOR_CORE_SELECTION_HPP__
#define __GENESIS_EDITOR_CORE_SELECTION_HPP__

#include "editor/core/editor_meta.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Editor
    {
        class SelectionManager
        {
        public:
            // An inspected bus is not a scene node. Editing it must not leave
            // a hidden node targeted by Delete, Duplicate or viewport gizmos.
            void inspectAudioBus(const std::string &name) { selected_uids_.clear(); audio_bus_ = name; }
            const std::string &inspectedAudioBus() const { return audio_bus_; }
            void clear() { selected_uids_.clear(); audio_bus_.clear(); }
            bool empty() const { return selected_uids_.empty(); }
            size_t count() const { return selected_uids_.size(); }

            void selectSingle(uint64_t uid);
            void selectEntity(const ECS::World &world, ECS::Entity e, bool additive_toggle = false);
            void addUid(uint64_t uid);
            void removeUid(uint64_t uid);
            bool containsUid(uint64_t uid) const;
            bool containsEntity(const ECS::World &world, ECS::Entity e) const;

            uint64_t primaryUid() const { return selected_uids_.empty() ? 0 : selected_uids_.back(); }
            ECS::Entity primaryEntity(const ECS::World &world) const;
            std::vector<ECS::Entity> entities(const ECS::World &world) const;
            const std::vector<uint64_t> &uids() const { return selected_uids_; }
            void setUids(const std::vector<uint64_t> &uids) { audio_bus_.clear(); selected_uids_ = uids; }

            // Removes any UIDs that are no longer alive in `world`.
            void pruneDead(const ECS::World &world);

        private:
            std::vector<uint64_t> selected_uids_;
            std::string audio_bus_;
        };

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_CORE_SELECTION_HPP__ */
