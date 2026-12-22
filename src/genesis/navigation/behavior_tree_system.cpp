/*
 * Genesis Render - ECS BehaviorTreeSystem implementation (P4-3)
 */
#include "navigation/behavior_tree_system.hpp"
#include "navigation/navigation_system.hpp"

namespace Genesis
{
    namespace Navigation
    {
        void BehaviorTreeSystem::update(ECS::World &world, float delta_time)
        {
            if (world.simulationSuspended() || delta_time <= 0.0f) return;
            stepInternal(world, delta_time);
        }

        void BehaviorTreeSystem::stepForPreview(ECS::World &world, float dt)
        {
            if (dt <= 0.0f) return;
            stepInternal(world, dt);
        }

        void BehaviorTreeSystem::stepInternal(ECS::World &world, float dt)
        {
            ++tick_frame_;
            active_trees_ = 0;
            world.each<ECS::BehaviorTreeComponent>([&](ECS::Entity e, ECS::BehaviorTreeComponent &bt) {
                if (!bt.enabled || !bt.active || !bt.tree.root) return;
                ++active_trees_;
                float step_dt = dt;
                if (bt.tick_interval > 0.0f)
                {
                    bt.tick_accum += dt;
                    if (bt.tick_accum < bt.tick_interval) return;
                    step_dt = bt.tick_accum;
                    bt.tick_accum = 0.0f;
                }
                BTTickContext ctx;
                ctx.world = &world;
                ctx.entity = e;
                ctx.navigation = nav_;
                ctx.dt = step_dt;
                ctx.frame = tick_frame_;
                ctx.custom_callback = lua_callback_;
                bt.last_status = bt.tree.tick(ctx);
                bt.active_node_name = bt.tree.activeLeafName();
            });
        }
    } // namespace Navigation
} // namespace Genesis
