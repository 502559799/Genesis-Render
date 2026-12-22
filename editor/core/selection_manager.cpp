/*
 * Genesis Render Editor - Ordered UID-backed selection set
 */
#include "editor/core/selection_manager.hpp"

#include <algorithm>

namespace Genesis
{
    namespace Editor
    {
        void SelectionManager::selectSingle(uint64_t uid)
        {
            clear();
            if (uid != 0) selected_uids_.push_back(uid);
        }

        void SelectionManager::selectEntity(const ECS::World &world, ECS::Entity e, bool additive_toggle)
        {
            const uint64_t uid = uidOf(world, e);
            if (uid == 0)
            {
                if (!additive_toggle) clear();
                return;
            }
            if (!additive_toggle)
            {
                selectSingle(uid);
                return;
            }
            if (containsUid(uid)) removeUid(uid);
            else addUid(uid);
        }

        void SelectionManager::addUid(uint64_t uid)
        {
            if (uid == 0) return;
            audio_bus_.clear();
            auto it = std::find(selected_uids_.begin(), selected_uids_.end(), uid);
            if (it != selected_uids_.end()) selected_uids_.erase(it);
            selected_uids_.push_back(uid);
        }

        void SelectionManager::removeUid(uint64_t uid)
        {
            selected_uids_.erase(std::remove(selected_uids_.begin(), selected_uids_.end(), uid), selected_uids_.end());
        }

        bool SelectionManager::containsUid(uint64_t uid) const
        {
            return uid != 0 && std::find(selected_uids_.begin(), selected_uids_.end(), uid) != selected_uids_.end();
        }

        bool SelectionManager::containsEntity(const ECS::World &world, ECS::Entity e) const
        {
            return containsUid(uidOf(world, e));
        }

        ECS::Entity SelectionManager::primaryEntity(const ECS::World &world) const
        {
            for (auto it = selected_uids_.rbegin(); it != selected_uids_.rend(); ++it)
            {
                ECS::Entity e = findEntityByUid(world, *it);
                if (e.valid()) return e;
            }
            return ECS::nullEntity();
        }

        std::vector<ECS::Entity> SelectionManager::entities(const ECS::World &world) const
        {
            std::vector<ECS::Entity> out;
            out.reserve(selected_uids_.size());
            for (uint64_t uid : selected_uids_)
            {
                ECS::Entity e = findEntityByUid(world, uid);
                if (e.valid()) out.push_back(e);
            }
            return out;
        }

        void SelectionManager::pruneDead(const ECS::World &world)
        {
            selected_uids_.erase(
                std::remove_if(selected_uids_.begin(), selected_uids_.end(),
                               [&](uint64_t uid) { return !findEntityByUid(world, uid).valid(); }),
                selected_uids_.end());
        }

    } // namespace Editor
} // namespace Genesis
