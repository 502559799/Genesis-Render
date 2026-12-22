/*
 * Genesis Render - 2.5D Navigation Mesh, Dynamic Obstacle Carving & A* Pathfinding (P4-3)
 *
 * Backend-neutral, deterministic CPU navigation runtime supporting static geometry baking,
 * terrain heightfields, runtime box/cylinder obstacle carving, A* pathfinding with area
 * weights, LOS string-pulling smoothing, and 3D debug line visualization.
 */
#ifndef __GENESIS_NAV_MESH_HPP__
#define __GENESIS_NAV_MESH_HPP__

#include "foundation_layer/math/math.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Genesis
{
    namespace ECS { class World; }
    namespace Render { class RenderSystem; }

    namespace Navigation
    {
        struct NavMeshBakeSettings
        {
            float cell_size = 0.45f;
            float agent_radius = 0.35f;
            float agent_height = 1.8f;
            float max_slope_degrees = 45.0f;
            float max_step_height = 0.45f;
            Math::Vec3 bounds_min = Math::Vec3(-16.0f, -2.0f, -16.0f);
            Math::Vec3 bounds_max = Math::Vec3(16.0f, 8.0f, 16.0f);
            bool auto_bounds = true;
        };

        struct DynamicObstacleVolume
        {
            enum class Shape : uint8_t { Box = 0, Cylinder = 1 };
            Shape shape = Shape::Box;
            Math::Vec3 center = Math::Vec3(0.0f);
            Math::Vec3 half_extents = Math::Vec3(0.5f); // Box half extents
            Math::Quat rotation = Math::Quat::identity();
            float radius = 0.5f;   // Cylinder radius
            float height = 2.0f;   // Cylinder full height
            float area_cost = 0.0f; // <= 0 means unwalkable carve; > 0 adds traversal cost penalty
        };

        struct NavCell
        {
            float height = 0.0f;
            uint8_t base_walkable = 0; // static baked walkability
            uint8_t walkable = 0;      // effective walkability after dynamic carving
            float area_cost = 1.0f;    // >= 1.0 traversal cost multiplier
        };

        struct NavMeshStats
        {
            int32_t width = 0;
            int32_t depth = 0;
            uint32_t walkable_cells = 0;
            uint32_t carved_cells = 0;
            uint32_t active_obstacles = 0;
            uint64_t bake_revision = 0;
        };

        class NavMesh
        {
        public:
            NavMesh() = default;

            // Bake static walkable surface from ECS static meshes, colliders, and Terrain3D.
            bool bakeFromWorld(const ECS::World &world, const NavMeshBakeSettings &settings);

            // Create a flat analytical walkable grid (useful for unit tests and 2D/top-down stages).
            bool bakeFlat(const NavMeshBakeSettings &settings, float floor_height = 0.0f);

            // Apply dynamic obstacles on top of static baked cells (fast incremental recarve).
            void applyDynamicObstacles(const std::vector<DynamicObstacleVolume> &obstacles);

            // Query helpers
            bool valid() const { return width_ > 0 && depth_ > 0 && !cells_.empty(); }
            bool worldToGrid(const Math::Vec3 &pos, int32_t &gx, int32_t &gz) const;
            Math::Vec3 gridToWorld(int32_t gx, int32_t gz) const;
            bool isWalkable(int32_t gx, int32_t gz) const;
            bool isWalkableWorld(const Math::Vec3 &pos) const;
            bool findNearestWalkable(const Math::Vec3 &pos, Math::Vec3 &out_pos, int32_t max_search_radius = 12) const;

            // 2D grid line-of-sight check on walkable cells (respects step height & dynamic carving).
            bool hasLineOfSight(const Math::Vec3 &a, const Math::Vec3 &b) const;

            // A* pathfinding with 8-connected neighbors, area costs, and LOS string-pulling smoothing.
            // Returns true if a path (complete or partial fallback to closest reachable cell) was found.
            bool findPath(const Math::Vec3 &start, const Math::Vec3 &goal,
                          std::vector<Math::Vec3> &out_waypoints,
                          bool *out_partial = nullptr) const;

            // Render walkable perimeter/grid and carved obstacles using RenderSystem::drawLine.
            void debugDraw(Render::RenderSystem &render, bool draw_cells = true, bool draw_obstacles = true) const;

            const NavMeshBakeSettings &settings() const { return settings_; }
            const NavMeshStats &stats() const { return stats_; }
            int32_t width() const { return width_; }
            int32_t depth() const { return depth_; }
            const std::vector<NavCell> &cells() const { return cells_; }

            // JSON persistence for .navmesh.json assets
            std::string toJson(int indent = 2) const;
            bool fromJson(const std::string &text, std::string *error = nullptr);

        private:
            void recomputeStats(uint32_t active_obstacles);
            void smoothPath(std::vector<Math::Vec3> &pts) const;
            inline int32_t cellIndex(int32_t gx, int32_t gz) const { return gz * width_ + gx; }

            NavMeshBakeSettings settings_;
            Math::Vec3 origin_ = Math::Vec3(0.0f);
            int32_t width_ = 0;
            int32_t depth_ = 0;
            std::vector<NavCell> cells_;
            std::vector<DynamicObstacleVolume> last_obstacles_;
            NavMeshStats stats_;
        };
    } // namespace Navigation
} // namespace Genesis

#endif /* __GENESIS_NAV_MESH_HPP__ */
