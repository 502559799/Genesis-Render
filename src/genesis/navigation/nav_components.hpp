/*
 * Genesis Render - ECS Navigation Components (P4-3)
 */
#ifndef __GENESIS_NAV_COMPONENTS_HPP__
#define __GENESIS_NAV_COMPONENTS_HPP__

#include "navigation/nav_mesh.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Genesis
{
    namespace ECS
    {
        struct NavMeshVolumeComponent
        {
            static constexpr const char *kComponentName = "NavMesh";

            bool enabled = true;
            bool auto_bake = true;
            bool debug_draw = true;
            Navigation::NavMeshBakeSettings settings;
            std::string navmesh_asset; // optional saved .navmesh.json path

            // Runtime state (not serialized)
            std::shared_ptr<Navigation::NavMesh> nav_mesh;
            bool dirty = true;
        };

        enum class NavObstacleShape : uint8_t
        {
            Box = 0,
            Cylinder = 1
        };

        struct NavObstacleComponent
        {
            static constexpr const char *kComponentName = "NavObstacle";

            bool enabled = true;
            NavObstacleShape shape = NavObstacleShape::Box;
            Math::Vec3 half_extents = Math::Vec3(0.5f, 1.0f, 0.5f);
            float radius = 0.5f;
            float height = 2.0f;
            bool carve = true;
            float area_cost = 0.0f; // 0 = carve unwalkable; > 1 = slowdown/avoidance zone
        };

        enum class NavPathStatus : uint8_t
        {
            Idle = 0,
            Moving = 1,
            Arrived = 2,
            Partial = 3,
            Blocked = 4
        };

        struct NavAgentComponent
        {
            static constexpr const char *kComponentName = "NavAgent";

            bool enabled = true;
            float radius = 0.35f;
            float height = 1.8f;
            float max_speed = 3.2f;
            float acceleration = 10.0f;
            float angular_speed = 420.0f; // degrees/sec yaw turn speed
            float stopping_distance = 0.35f;
            bool avoidance_enabled = true;
            float avoidance_radius = 0.65f;
            float avoidance_weight = 1.6f;
            float auto_repath_interval = 0.35f;
            bool sync_animation_speed = true; // writes normalized speed [0..1] to AnimationTree("speed")
            bool debug_draw = true;

            // Runtime navigation state
            Math::Vec3 target = Math::Vec3(0.0f);
            bool has_target = false;
            bool repath_requested = false;
            std::vector<Math::Vec3> path;
            size_t path_index = 0;
            Math::Vec3 velocity = Math::Vec3(0.0f);
            float remaining_distance = 0.0f;
            bool arrived = false;
            NavPathStatus path_status = NavPathStatus::Idle;
            float repath_timer = 0.0f;
            uint64_t last_bake_revision = 0;
        };
    } // namespace ECS
} // namespace Genesis

#endif /* __GENESIS_NAV_COMPONENTS_HPP__ */
