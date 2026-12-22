/*
 * Genesis Render - ECS NavigationSystem (NavMesh, Dynamic Obstacles, Crowd Avoidance & Debug Draw)
 */
#ifndef __GENESIS_NAVIGATION_SYSTEM_HPP__
#define __GENESIS_NAVIGATION_SYSTEM_HPP__

#include "ecs/ecs.hpp"
#include "navigation/nav_components.hpp"

#include <cstdint>
#include <memory>
#include <vector>

namespace Genesis
{
    namespace Render { class RenderSystem; }

    namespace Navigation
    {
        class NavigationSystem : public ECS::System
        {
        public:
            explicit NavigationSystem(Render::RenderSystem *render = nullptr) : render_(render) {}

            const char *name() const override { return "NavigationSystem"; }
            int32_t order() const override { return 80; }
            void update(ECS::World &world, float delta_time) override;

            // Explicit preview stepping for Editor 3D live preview when game simulation is suspended.
            void stepForPreview(ECS::World &world, float dt);
            void drawDebugOverlay(ECS::World &world);

            // Public runtime API (reused by BehaviorTree, Lua bindings, and Editor)
            bool bakeNavMesh(ECS::World &world);
            std::shared_ptr<NavMesh> activeNavMesh(ECS::World &world);
            bool setAgentTarget(ECS::World &world, ECS::Entity entity, const Math::Vec3 &target);
            void stopAgent(ECS::World &world, ECS::Entity entity);
            bool findPath(ECS::World &world, const Math::Vec3 &start, const Math::Vec3 &goal,
                          std::vector<Math::Vec3> &out_waypoints, bool *out_partial = nullptr);

            uint32_t activeAgents() const { return active_agents_; }
            uint32_t activeObstacles() const { return active_obstacles_; }
            uint64_t obstacleHash() const { return last_obstacle_hash_; }

        private:
            void stepInternal(ECS::World &world, float dt, bool allow_move);
            void syncDynamicObstacles(ECS::World &world, NavMesh &mesh, bool force);

            Render::RenderSystem *render_ = nullptr;
            std::shared_ptr<NavMesh> fallback_mesh_;
            uint64_t last_obstacle_hash_ = 0;
            uint32_t active_agents_ = 0;
            uint32_t active_obstacles_ = 0;
        };
    } // namespace Navigation
} // namespace Genesis

#endif /* __GENESIS_NAVIGATION_SYSTEM_HPP__ */
