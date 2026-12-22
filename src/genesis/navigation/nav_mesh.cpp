/*
 * Genesis Render - 2.5D Navigation Mesh, Dynamic Obstacle Carving & A* Pathfinding (P4-3)
 */
#include "navigation/nav_mesh.hpp"

#include "animation/animation_components.hpp"
#include "animation/skeleton.hpp"
#include "ecs/components.hpp"
#include "ecs/ecs.hpp"
#include "external/json.hpp"
#include "navigation/nav_components.hpp"
#include "particles/particle_types.hpp"
#include "renderer/render_system.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>

namespace Genesis
{
    namespace Navigation
    {
        namespace
        {
            using Json = nlohmann::json;
            constexpr int32_t kMaxGridDim = 256;

            Math::Mat4 computeWorldMatrix(const ECS::World &world, ECS::Entity e)
            {
                std::vector<ECS::Entity> chain;
                ECS::Entity cur = e;
                for (int guard = 0; guard < 32 && cur.valid() && world.isAlive(cur); ++guard)
                {
                    chain.push_back(cur);
                    cur = world.parentOf(cur);
                }
                Math::Mat4 mat = Math::Mat4::identity();
                for (auto it = chain.rbegin(); it != chain.rend(); ++it)
                {
                    if (const auto *tc = world.getComponent<ECS::TransformComponent>(*it))
                    {
                        ECS::TransformComponent copy = *tc;
                        copy.refreshLocalMatrix();
                        mat = mat * copy.local_matrix;
                    }
                }
                return mat;
            }

            bool pointInTriangle2D(float px, float pz,
                                   float ax, float az, float bx, float bz, float cx, float cz,
                                   float &u, float &v, float &w)
            {
                const float v0x = bx - ax, v0z = bz - az;
                const float v1x = cx - ax, v1z = cz - az;
                const float v2x = px - ax, v2z = pz - az;
                const float denom = v0x * v1z - v1x * v0z;
                if (std::fabs(denom) < 1e-8f) return false;
                const float inv = 1.0f / denom;
                v = (v2x * v1z - v1x * v2z) * inv;
                w = (v0x * v2z - v2x * v0z) * inv;
                u = 1.0f - v - w;
                constexpr float kEps = -1e-4f;
                return u >= kEps && v >= kEps && w >= kEps;
            }

            bool shouldSkipForStaticBake(const ECS::World &world, ECS::Entity e)
            {
                if (world.hasComponent<ECS::NavAgentComponent>(e)) return true;
                if (world.hasComponent<ECS::NavObstacleComponent>(e)) return true;
                if (world.hasComponent<ECS::SkeletonComponent>(e)) return true;
                if (world.hasComponent<ECS::AnimationPlayerComponent>(e)) return true;
                if (world.hasComponent<ECS::ParticleEmitterComponent>(e)) return true;
                if (world.hasComponent<ECS::TrailRendererComponent>(e)) return true;
                if (const auto *rb = world.getComponent<ECS::RigidBodyComponent>(e))
                    if (rb->type != ECS::BodyType::Static) return true;
                return false;
            }
        } // namespace

        bool NavMesh::bakeFlat(const NavMeshBakeSettings &settings, float floor_height)
        {
            settings_ = settings;
            settings_.cell_size = std::clamp(settings_.cell_size, 0.1f, 4.0f);
            const float span_x = std::max(settings_.cell_size, settings_.bounds_max.x - settings_.bounds_min.x);
            const float span_z = std::max(settings_.cell_size, settings_.bounds_max.z - settings_.bounds_min.z);
            width_ = std::clamp((int32_t)std::ceil(span_x / settings_.cell_size), 2, kMaxGridDim);
            depth_ = std::clamp((int32_t)std::ceil(span_z / settings_.cell_size), 2, kMaxGridDim);
            origin_ = Math::Vec3(settings_.bounds_min.x, floor_height, settings_.bounds_min.z);
            cells_.assign((size_t)(width_ * depth_), NavCell{floor_height, 1, 1, 1.0f});
            last_obstacles_.clear();
            ++stats_.bake_revision;
            recomputeStats(0);
            return true;
        }

        bool NavMesh::bakeFromWorld(const ECS::World &world, const NavMeshBakeSettings &settings)
        {
            settings_ = settings;
            settings_.cell_size = std::clamp(settings_.cell_size, 0.1f, 4.0f);
            settings_.agent_radius = std::clamp(settings_.agent_radius, 0.05f, 4.0f);
            settings_.agent_height = std::clamp(settings_.agent_height, 0.2f, 8.0f);
            settings_.max_slope_degrees = std::clamp(settings_.max_slope_degrees, 5.0f, 85.0f);
            settings_.max_step_height = std::clamp(settings_.max_step_height, 0.05f, 3.0f);

            struct WorldTri
            {
                Math::Vec3 p0, p1, p2;
                bool walkable = false;
            };
            std::vector<WorldTri> tris;
            const float min_ny = std::cos(Math::toRadians(settings_.max_slope_degrees));

            Math::Vec3 auto_min(1e9f), auto_max(-1e9f);
            bool has_geo = false;

            const_cast<ECS::World &>(world).each<ECS::MeshComponent>([&](ECS::Entity e, ECS::MeshComponent &mc) {
                if (!mc.visible || !mc.model || shouldSkipForStaticBake(world, e)) return;
                const Math::Mat4 world_mat = computeWorldMatrix(world, e);
                const auto &meshes = mc.model->meshes;
                for (size_t mi = 0; mi < meshes.size(); ++mi)
                {
                    if (!mc.mesh_indices.empty() &&
                        std::find(mc.mesh_indices.begin(), mc.mesh_indices.end(), (int32_t)mi) == mc.mesh_indices.end())
                        continue;
                    const MeshData &md = meshes[mi];
                    if (md.vertices.empty()) continue;
                    const size_t tri_count = md.indices.empty() ? (md.vertices.size() / 3) : (md.indices.size() / 3);
                    for (size_t ti = 0; ti < tri_count; ++ti)
                    {
                        const uint32_t i0 = md.indices.empty() ? (uint32_t)(ti * 3 + 0) : md.indices[ti * 3 + 0];
                        const uint32_t i1 = md.indices.empty() ? (uint32_t)(ti * 3 + 1) : md.indices[ti * 3 + 1];
                        const uint32_t i2 = md.indices.empty() ? (uint32_t)(ti * 3 + 2) : md.indices[ti * 3 + 2];
                        if (i0 >= md.vertices.size() || i1 >= md.vertices.size() || i2 >= md.vertices.size()) continue;
                        const Math::Vec3 a(md.vertices[i0].position[0], md.vertices[i0].position[1], md.vertices[i0].position[2]);
                        const Math::Vec3 b(md.vertices[i1].position[0], md.vertices[i1].position[1], md.vertices[i1].position[2]);
                        const Math::Vec3 c(md.vertices[i2].position[0], md.vertices[i2].position[1], md.vertices[i2].position[2]);
                        const Math::Vec3 wa = world_mat.transformPoint(a);
                        const Math::Vec3 wb = world_mat.transformPoint(b);
                        const Math::Vec3 wc = world_mat.transformPoint(c);
                        const Math::Vec3 cross_v = Math::cross(wb - wa, wc - wa);
                        const float area2 = Math::length(cross_v);
                        if (area2 < 1e-6f) continue;
                        const Math::Vec3 n = cross_v / area2;
                        // Support double-sided flat planes too (normal +/- Y)
                        const bool is_walk = (n.y >= min_ny) || (mc.source_kind == "plane" && std::fabs(n.y) >= min_ny);
                        tris.push_back({wa, wb, wc, is_walk});
                        for (const Math::Vec3 &p : {wa, wb, wc})
                        {
                            auto_min.x = std::min(auto_min.x, p.x); auto_min.y = std::min(auto_min.y, p.y); auto_min.z = std::min(auto_min.z, p.z);
                            auto_max.x = std::max(auto_max.x, p.x); auto_max.y = std::max(auto_max.y, p.y); auto_max.z = std::max(auto_max.z, p.z);
                        }
                        has_geo = true;
                    }
                }
            });

            if (!has_geo)
                return bakeFlat(settings_, 0.0f);

            Math::Vec3 bmin = settings_.bounds_min;
            Math::Vec3 bmax = settings_.bounds_max;
            if (settings_.auto_bounds)
            {
                bmin = Math::Vec3(std::max(bmin.x, auto_min.x), auto_min.y - 1.0f, std::max(bmin.z, auto_min.z));
                bmax = Math::Vec3(std::min(bmax.x, auto_max.x), auto_max.y + 2.0f, std::min(bmax.z, auto_max.z));
                if (bmax.x - bmin.x < settings_.cell_size * 2.0f) { bmin.x = auto_min.x; bmax.x = auto_max.x; }
                if (bmax.z - bmin.z < settings_.cell_size * 2.0f) { bmin.z = auto_min.z; bmax.z = auto_max.z; }
            }

            const float span_x = std::max(settings_.cell_size * 2.0f, bmax.x - bmin.x);
            const float span_z = std::max(settings_.cell_size * 2.0f, bmax.z - bmin.z);
            float cs = settings_.cell_size;
            if (span_x / cs > kMaxGridDim || span_z / cs > kMaxGridDim)
                cs = std::max(span_x, span_z) / (float)kMaxGridDim;
            settings_.cell_size = cs;
            width_ = std::clamp((int32_t)std::ceil(span_x / cs), 2, kMaxGridDim);
            depth_ = std::clamp((int32_t)std::ceil(span_z / cs), 2, kMaxGridDim);
            origin_ = Math::Vec3(bmin.x, bmin.y, bmin.z);

            const size_t total = (size_t)(width_ * depth_);
            cells_.assign(total, NavCell{0.0f, 0, 0, 1.0f});
            std::vector<float> min_walk_y(total, 1e9f);
            std::vector<float> max_walk_y(total, -1e9f);
            std::vector<uint8_t> has_walk(total, 0);
            std::vector<uint8_t> blocked(total, 0);

            // Pass 1: rasterize walkable surfaces (taking lowest ground floor first, allowing steps <= max_step_height)
            for (const WorldTri &t : tris)
            {
                if (!t.walkable) continue;
                const float tmin_x = std::min({t.p0.x, t.p1.x, t.p2.x});
                const float tmax_x = std::max({t.p0.x, t.p1.x, t.p2.x});
                const float tmin_z = std::min({t.p0.z, t.p1.z, t.p2.z});
                const float tmax_z = std::max({t.p0.z, t.p1.z, t.p2.z});
                const int32_t x0 = std::max(0, (int32_t)std::floor((tmin_x - origin_.x) / cs));
                const int32_t x1 = std::min(width_ - 1, (int32_t)std::floor((tmax_x - origin_.x) / cs));
                const int32_t z0 = std::max(0, (int32_t)std::floor((tmin_z - origin_.z) / cs));
                const int32_t z1 = std::min(depth_ - 1, (int32_t)std::floor((tmax_z - origin_.z) / cs));
                for (int32_t gz = z0; gz <= z1; ++gz)
                {
                    const float cz = origin_.z + ((float)gz + 0.5f) * cs;
                    for (int32_t gx = x0; gx <= x1; ++gx)
                    {
                        const float cx = origin_.x + ((float)gx + 0.5f) * cs;
                        float u, v, w;
                        if (!pointInTriangle2D(cx, cz, t.p0.x, t.p0.z, t.p1.x, t.p1.z, t.p2.x, t.p2.z, u, v, w))
                            continue;
                        const float y = u * t.p0.y + v * t.p1.y + w * t.p2.y;
                        if (y < bmin.y || y > bmax.y) continue;
                        const int32_t idx = cellIndex(gx, gz);
                        if (!has_walk[(size_t)idx])
                        {
                            has_walk[(size_t)idx] = 1;
                            min_walk_y[(size_t)idx] = y;
                            max_walk_y[(size_t)idx] = y;
                            cells_[(size_t)idx].height = y;
                        }
                        else
                        {
                            // A higher surface above an existing walkable floor:
                            // if within agent_height -> solid obstacle top (wall/crate), mark blocked!
                            if (y > min_walk_y[(size_t)idx] + settings_.max_step_height &&
                                y < min_walk_y[(size_t)idx] + settings_.agent_height + 1.0f)
                            {
                                blocked[(size_t)idx] = 1;
                            }
                            else if (y > cells_[(size_t)idx].height &&
                                     y <= min_walk_y[(size_t)idx] + settings_.max_step_height)
                            {
                                cells_[(size_t)idx].height = y;
                            }
                            min_walk_y[(size_t)idx] = std::min(min_walk_y[(size_t)idx], y);
                            max_walk_y[(size_t)idx] = std::max(max_walk_y[(size_t)idx], y);
                        }
                    }
                }
            }

            // Pass 2: rasterize steep/wall triangles that intersect agent clearance height
            for (const WorldTri &t : tris)
            {
                if (t.walkable) continue;
                const float tmin_x = std::min({t.p0.x, t.p1.x, t.p2.x});
                const float tmax_x = std::max({t.p0.x, t.p1.x, t.p2.x});
                const float tmin_y = std::min({t.p0.y, t.p1.y, t.p2.y});
                const float tmax_y = std::max({t.p0.y, t.p1.y, t.p2.y});
                const float tmin_z = std::min({t.p0.z, t.p1.z, t.p2.z});
                const float tmax_z = std::max({t.p0.z, t.p1.z, t.p2.z});
                const int32_t x0 = std::max(0, (int32_t)std::floor((tmin_x - origin_.x) / cs));
                const int32_t x1 = std::min(width_ - 1, (int32_t)std::floor((tmax_x - origin_.x) / cs));
                const int32_t z0 = std::max(0, (int32_t)std::floor((tmin_z - origin_.z) / cs));
                const int32_t z1 = std::min(depth_ - 1, (int32_t)std::floor((tmax_z - origin_.z) / cs));
                for (int32_t gz = z0; gz <= z1; ++gz)
                {
                    for (int32_t gx = x0; gx <= x1; ++gx)
                    {
                        const int32_t idx = cellIndex(gx, gz);
                        if (!has_walk[(size_t)idx]) continue;
                        const float fh = cells_[(size_t)idx].height;
                        if (tmax_y > fh + 0.08f && tmin_y < fh + settings_.agent_height)
                            blocked[(size_t)idx] = 1;
                    }
                }
            }

            // Pass 3: erode walkable cells within agent_radius of solid obstacles
            const int32_t erode_r = std::max(0, (int32_t)std::floor(settings_.agent_radius / cs + 0.25f));
            std::vector<uint8_t> eroded = blocked;
            if (erode_r > 0)
            {
                const float r2 = (settings_.agent_radius / cs) * (settings_.agent_radius / cs);
                for (int32_t gz = 0; gz < depth_; ++gz)
                {
                    for (int32_t gx = 0; gx < width_; ++gx)
                    {
                        if (!blocked[(size_t)cellIndex(gx, gz)]) continue;
                        for (int32_t dz = -erode_r; dz <= erode_r; ++dz)
                        {
                            const int32_t nz = gz + dz;
                            if (nz < 0 || nz >= depth_) continue;
                            for (int32_t dx = -erode_r; dx <= erode_r; ++dx)
                            {
                                const int32_t nx = gx + dx;
                                if (nx < 0 || nx >= width_) continue;
                                if ((float)(dx * dx + dz * dz) <= r2 + 0.25f)
                                    eroded[(size_t)cellIndex(nx, nz)] = 1;
                            }
                        }
                    }
                }
            }

            for (size_t i = 0; i < total; ++i)
            {
                const uint8_t ok = (has_walk[i] && !eroded[i]) ? 1 : 0;
                cells_[i].base_walkable = ok;
                cells_[i].walkable = ok;
                cells_[i].area_cost = 1.0f;
            }
            last_obstacles_.clear();
            ++stats_.bake_revision;
            recomputeStats(0);
            return true;
        }

        void NavMesh::applyDynamicObstacles(const std::vector<DynamicObstacleVolume> &obstacles)
        {
            if (!valid()) return;
            last_obstacles_ = obstacles;
            for (NavCell &c : cells_)
            {
                c.walkable = c.base_walkable;
                c.area_cost = 1.0f;
            }
            const float pad = settings_.agent_radius;
            for (const DynamicObstacleVolume &obs : obstacles)
            {
                float max_r = obs.shape == DynamicObstacleVolume::Shape::Cylinder
                    ? (obs.radius + pad)
                    : (std::hypot(obs.half_extents.x, obs.half_extents.z) + pad);
                const int32_t x0 = std::max(0, (int32_t)std::floor((obs.center.x - max_r - origin_.x) / settings_.cell_size));
                const int32_t x1 = std::min(width_ - 1, (int32_t)std::floor((obs.center.x + max_r - origin_.x) / settings_.cell_size));
                const int32_t z0 = std::max(0, (int32_t)std::floor((obs.center.z - max_r - origin_.z) / settings_.cell_size));
                const int32_t z1 = std::min(depth_ - 1, (int32_t)std::floor((obs.center.z + max_r - origin_.z) / settings_.cell_size));
                const Math::Quat inv_rot = obs.rotation.normalized().conjugate();

                for (int32_t gz = z0; gz <= z1; ++gz)
                {
                    for (int32_t gx = x0; gx <= x1; ++gx)
                    {
                        NavCell &cell = cells_[(size_t)cellIndex(gx, gz)];
                        if (!cell.base_walkable) continue;
                        const Math::Vec3 wp = gridToWorld(gx, gz);
                        const float obs_h = obs.shape == DynamicObstacleVolume::Shape::Cylinder ? (obs.height * 0.5f) : obs.half_extents.y;
                        if (obs.center.y + obs_h < cell.height + 0.05f ||
                            obs.center.y - obs_h > cell.height + settings_.agent_height)
                            continue;

                        bool hit = false;
                        if (obs.shape == DynamicObstacleVolume::Shape::Cylinder)
                        {
                            const float dx = wp.x - obs.center.x, dz = wp.z - obs.center.z;
                            const float r = obs.radius + pad;
                            hit = (dx * dx + dz * dz) <= r * r;
                        }
                        else
                        {
                            const Math::Vec3 local = inv_rot.rotate(wp - obs.center);
                            hit = std::fabs(local.x) <= (obs.half_extents.x + pad) &&
                                  std::fabs(local.z) <= (obs.half_extents.z + pad);
                        }
                        if (hit)
                        {
                            if (obs.area_cost <= 0.0f) cell.walkable = 0;
                            else cell.area_cost = std::max(cell.area_cost, obs.area_cost);
                        }
                    }
                }
            }
            recomputeStats((uint32_t)obstacles.size());
        }

        void NavMesh::recomputeStats(uint32_t active_obstacles)
        {
            stats_.width = width_;
            stats_.depth = depth_;
            stats_.active_obstacles = active_obstacles;
            uint32_t walk = 0, carved = 0;
            for (const NavCell &c : cells_)
            {
                if (c.walkable) ++walk;
                else if (c.base_walkable) ++carved;
            }
            stats_.walkable_cells = walk;
            stats_.carved_cells = carved;
        }

        bool NavMesh::worldToGrid(const Math::Vec3 &pos, int32_t &gx, int32_t &gz) const
        {
            if (!valid()) return false;
            gx = (int32_t)std::floor((pos.x - origin_.x) / settings_.cell_size);
            gz = (int32_t)std::floor((pos.z - origin_.z) / settings_.cell_size);
            return gx >= 0 && gx < width_ && gz >= 0 && gz < depth_;
        }

        Math::Vec3 NavMesh::gridToWorld(int32_t gx, int32_t gz) const
        {
            const int32_t cx = std::clamp(gx, 0, std::max(0, width_ - 1));
            const int32_t cz = std::clamp(gz, 0, std::max(0, depth_ - 1));
            const float y = valid() ? cells_[(size_t)cellIndex(cx, cz)].height : origin_.y;
            return Math::Vec3(origin_.x + ((float)cx + 0.5f) * settings_.cell_size,
                              y,
                              origin_.z + ((float)cz + 0.5f) * settings_.cell_size);
        }

        bool NavMesh::isWalkable(int32_t gx, int32_t gz) const
        {
            if (!valid() || gx < 0 || gx >= width_ || gz < 0 || gz >= depth_) return false;
            return cells_[(size_t)cellIndex(gx, gz)].walkable != 0;
        }

        bool NavMesh::isWalkableWorld(const Math::Vec3 &pos) const
        {
            int32_t gx = 0, gz = 0;
            return worldToGrid(pos, gx, gz) && isWalkable(gx, gz);
        }

        bool NavMesh::findNearestWalkable(const Math::Vec3 &pos, Math::Vec3 &out_pos, int32_t max_search_radius) const
        {
            if (!valid()) return false;
            int32_t cx = (int32_t)std::floor((pos.x - origin_.x) / settings_.cell_size);
            int32_t cz = (int32_t)std::floor((pos.z - origin_.z) / settings_.cell_size);
            cx = std::clamp(cx, 0, width_ - 1);
            cz = std::clamp(cz, 0, depth_ - 1);
            if (isWalkable(cx, cz))
            {
                out_pos = Math::Vec3(pos.x, cells_[(size_t)cellIndex(cx, cz)].height, pos.z);
                return true;
            }
            float best_d2 = std::numeric_limits<float>::infinity();
            bool found = false;
            for (int32_t r = 1; r <= max_search_radius && !found; ++r)
            {
                for (int32_t dz = -r; dz <= r; ++dz)
                {
                    for (int32_t dx = -r; dx <= r; ++dx)
                    {
                        if (std::abs(dx) != r && std::abs(dz) != r) continue;
                        const int32_t nx = cx + dx, nz = cz + dz;
                        if (!isWalkable(nx, nz)) continue;
                        const Math::Vec3 wp = gridToWorld(nx, nz);
                        const float d2 = (wp.x - pos.x) * (wp.x - pos.x) + (wp.z - pos.z) * (wp.z - pos.z);
                        if (d2 < best_d2)
                        {
                            best_d2 = d2;
                            out_pos = wp;
                            found = true;
                        }
                    }
                }
            }
            return found;
        }

        bool NavMesh::hasLineOfSight(const Math::Vec3 &a, const Math::Vec3 &b) const
        {
            if (!valid()) return false;
            const float dx = b.x - a.x, dz = b.z - a.z;
            const float dist = std::hypot(dx, dz);
            const int steps = std::max(1, (int)std::ceil(dist / (settings_.cell_size * 0.4f)));
            float prev_h = a.y;
            bool have_prev = false;
            for (int i = 0; i <= steps; ++i)
            {
                const float t = (float)i / (float)steps;
                const Math::Vec3 p(a.x + dx * t, a.y, a.z + dz * t);
                int32_t gx = 0, gz = 0;
                if (!worldToGrid(p, gx, gz) || !isWalkable(gx, gz)) return false;
                const NavCell &c = cells_[(size_t)cellIndex(gx, gz)];
                if (c.area_cost > 1.01f) return false; // keep waypoints through penalty zones accurate
                if (have_prev && std::fabs(c.height - prev_h) > settings_.max_step_height) return false;
                prev_h = c.height;
                have_prev = true;
            }
            return true;
        }

        void NavMesh::smoothPath(std::vector<Math::Vec3> &pts) const
        {
            if (pts.size() <= 2) return;
            std::vector<Math::Vec3> smoothed;
            smoothed.reserve(pts.size());
            size_t anchor = 0;
            smoothed.push_back(pts[0]);
            while (anchor + 1 < pts.size())
            {
                size_t furthest = anchor + 1;
                for (size_t cand = pts.size() - 1; cand > anchor + 1; --cand)
                {
                    if (hasLineOfSight(pts[anchor], pts[cand]))
                    {
                        furthest = cand;
                        break;
                    }
                }
                smoothed.push_back(pts[furthest]);
                anchor = furthest;
            }
            pts = std::move(smoothed);
        }

        bool NavMesh::findPath(const Math::Vec3 &start, const Math::Vec3 &goal,
                               std::vector<Math::Vec3> &out_waypoints,
                               bool *out_partial) const
        {
            out_waypoints.clear();
            if (out_partial) *out_partial = false;
            if (!valid()) return false;

            Math::Vec3 s_snap = start, g_snap = goal;
            if (!findNearestWalkable(start, s_snap, 16)) return false;
            const bool goal_walkable = findNearestWalkable(goal, g_snap, 16);
            if (!goal_walkable) return false;

            int32_t sx = 0, sz = 0, gx = 0, gz = 0;
            if (!worldToGrid(s_snap, sx, sz) || !worldToGrid(g_snap, gx, gz)) return false;
            const int32_t start_idx = cellIndex(sx, sz);
            const int32_t goal_idx = cellIndex(gx, gz);
            if (start_idx == goal_idx)
            {
                out_waypoints.push_back(g_snap);
                return true;
            }

            const size_t n = (size_t)(width_ * depth_);
            std::vector<float> g_score(n, std::numeric_limits<float>::infinity());
            std::vector<int32_t> parent(n, -1);
            std::vector<uint8_t> closed(n, 0);

            auto heuristic = [&](int32_t x, int32_t z) -> float {
                const float dx = (float)std::abs(x - gx);
                const float dz = (float)std::abs(z - gz);
                const float diag = std::min(dx, dz);
                const float straight = std::max(dx, dz) - diag;
                return (straight + 1.41421356f * diag) * settings_.cell_size;
            };

            struct OpenNode
            {
                float f;
                int32_t idx;
                bool operator>(const OpenNode &o) const { return f > o.f; }
            };
            std::priority_queue<OpenNode, std::vector<OpenNode>, std::greater<OpenNode>> open;
            g_score[(size_t)start_idx] = 0.0f;
            open.push({heuristic(sx, sz), start_idx});

            int32_t best_idx = start_idx;
            float best_h = heuristic(sx, sz);
            bool reached = false;

            static constexpr int32_t kDirs[8][2] = {
                {1, 0}, {-1, 0}, {0, 1}, {0, -1},
                {1, 1}, {1, -1}, {-1, 1}, {-1, -1}
            };

            while (!open.empty())
            {
                const int32_t cur = open.top().idx;
                open.pop();
                if (closed[(size_t)cur]) continue;
                closed[(size_t)cur] = 1;

                if (cur == goal_idx) { reached = true; best_idx = cur; break; }

                const int32_t cx = cur % width_;
                const int32_t cz = cur / width_;
                const float cur_h = cells_[(size_t)cur].height;
                const float h_goal = heuristic(cx, cz);
                if (h_goal < best_h) { best_h = h_goal; best_idx = cur; }

                for (int d = 0; d < 8; ++d)
                {
                    const int32_t dx = kDirs[d][0], dz = kDirs[d][1];
                    const int32_t nx = cx + dx, nz = cz + dz;
                    if (!isWalkable(nx, nz)) continue;
                    // Prevent diagonal corner cutting around obstacles
                    if (dx != 0 && dz != 0 && (!isWalkable(cx + dx, cz) || !isWalkable(cx, cz + dz)))
                        continue;
                    const int32_t nidx = cellIndex(nx, nz);
                    if (closed[(size_t)nidx]) continue;
                    const NavCell &nc = cells_[(size_t)nidx];
                    if (std::fabs(nc.height - cur_h) > settings_.max_step_height) continue;

                    const float step_len = (dx != 0 && dz != 0 ? 1.41421356f : 1.0f) * settings_.cell_size;
                    const float tent_g = g_score[(size_t)cur] + step_len * std::max(1.0f, nc.area_cost);
                    if (tent_g < g_score[(size_t)nidx])
                    {
                        g_score[(size_t)nidx] = tent_g;
                        parent[(size_t)nidx] = cur;
                        open.push({tent_g + heuristic(nx, nz), nidx});
                    }
                }
            }

            if (!reached && best_idx == start_idx) return false;
            if (!reached && out_partial) *out_partial = true;

            std::vector<Math::Vec3> raw;
            for (int32_t cur = best_idx; cur >= 0; cur = parent[(size_t)cur])
                raw.push_back(gridToWorld(cur % width_, cur / width_));
            std::reverse(raw.begin(), raw.end());
            if (!raw.empty()) raw.front() = s_snap;
            if (reached && !raw.empty()) raw.back() = g_snap;

            smoothPath(raw);
            out_waypoints = std::move(raw);
            return !out_waypoints.empty();
        }

        void NavMesh::debugDraw(Render::RenderSystem &render, bool draw_cells, bool draw_obstacles) const
        {
            if (!valid()) return;
            const float cs = settings_.cell_size;
            const float lift = 0.045f;

            if (draw_cells)
            {
                const Math::Color border_col(0.18f, 0.85f, 0.96f, 0.92f);
                const Math::Color grid_col(0.14f, 0.56f, 0.72f, 0.35f);
                const Math::Color cost_col(0.96f, 0.74f, 0.20f, 0.80f);
                for (int32_t gz = 0; gz < depth_; ++gz)
                {
                    for (int32_t gx = 0; gx < width_; ++gx)
                    {
                        const NavCell &c = cells_[(size_t)cellIndex(gx, gz)];
                        if (!c.walkable) continue;
                        const float x0 = origin_.x + (float)gx * cs;
                        const float x1 = x0 + cs;
                        const float z0 = origin_.z + (float)gz * cs;
                        const float z1 = z0 + cs;
                        const float y = c.height + lift;
                        const Math::Vec3 p00(x0, y, z0), p10(x1, y, z0), p11(x1, y, z1), p01(x0, y, z1);

                        if (!isWalkable(gx, gz - 1)) render.drawLine(p00, p10, border_col);
                        if (!isWalkable(gx + 1, gz)) render.drawLine(p10, p11, border_col);
                        if (!isWalkable(gx, gz + 1)) render.drawLine(p11, p01, border_col);
                        if (!isWalkable(gx - 1, gz)) render.drawLine(p01, p00, border_col);

                        if (c.area_cost > 1.05f)
                            render.drawLine(p00, p11, cost_col);
                        else if ((gx % 2 == 0) && (gz % 2 == 0))
                        {
                            if (isWalkable(gx + 1, gz)) render.drawLine(p10, p11, grid_col);
                            if (isWalkable(gx, gz + 1)) render.drawLine(p01, p11, grid_col);
                        }
                    }
                }
            }

            if (draw_obstacles)
            {
                const Math::Color obs_col(1.0f, 0.36f, 0.24f, 0.95f);
                for (const DynamicObstacleVolume &obs : last_obstacles_)
                {
                    if (obs.shape == DynamicObstacleVolume::Shape::Cylinder)
                    {
                        const float r = obs.radius + settings_.agent_radius;
                        const float y0 = obs.center.y - obs.height * 0.5f + lift;
                        const float y1 = obs.center.y + obs.height * 0.5f;
                        constexpr int kSegs = 12;
                        for (int i = 0; i < kSegs; ++i)
                        {
                            const float a0 = (float)i / kSegs * 6.2831853f;
                            const float a1 = (float)(i + 1) / kSegs * 6.2831853f;
                            const Math::Vec3 b0(obs.center.x + std::cos(a0) * r, y0, obs.center.z + std::sin(a0) * r);
                            const Math::Vec3 b1(obs.center.x + std::cos(a1) * r, y0, obs.center.z + std::sin(a1) * r);
                            const Math::Vec3 t0(b0.x, y1, b0.z), t1(b1.x, y1, b1.z);
                            render.drawLine(b0, b1, obs_col);
                            render.drawLine(t0, t1, obs_col);
                            if (i % 3 == 0) render.drawLine(b0, t0, obs_col);
                        }
                    }
                    else
                    {
                        const Math::Vec3 he = obs.half_extents + Math::Vec3(settings_.agent_radius, 0.0f, settings_.agent_radius);
                        Math::Vec3 c[8];
                        for (int i = 0; i < 8; ++i)
                        {
                            const Math::Vec3 local((i & 1) ? he.x : -he.x,
                                                   (i & 2) ? he.y : -he.y,
                                                   (i & 4) ? he.z : -he.z);
                            c[i] = obs.center + obs.rotation.rotate(local);
                        }
                        static constexpr int kEdges[12][2] = {
                            {0,1},{1,5},{5,4},{4,0},
                            {2,3},{3,7},{7,6},{6,2},
                            {0,2},{1,3},{4,6},{5,7}
                        };
                        for (const auto &e : kEdges) render.drawLine(c[e[0]], c[e[1]], obs_col);
                    }
                }
            }
        }

        std::string NavMesh::toJson(int indent) const
        {
            Json j = {
                {"version", 1},
                {"kind", "Genesis.NavMesh"},
                {"cell_size", settings_.cell_size},
                {"agent_radius", settings_.agent_radius},
                {"agent_height", settings_.agent_height},
                {"max_slope_degrees", settings_.max_slope_degrees},
                {"max_step_height", settings_.max_step_height},
                {"origin", {origin_.x, origin_.y, origin_.z}},
                {"width", width_},
                {"depth", depth_},
                {"walkable", Json::array()},
                {"heights", Json::array()},
            };
            for (const NavCell &c : cells_)
            {
                j["walkable"].push_back((int)c.base_walkable);
                j["heights"].push_back(std::round(c.height * 1000.0f) * 0.001f);
            }
            return j.dump(indent);
        }

        bool NavMesh::fromJson(const std::string &text, std::string *error)
        {
            try
            {
                const Json j = Json::parse(text);
                if (j.value("version", 0) != 1 || j.value("kind", "") != "Genesis.NavMesh")
                    throw std::runtime_error("expected Genesis.NavMesh version 1");
                const int32_t w = j.at("width").get<int32_t>();
                const int32_t d = j.at("depth").get<int32_t>();
                if (w < 2 || w > kMaxGridDim || d < 2 || d > kMaxGridDim)
                    throw std::runtime_error("invalid NavMesh dimensions");
                const auto &walk = j.at("walkable");
                const auto &hts = j.at("heights");
                const size_t total = (size_t)(w * d);
                if (!walk.is_array() || !hts.is_array() || walk.size() != total || hts.size() != total)
                    throw std::runtime_error("NavMesh cell array length mismatch");

                settings_.cell_size = j.value("cell_size", 0.45f);
                settings_.agent_radius = j.value("agent_radius", 0.35f);
                settings_.agent_height = j.value("agent_height", 1.8f);
                settings_.max_slope_degrees = j.value("max_slope_degrees", 45.0f);
                settings_.max_step_height = j.value("max_step_height", 0.45f);
                const auto &orig = j.at("origin");
                origin_ = Math::Vec3(orig[0].get<float>(), orig[1].get<float>(), orig[2].get<float>());
                width_ = w;
                depth_ = d;
                cells_.resize(total);
                for (size_t i = 0; i < total; ++i)
                {
                    const uint8_t bw = walk[i].get<int>() != 0 ? 1 : 0;
                    cells_[i] = NavCell{hts[i].get<float>(), bw, bw, 1.0f};
                }
                last_obstacles_.clear();
                ++stats_.bake_revision;
                recomputeStats(0);
                return true;
            }
            catch (const std::exception &ex)
            {
                if (error) *error = ex.what();
                return false;
            }
        }
    } // namespace Navigation
} // namespace Genesis
