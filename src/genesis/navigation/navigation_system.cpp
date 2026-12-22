/*
 * Genesis Render - ECS NavigationSystem implementation (P4-3)
 */
#include "navigation/navigation_system.hpp"

#include "animation/animation_components.hpp"
#include "ecs/components.hpp"
#include "renderer/render_system.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Genesis
{
    namespace Navigation
    {
        namespace
        {
            uint64_t mixHash(uint64_t h, uint64_t v)
            {
                h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
                return h;
            }

            uint64_t hashFloat(uint64_t h, float f)
            {
                const int32_t q = (int32_t)std::round(f * 200.0f);
                return mixHash(h, (uint64_t)(uint32_t)q);
            }

            float shortestAngleDelta(float from, float to)
            {
                float d = std::fmod(to - from + 3.14159265f, 6.2831853f);
                if (d < 0.0f) d += 6.2831853f;
                return d - 3.14159265f;
            }

            float extractYaw(const Math::Quat &q)
            {
                const Math::Vec3 fwd = q.rotate(Math::Vec3(0.0f, 0.0f, 1.0f));
                return std::atan2(fwd.x, fwd.z);
            }
        } // namespace

        bool NavigationSystem::bakeNavMesh(ECS::World &world)
        {
            bool baked_any = false;
            world.each<ECS::NavMeshVolumeComponent>([&](ECS::Entity, ECS::NavMeshVolumeComponent &vol) {
                if (!vol.enabled) return;
                if (!vol.nav_mesh) vol.nav_mesh = std::make_shared<NavMesh>();
                if (vol.nav_mesh->bakeFromWorld(world, vol.settings))
                {
                    vol.dirty = false;
                    baked_any = true;
                    syncDynamicObstacles(world, *vol.nav_mesh, true);
                }
            });
            if (!baked_any)
            {
                if (!fallback_mesh_) fallback_mesh_ = std::make_shared<NavMesh>();
                NavMeshBakeSettings def;
                baked_any = fallback_mesh_->bakeFromWorld(world, def);
                if (baked_any) syncDynamicObstacles(world, *fallback_mesh_, true);
            }
            return baked_any;
        }

        std::shared_ptr<NavMesh> NavigationSystem::activeNavMesh(ECS::World &world)
        {
            std::shared_ptr<NavMesh> found;
            world.each<ECS::NavMeshVolumeComponent>([&](ECS::Entity, ECS::NavMeshVolumeComponent &vol) {
                if (found || !vol.enabled) return;
                if (!vol.nav_mesh) vol.nav_mesh = std::make_shared<NavMesh>();
                if ((vol.dirty || !vol.nav_mesh->valid()) && vol.auto_bake)
                {
                    vol.nav_mesh->bakeFromWorld(world, vol.settings);
                    vol.dirty = false;
                    syncDynamicObstacles(world, *vol.nav_mesh, true);
                }
                if (vol.nav_mesh->valid()) found = vol.nav_mesh;
            });
            if (found) return found;
            bool has_agents = false;
            world.each<ECS::NavAgentComponent>([&](ECS::Entity, ECS::NavAgentComponent &a) {
                if (a.enabled) has_agents = true;
            });
            if (!has_agents) return nullptr;
            if (!fallback_mesh_ || !fallback_mesh_->valid())
            {
                fallback_mesh_ = std::make_shared<NavMesh>();
                fallback_mesh_->bakeFromWorld(world, NavMeshBakeSettings{});
                syncDynamicObstacles(world, *fallback_mesh_, true);
            }
            return fallback_mesh_;
        }

        void NavigationSystem::syncDynamicObstacles(ECS::World &world, NavMesh &mesh, bool force)
        {
            std::vector<DynamicObstacleVolume> volumes;
            uint64_t hash = 0x123456789abcdef0ULL;
            world.each<ECS::NavObstacleComponent>([&](ECS::Entity e, ECS::NavObstacleComponent &obs) {
                if (!obs.enabled || !obs.carve) return;
                const auto *tc = world.getComponent<ECS::TransformComponent>(e);
                if (!tc) return;
                DynamicObstacleVolume v;
                v.shape = obs.shape == ECS::NavObstacleShape::Cylinder
                    ? DynamicObstacleVolume::Shape::Cylinder
                    : DynamicObstacleVolume::Shape::Box;
                v.center = tc->position;
                v.rotation = tc->rotation;
                v.half_extents = Math::Vec3(
                    std::max(0.05f, obs.half_extents.x * std::fabs(tc->scale.x)),
                    std::max(0.05f, obs.half_extents.y * std::fabs(tc->scale.y)),
                    std::max(0.05f, obs.half_extents.z * std::fabs(tc->scale.z)));
                const float s_xz = std::max(std::fabs(tc->scale.x), std::fabs(tc->scale.z));
                v.radius = std::max(0.05f, obs.radius * s_xz);
                v.height = std::max(0.1f, obs.height * std::fabs(tc->scale.y));
                v.area_cost = obs.area_cost;
                hash = mixHash(hash, (uint64_t)e.id);
                hash = mixHash(hash, (uint64_t)v.shape);
                hash = hashFloat(hash, v.center.x);
                hash = hashFloat(hash, v.center.y);
                hash = hashFloat(hash, v.center.z);
                hash = hashFloat(hash, v.half_extents.x);
                hash = hashFloat(hash, v.half_extents.y);
                hash = hashFloat(hash, v.half_extents.z);
                hash = hashFloat(hash, v.radius);
                hash = hashFloat(hash, v.area_cost);
                volumes.push_back(v);
            });
            active_obstacles_ = (uint32_t)volumes.size();
            if (force || hash != last_obstacle_hash_)
            {
                mesh.applyDynamicObstacles(volumes);
                last_obstacle_hash_ = hash;
                // Mark active agents for repath when dynamic obstacles move or toggle.
                world.each<ECS::NavAgentComponent>([&](ECS::Entity, ECS::NavAgentComponent &agent) {
                    if (agent.enabled && agent.has_target) agent.repath_requested = true;
                });
            }
        }

        bool NavigationSystem::setAgentTarget(ECS::World &world, ECS::Entity entity, const Math::Vec3 &target)
        {
            auto *agent = world.getComponent<ECS::NavAgentComponent>(entity);
            if (!agent) return false;
            agent->target = target;
            agent->has_target = true;
            agent->arrived = false;
            agent->repath_requested = true;
            agent->path_status = ECS::NavPathStatus::Moving;
            return true;
        }

        void NavigationSystem::stopAgent(ECS::World &world, ECS::Entity entity)
        {
            auto *agent = world.getComponent<ECS::NavAgentComponent>(entity);
            if (!agent) return;
            agent->has_target = false;
            agent->repath_requested = false;
            agent->path.clear();
            agent->path_index = 0;
            agent->velocity = Math::Vec3(0.0f);
            agent->remaining_distance = 0.0f;
            agent->arrived = false;
            agent->path_status = ECS::NavPathStatus::Idle;
        }

        bool NavigationSystem::findPath(ECS::World &world, const Math::Vec3 &start, const Math::Vec3 &goal,
                                        std::vector<Math::Vec3> &out_waypoints, bool *out_partial)
        {
            auto mesh = activeNavMesh(world);
            if (!mesh || !mesh->valid()) return false;
            syncDynamicObstacles(world, *mesh, false);
            return mesh->findPath(start, goal, out_waypoints, out_partial);
        }

        void NavigationSystem::update(ECS::World &world, float delta_time)
        {
            const bool allow_move = !world.simulationSuspended() && delta_time > 0.0f;
            stepInternal(world, allow_move ? delta_time : 0.0f, allow_move);
            drawDebugOverlay(world);
        }

        void NavigationSystem::stepForPreview(ECS::World &world, float dt)
        {
            stepInternal(world, dt, dt > 0.0f);
            drawDebugOverlay(world);
        }

        void NavigationSystem::stepInternal(ECS::World &world, float dt, bool allow_move)
        {
            auto mesh = activeNavMesh(world);
            if (!mesh || !mesh->valid())
            {
                active_agents_ = 0;
                return;
            }
            syncDynamicObstacles(world, *mesh, false);
            const uint64_t bake_rev = mesh->stats().bake_revision;

            struct AgentSnapshot
            {
                ECS::Entity entity;
                Math::Vec3 pos;
                Math::Vec3 vel;
                float radius;
            };
            std::vector<AgentSnapshot> snapshots;
            world.each<ECS::NavAgentComponent>([&](ECS::Entity e, ECS::NavAgentComponent &a) {
                if (!a.enabled) return;
                if (const auto *tc = world.getComponent<ECS::TransformComponent>(e))
                    snapshots.push_back({e, tc->position, a.velocity, a.avoidance_radius});
            });
            active_agents_ = (uint32_t)snapshots.size();
            if (!allow_move) return;

            world.each<ECS::NavAgentComponent>([&](ECS::Entity e, ECS::NavAgentComponent &agent) {
                if (!agent.enabled) return;
                auto *tc = world.getComponent<ECS::TransformComponent>(e);
                if (!tc) return;

                if (!agent.has_target)
                {
                    agent.velocity *= std::max(0.0f, 1.0f - agent.acceleration * dt);
                    if (Math::length(agent.velocity) < 0.02f) agent.velocity = Math::Vec3(0.0f);
                    agent.path_status = ECS::NavPathStatus::Idle;
                    if (agent.sync_animation_speed)
                        if (auto *at = world.getComponent<ECS::AnimationTreeComponent>(e))
                            at->tree.setParameter("speed", 0.0f);
                    return;
                }

                agent.repath_timer += dt;
                bool path_invalid = agent.path.empty() || agent.path_index >= agent.path.size() ||
                                    agent.last_bake_revision != bake_rev;
                if (!path_invalid && agent.path_index < agent.path.size())
                {
                    // Detect if the upcoming path segment became blocked by a dynamic obstacle.
                    if (!mesh->isWalkableWorld(agent.path[agent.path_index])) path_invalid = true;
                }
                if (agent.repath_requested || path_invalid ||
                    (agent.auto_repath_interval > 0.0f && agent.repath_timer >= agent.auto_repath_interval))
                {
                    agent.repath_requested = false;
                    agent.repath_timer = 0.0f;
                    agent.last_bake_revision = bake_rev;
                    bool partial = false;
                    if (mesh->findPath(tc->position, agent.target, agent.path, &partial))
                    {
                        agent.path_index = (agent.path.size() > 1) ? 1 : 0;
                        agent.path_status = partial ? ECS::NavPathStatus::Partial : ECS::NavPathStatus::Moving;
                    }
                    else
                    {
                        agent.path.clear();
                        agent.path_index = 0;
                        agent.path_status = ECS::NavPathStatus::Blocked;
                    }
                }

                const float dist_to_goal = std::hypot(agent.target.x - tc->position.x, agent.target.z - tc->position.z);
                const bool partial_end = (agent.path_status == ECS::NavPathStatus::Partial && !agent.path.empty() &&
                                          std::hypot(agent.path.back().x - tc->position.x,
                                                     agent.path.back().z - tc->position.z) <= agent.stopping_distance);
                if (dist_to_goal <= agent.stopping_distance || partial_end)
                {
                    agent.velocity = Math::Vec3(0.0f);
                    agent.remaining_distance = dist_to_goal;
                    agent.arrived = (dist_to_goal <= agent.stopping_distance);
                    if (agent.arrived) agent.path_status = ECS::NavPathStatus::Arrived;
                    if (agent.sync_animation_speed)
                        if (auto *at = world.getComponent<ECS::AnimationTreeComponent>(e))
                            at->tree.setParameter("speed", 0.0f);
                    return;
                }

                if (agent.path.empty() || agent.path_index >= agent.path.size())
                {
                    agent.velocity = Math::Vec3(0.0f);
                    agent.remaining_distance = dist_to_goal;
                    if (agent.sync_animation_speed)
                        if (auto *at = world.getComponent<ECS::AnimationTreeComponent>(e))
                            at->tree.setParameter("speed", 0.0f);
                    return;
                }

                // Advance waypoint index when close to intermediate corner
                while (agent.path_index + 1 < agent.path.size())
                {
                    const Math::Vec3 &wp = agent.path[agent.path_index];
                    const float d = std::hypot(wp.x - tc->position.x, wp.z - tc->position.z);
                    if (d <= std::max(0.25f, agent.radius * 0.9f)) ++agent.path_index;
                    else break;
                }

                // Compute remaining path length
                float rem = 0.0f;
                Math::Vec3 prev = tc->position;
                for (size_t i = agent.path_index; i < agent.path.size(); ++i)
                {
                    rem += std::hypot(agent.path[i].x - prev.x, agent.path[i].z - prev.z);
                    prev = agent.path[i];
                }
                agent.remaining_distance = rem;

                const Math::Vec3 &wp = agent.path[agent.path_index];
                Math::Vec3 to_wp(wp.x - tc->position.x, 0.0f, wp.z - tc->position.z);
                const float wp_dist = std::hypot(to_wp.x, to_wp.z);
                Math::Vec3 desired_vel(0.0f);
                if (wp_dist > 1e-4f)
                {
                    const float slow_radius = std::max(agent.stopping_distance * 2.2f, 0.8f);
                    const float speed_scale = rem < slow_radius ? Math::clampf(rem / slow_radius, 0.25f, 1.0f) : 1.0f;
                    desired_vel = (to_wp / wp_dist) * (agent.max_speed * speed_scale);
                }

                // Local crowd avoidance (reciprocal separation + lateral slide to avoid head-on deadlock)
                if (agent.avoidance_enabled)
                {
                    Math::Vec3 avoid(0.0f);
                    for (const AgentSnapshot &other : snapshots)
                    {
                        if (other.entity == e) continue;
                        Math::Vec3 diff(tc->position.x - other.pos.x, 0.0f, tc->position.z - other.pos.z);
                        const float d = std::hypot(diff.x, diff.z);
                        const float min_sep = agent.avoidance_radius + other.radius;
                        if (d < min_sep && d > 1e-4f)
                        {
                            const float pen = (min_sep - d) / min_sep;
                            const Math::Vec3 n = diff / d;
                            // Slight right-hand tangential bias cleanly breaks head-on symmetry
                            const Math::Vec3 tangent(-n.z, 0.0f, n.x);
                            avoid += (n * 1.15f + tangent * 0.45f) * (pen * agent.max_speed * agent.avoidance_weight);
                        }
                    }
                    desired_vel += avoid;
                    const float vlen = std::hypot(desired_vel.x, desired_vel.z);
                    if (vlen > agent.max_speed)
                        desired_vel = desired_vel * (agent.max_speed / vlen);
                }

                const float blend = Math::saturate(agent.acceleration * dt);
                agent.velocity = agent.velocity + (desired_vel - agent.velocity) * blend;
                agent.velocity.y = 0.0f;

                Math::Vec3 next_pos = tc->position + agent.velocity * dt;
                if (!mesh->isWalkableWorld(next_pos))
                {
                    // Slide along X or Z independently so avoidance never shoves agents into walls.
                    const Math::Vec3 try_x(next_pos.x, tc->position.y, tc->position.z);
                    const Math::Vec3 try_z(tc->position.x, tc->position.y, next_pos.z);
                    if (mesh->isWalkableWorld(try_x)) next_pos = try_x;
                    else if (mesh->isWalkableWorld(try_z)) next_pos = try_z;
                    else
                    {
                        Math::Vec3 snap = tc->position;
                        if (mesh->findNearestWalkable(next_pos, snap, 2))
                            next_pos = tc->position + (snap - tc->position) * Math::saturate(dt * 8.0f);
                        else
                            next_pos = tc->position;
                    }
                }
                // Snap height Y smoothly to NavMesh ground height
                int32_t gx = 0, gz = 0;
                if (mesh->worldToGrid(next_pos, gx, gz))
                {
                    const float ground_y = mesh->gridToWorld(gx, gz).y;
                    next_pos.y = ground_y;
                }
                tc->position = next_pos;

                const float cur_speed = std::hypot(agent.velocity.x, agent.velocity.z);
                if (cur_speed > 0.08f)
                {
                    const float target_yaw = std::atan2(agent.velocity.x, agent.velocity.z);
                    const float cur_yaw = extractYaw(tc->rotation);
                    const float max_step = Math::toRadians(std::max(30.0f, agent.angular_speed)) * dt;
                    const float delta = Math::clampf(shortestAngleDelta(cur_yaw, target_yaw), -max_step, max_step);
                    tc->rotation = Math::Quat::fromAxisAngle(Math::Vec3(0.0f, 1.0f, 0.0f), cur_yaw + delta);
                }
                tc->local_dirty = true;

                if (agent.sync_animation_speed)
                {
                    if (auto *at = world.getComponent<ECS::AnimationTreeComponent>(e))
                    {
                        const float norm_spd = Math::saturate(cur_speed / std::max(0.1f, agent.max_speed));
                        at->tree.setParameter("speed", norm_spd);
                    }
                }
            });
        }

        void NavigationSystem::drawDebugOverlay(ECS::World &world)
        {
            if (!render_) return;
            bool drew_mesh = false;
            world.each<ECS::NavMeshVolumeComponent>([&](ECS::Entity, ECS::NavMeshVolumeComponent &vol) {
                if (!vol.enabled || !vol.debug_draw || !vol.nav_mesh || !vol.nav_mesh->valid()) return;
                vol.nav_mesh->debugDraw(*render_, true, true);
                drew_mesh = true;
            });
            (void)drew_mesh;

            const Math::Color path_col(0.32f, 0.98f, 0.54f, 0.95f);
            const Math::Color partial_col(0.98f, 0.72f, 0.24f, 0.95f);
            const Math::Color target_col(1.0f, 0.88f, 0.28f, 0.98f);
            const Math::Color vel_col(0.28f, 0.86f, 1.0f, 0.95f);

            world.each<ECS::NavAgentComponent>([&](ECS::Entity e, ECS::NavAgentComponent &agent) {
                if (!agent.enabled || !agent.debug_draw) return;
                const auto *tc = world.getComponent<ECS::TransformComponent>(e);
                if (!tc) return;
                const float lift = 0.14f;
                const Math::Vec3 pos = tc->position + Math::Vec3(0.0f, lift, 0.0f);

                if (!agent.path.empty() && agent.path_index < agent.path.size())
                {
                    const Math::Color col = agent.path_status == ECS::NavPathStatus::Partial ? partial_col : path_col;
                    Math::Vec3 prev = pos;
                    for (size_t i = agent.path_index; i < agent.path.size(); ++i)
                    {
                        const Math::Vec3 next = agent.path[i] + Math::Vec3(0.0f, lift, 0.0f);
                        render_->drawLine(prev, next, col);
                        prev = next;
                    }
                }
                if (agent.has_target)
                {
                    const Math::Vec3 t = agent.target + Math::Vec3(0.0f, lift + 0.05f, 0.0f);
                    const float s = 0.22f;
                    render_->drawLine(t + Math::Vec3(-s, 0, 0), t + Math::Vec3(s, 0, 0), target_col);
                    render_->drawLine(t + Math::Vec3(0, 0, -s), t + Math::Vec3(0, 0, s), target_col);
                    render_->drawLine(t, t + Math::Vec3(0, 0.45f, 0), target_col);
                }
                if (std::hypot(agent.velocity.x, agent.velocity.z) > 0.05f)
                {
                    render_->drawLine(pos + Math::Vec3(0, 0.15f, 0),
                                      pos + Math::Vec3(0, 0.15f, 0) + agent.velocity * 0.45f, vel_col);
                }
            });
        }
    } // namespace Navigation
} // namespace Genesis
