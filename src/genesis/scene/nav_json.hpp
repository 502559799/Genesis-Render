/*
 * Genesis Render - JSON ADL serializers for P4-3 Navigation ECS components
 */
#ifndef __GENESIS_SCENE_NAV_JSON_HPP__
#define __GENESIS_SCENE_NAV_JSON_HPP__

#include "external/json.hpp"
#include "navigation/nav_components.hpp"

#include <algorithm>
#include <stdexcept>

namespace Genesis::ECS
{
    inline void to_json(nlohmann::json &j, const NavMeshVolumeComponent &c)
    {
        j = {{"enabled", c.enabled},
             {"auto_bake", c.auto_bake},
             {"debug_draw", c.debug_draw},
             {"cell_size", c.settings.cell_size},
             {"agent_radius", c.settings.agent_radius},
             {"agent_height", c.settings.agent_height},
             {"max_slope_degrees", c.settings.max_slope_degrees},
             {"max_step_height", c.settings.max_step_height},
             {"bounds_min", {c.settings.bounds_min.x, c.settings.bounds_min.y, c.settings.bounds_min.z}},
             {"bounds_max", {c.settings.bounds_max.x, c.settings.bounds_max.y, c.settings.bounds_max.z}},
             {"auto_bounds", c.settings.auto_bounds},
             {"navmesh_asset", c.navmesh_asset}};
    }

    inline void from_json(const nlohmann::json &j, NavMeshVolumeComponent &c)
    {
        if (!j.is_object()) throw std::runtime_error("nav_mesh must be an object");
        c = NavMeshVolumeComponent{};
        c.enabled = j.value("enabled", c.enabled);
        c.auto_bake = j.value("auto_bake", c.auto_bake);
        c.debug_draw = j.value("debug_draw", c.debug_draw);
        c.settings.cell_size = std::clamp(j.value("cell_size", c.settings.cell_size), 0.1f, 4.0f);
        c.settings.agent_radius = std::clamp(j.value("agent_radius", c.settings.agent_radius), 0.05f, 4.0f);
        c.settings.agent_height = std::clamp(j.value("agent_height", c.settings.agent_height), 0.2f, 8.0f);
        c.settings.max_slope_degrees = std::clamp(j.value("max_slope_degrees", c.settings.max_slope_degrees), 5.0f, 85.0f);
        c.settings.max_step_height = std::clamp(j.value("max_step_height", c.settings.max_step_height), 0.05f, 3.0f);
        if (j.contains("bounds_min") && j["bounds_min"].is_array() && j["bounds_min"].size() >= 3)
            c.settings.bounds_min = Math::Vec3(j["bounds_min"][0].get<float>(), j["bounds_min"][1].get<float>(), j["bounds_min"][2].get<float>());
        if (j.contains("bounds_max") && j["bounds_max"].is_array() && j["bounds_max"].size() >= 3)
            c.settings.bounds_max = Math::Vec3(j["bounds_max"][0].get<float>(), j["bounds_max"][1].get<float>(), j["bounds_max"][2].get<float>());
        c.settings.auto_bounds = j.value("auto_bounds", c.settings.auto_bounds);
        c.navmesh_asset = j.value("navmesh_asset", std::string());
        c.dirty = true;
    }

    inline void to_json(nlohmann::json &j, const NavObstacleComponent &c)
    {
        j = {{"enabled", c.enabled},
             {"shape", c.shape == NavObstacleShape::Cylinder ? "cylinder" : "box"},
             {"half_extents", {c.half_extents.x, c.half_extents.y, c.half_extents.z}},
             {"radius", c.radius},
             {"height", c.height},
             {"carve", c.carve},
             {"area_cost", c.area_cost}};
    }

    inline void from_json(const nlohmann::json &j, NavObstacleComponent &c)
    {
        if (!j.is_object()) throw std::runtime_error("nav_obstacle must be an object");
        c = NavObstacleComponent{};
        c.enabled = j.value("enabled", c.enabled);
        const std::string sh = j.value("shape", std::string("box"));
        c.shape = (sh == "cylinder") ? NavObstacleShape::Cylinder : NavObstacleShape::Box;
        if (j.contains("half_extents") && j["half_extents"].is_array() && j["half_extents"].size() >= 3)
            c.half_extents = Math::Vec3(j["half_extents"][0].get<float>(), j["half_extents"][1].get<float>(), j["half_extents"][2].get<float>());
        c.radius = std::max(0.05f, j.value("radius", c.radius));
        c.height = std::max(0.1f, j.value("height", c.height));
        c.carve = j.value("carve", c.carve);
        c.area_cost = std::max(0.0f, j.value("area_cost", c.area_cost));
    }

    inline void to_json(nlohmann::json &j, const NavAgentComponent &c)
    {
        j = {{"enabled", c.enabled},
             {"radius", c.radius},
             {"height", c.height},
             {"max_speed", c.max_speed},
             {"acceleration", c.acceleration},
             {"angular_speed", c.angular_speed},
             {"stopping_distance", c.stopping_distance},
             {"avoidance_enabled", c.avoidance_enabled},
             {"avoidance_radius", c.avoidance_radius},
             {"avoidance_weight", c.avoidance_weight},
             {"auto_repath_interval", c.auto_repath_interval},
             {"sync_animation_speed", c.sync_animation_speed},
             {"debug_draw", c.debug_draw}};
    }

    inline void from_json(const nlohmann::json &j, NavAgentComponent &c)
    {
        if (!j.is_object()) throw std::runtime_error("nav_agent must be an object");
        c = NavAgentComponent{};
        c.enabled = j.value("enabled", c.enabled);
        c.radius = std::max(0.05f, j.value("radius", c.radius));
        c.height = std::max(0.1f, j.value("height", c.height));
        c.max_speed = std::max(0.0f, j.value("max_speed", c.max_speed));
        c.acceleration = std::max(0.1f, j.value("acceleration", c.acceleration));
        c.angular_speed = std::max(10.0f, j.value("angular_speed", c.angular_speed));
        c.stopping_distance = std::max(0.05f, j.value("stopping_distance", c.stopping_distance));
        c.avoidance_enabled = j.value("avoidance_enabled", c.avoidance_enabled);
        c.avoidance_radius = std::max(0.05f, j.value("avoidance_radius", c.avoidance_radius));
        c.avoidance_weight = std::max(0.0f, j.value("avoidance_weight", c.avoidance_weight));
        c.auto_repath_interval = std::max(0.0f, j.value("auto_repath_interval", c.auto_repath_interval));
        c.sync_animation_speed = j.value("sync_animation_speed", c.sync_animation_speed);
        c.debug_draw = j.value("debug_draw", c.debug_draw);
    }
} // namespace Genesis::ECS

#endif /* __GENESIS_SCENE_NAV_JSON_HPP__ */
