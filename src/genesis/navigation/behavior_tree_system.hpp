/*
 * Genesis Render - ECS BehaviorTreeSystem (order 75, runs before NavigationSystem & AnimationSystem)
 */
#ifndef __GENESIS_BEHAVIOR_TREE_SYSTEM_HPP__
#define __GENESIS_BEHAVIOR_TREE_SYSTEM_HPP__

#include "ecs/ecs.hpp"
#include "navigation/bt_components.hpp"

#include <cstdint>
#include <functional>

namespace Genesis
{
    namespace Navigation
    {
        class NavigationSystem;

        class BehaviorTreeSystem : public ECS::System
        {
        public:
            explicit BehaviorTreeSystem(NavigationSystem *nav = nullptr) : nav_(nav) {}

            const char *name() const override { return "BehaviorTreeSystem"; }
            int32_t order() const override { return 75; }
            void update(ECS::World &world, float delta_time) override;

            void stepForPreview(ECS::World &world, float dt);
            void setLuaCallbackHandler(std::function<BTStatus(ECS::Entity, const std::string &, Blackboard &)> fn)
            {
                lua_callback_ = std::move(fn);
            }

            uint32_t activeTrees() const { return active_trees_; }

        private:
            void stepInternal(ECS::World &world, float dt);

            NavigationSystem *nav_ = nullptr;
            std::function<BTStatus(ECS::Entity, const std::string &, Blackboard &)> lua_callback_;
            uint64_t tick_frame_ = 0;
            uint32_t active_trees_ = 0;
        };
    } // namespace Navigation
} // namespace Genesis

#endif /* __GENESIS_BEHAVIOR_TREE_SYSTEM_HPP__ */
