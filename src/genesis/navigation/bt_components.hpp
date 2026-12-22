/*
 * Genesis Render - ECS BehaviorTree Component (P4-3)
 */
#ifndef __GENESIS_BT_COMPONENTS_HPP__
#define __GENESIS_BT_COMPONENTS_HPP__

#include "navigation/behavior_tree.hpp"

#include <string>

namespace Genesis
{
    namespace ECS
    {
        struct BehaviorTreeComponent
        {
            static constexpr const char *kComponentName = "BehaviorTree";

            bool enabled = true;
            bool active = true;
            float tick_interval = 0.0f; // 0 = every frame
            std::string tree_asset;     // optional "ai/*.bt.json"
            Navigation::BehaviorTree tree;

            // Runtime status (not serialized)
            float tick_accum = 0.0f;
            Navigation::BTStatus last_status = Navigation::BTStatus::Idle;
            std::string active_node_name;
        };
    } // namespace ECS
} // namespace Genesis

#endif /* __GENESIS_BT_COMPONENTS_HPP__ */
