#include "particles/particle_system.hpp"

#include "ecs/components.hpp"
#include "external/json.hpp"
#include "physics/physics.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <functional>
#include <limits>
#include <unordered_set>

namespace Genesis
{
    namespace Particles
    {
        namespace
        {
            float random01(ECS::ParticleEmitterComponent &e)
            {
                // xorshift64*: stable on every host and independent of libc rand.
                uint64_t x = e.rng_state ? e.rng_state : 0x9E3779B97F4A7C15ull;
                x ^= x >> 12;
                x ^= x << 25;
                x ^= x >> 27;
                e.rng_state = x;
                const uint64_t value = x * 0x2545F4914F6CDD1Dull;
                return (float)((value >> 40) * (1.0 / 16777216.0));
            }

            Math::Vec3 randomUnit(ECS::ParticleEmitterComponent &e)
            {
                const float z = random01(e) * 2.0f - 1.0f;
                const float angle = random01(e) * Math::TWO_PI;
                const float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
                return Math::Vec3(r * std::cos(angle), z, r * std::sin(angle));
            }

            Math::Vec3 coneDirection(ECS::ParticleEmitterComponent &e, const Math::Vec3 &forward, float degrees)
            {
                const Math::Vec3 f = Math::normalize(forward);
                const Math::Vec3 reference = std::fabs(f.y) < 0.95f ? Math::Vec3(0, 1, 0) : Math::Vec3(1, 0, 0);
                const Math::Vec3 u = Math::normalize(Math::cross(f, reference));
                const Math::Vec3 v = Math::cross(f, u);
                const float cos_limit = std::cos(Math::toRadians(Math::clampf(degrees * 0.5f, 0.0f, 179.0f)));
                const float z = Math::lerpf(cos_limit, 1.0f, random01(e));
                const float radial = std::sqrt(std::max(0.0f, 1.0f - z * z));
                const float angle = random01(e) * Math::TWO_PI;
                return Math::normalize(f * z + u * (radial * std::cos(angle)) + v * (radial * std::sin(angle)));
            }

            bool finite3(const Math::Vec3 &v)
            {
                return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
            }

            std::string lowerAscii(std::string s)
            {
                for (char &c : s) c = (char)std::tolower((unsigned char)c);
                return s;
            }

            Math::Color evalGradient(const std::vector<ECS::ParticleGradientStop> &stops, float t,
                                     const Math::Color &fallback)
            {
                if (stops.empty()) return fallback;
                t = Math::saturate(t);
                if (t <= stops.front().time) return stops.front().color;
                for (size_t i = 1; i < stops.size(); ++i)
                {
                    if (t > stops[i].time) continue;
                    const auto &a = stops[i - 1];
                    const auto &b = stops[i];
                    const float span = std::max(1e-6f, b.time - a.time);
                    const float f = Math::saturate((t - a.time) / span);
                    return Math::Color(Math::lerpf(a.color.r, b.color.r, f), Math::lerpf(a.color.g, b.color.g, f),
                                       Math::lerpf(a.color.b, b.color.b, f), Math::lerpf(a.color.a, b.color.a, f));
                }
                return stops.back().color;
            }

            float evalCurve(const std::vector<ECS::ParticleSizeStop> &stops, float t, float fallback)
            {
                if (stops.empty()) return fallback;
                t = Math::saturate(t);
                if (t <= stops.front().time) return stops.front().size;
                for (size_t i = 1; i < stops.size(); ++i)
                {
                    if (t > stops[i].time) continue;
                    const auto &a = stops[i - 1];
                    const auto &b = stops[i];
                    return Math::lerpf(a.size, b.size, Math::saturate((t - a.time) / std::max(1e-6f, b.time - a.time)));
                }
                return stops.back().size;
            }

            void sortGradient(std::vector<ECS::ParticleGradientStop> &stops)
            {
                std::stable_sort(stops.begin(), stops.end(),
                                 [](const auto &a, const auto &b) { return a.time < b.time; });
            }

            void sortCurve(std::vector<ECS::ParticleSizeStop> &stops)
            {
                std::stable_sort(stops.begin(), stops.end(),
                                 [](const auto &a, const auto &b) { return a.time < b.time; });
            }

            void pruneBirths(ECS::ParticleStream &g)
            {
                const auto step = uint32_t(g.steps.size());
                g.births.erase(std::remove_if(g.births.begin(), g.births.end(), [step](const auto &b) {
                    return b.first_step + b.life_steps <= step;
                }), g.births.end());
            }

            // Timeline scrubbing may run hundreds of updates between renders.
            // Once no previous GPU particle survives, only the forces since
            // the oldest pending birth can influence the next frame.
            bool trimHistory(ECS::ParticleEmitterComponent &e)
            {
                auto &g = e.gpu;
                pruneBirths(g);
                if (g.births.size() != e.alive_count) return false;
                const uint32_t skip = g.births.empty() ? uint32_t(g.steps.size()) : g.births.front().first_step;
                if (g.steps.size() - skip > 256) return false;
                g.discard_previous = true;
                g.steps.erase(g.steps.begin(), g.steps.begin() + skip);
                for (auto &b : g.births) b.first_step -= skip;
                return true;
            }

            void ensureTrailBuffers(ECS::ParticleEmitterComponent &e)
            {
                const uint32_t cap = std::max(1u, e.capacity);
                if (!e.trail_enabled)
                {
                    if (e.trail_stride != 0 || !e.trail_samples.empty() || !e.trail_counts.empty())
                    {
                        e.trail_samples.clear();
                        e.trail_counts.clear();
                        e.trail_stride = 0;
                    }
                    return;
                }
                const uint32_t stride = std::clamp(e.trail_segments, 2u, 32u);
                if (e.trail_stride != stride || e.trail_counts.size() != cap ||
                    e.trail_samples.size() != (size_t)cap * stride)
                {
                    e.trail_stride = stride;
                    e.trail_counts.assign(cap, 0u);
                    e.trail_samples.assign((size_t)cap * stride, ECS::ParticleTrailSample{});
                }
            }

            void initParticleTrail(ECS::ParticleEmitterComponent &e, uint32_t index, const ECS::Particle &p)
            {
                if (e.trail_stride == 0 || index >= e.trail_counts.size()) return;
                e.trail_counts[index] = 1u;
                e.trail_samples[(size_t)index * e.trail_stride] = {p.position, 0.0f, p.size, p.color};
            }

            void updateParticleTrail(ECS::ParticleEmitterComponent &e, uint32_t index, const ECS::Particle &p, float dt)
            {
                if (e.trail_stride == 0 || index >= e.trail_counts.size()) return;
                const uint32_t stride = e.trail_stride;
                ECS::ParticleTrailSample *ring = e.trail_samples.data() + (size_t)index * stride;
                uint32_t &count = e.trail_counts[index];
                const float max_age = std::max(0.01f, e.trail_lifetime);
                for (uint32_t k = 0; k < count; ++k) ring[k].age += dt;
                while (count > 1 && ring[count - 1].age >= max_age) --count;
                const float min_d = std::max(1e-4f, e.trail_min_distance);
                if (count == 0)
                {
                    ring[0] = {p.position, 0.0f, p.size, p.color};
                    count = 1u;
                }
                else if (Math::length(p.position - ring[0].position) >= min_d)
                {
                    const uint32_t new_count = std::min(count + 1u, stride);
                    for (uint32_t k = new_count - 1; k > 0; --k) ring[k] = ring[k - 1];
                    ring[0] = {p.position, 0.0f, p.size, p.color};
                    count = new_count;
                }
            }

            void swapParticleTrails(ECS::ParticleEmitterComponent &e, uint32_t a, uint32_t b)
            {
                if (e.trail_stride == 0 || a >= e.trail_counts.size() || b >= e.trail_counts.size()) return;
                const uint32_t stride = e.trail_stride;
                std::swap(e.trail_counts[a], e.trail_counts[b]);
                ECS::ParticleTrailSample *ra = e.trail_samples.data() + (size_t)a * stride;
                ECS::ParticleTrailSample *rb = e.trail_samples.data() + (size_t)b * stride;
                for (uint32_t k = 0; k < stride; ++k) std::swap(ra[k], rb[k]);
            }

            std::vector<ECS::Entity> collectSubtree(const ECS::World &world, ECS::Entity root)
            {
                std::vector<ECS::Entity> result;
                if (!root.valid() || !world.isAlive(root)) return result;
                std::unordered_set<ECS::EntityId> seen;
                result.push_back(root);
                seen.insert(root.id);
                for (size_t cursor = 0; cursor < result.size(); ++cursor)
                {
                    for (ECS::Entity cand : world.childrenOf(result[cursor]))
                    {
                        if (seen.insert(cand.id).second)
                            result.push_back(cand);
                    }
                }
                return result;
            }
        }

        Math::Color ParticleSystem::evaluateColor(const ECS::ParticleEmitterComponent &emitter, float t)
        {
            return evalGradient(emitter.color_gradient, t, Math::Color::white());
        }

        float ParticleSystem::evaluateSize(const ECS::ParticleEmitterComponent &emitter, float t)
        {
            return std::max(0.0f, emitter.base_size * evalCurve(emitter.size_curve, t, 1.0f));
        }

        float ParticleSystem::evaluateVelocity(const ECS::ParticleEmitterComponent &emitter, float t)
        {
            return std::max(0.0f, evalCurve(emitter.velocity_curve, t, 1.0f));
        }

        Math::Color ParticleSystem::evaluateTrailColor(const ECS::TrailRendererComponent &trail, float t)
        {
            if (trail.color_gradient.empty())
                return Math::Color(1.0f, 1.0f, 1.0f, Math::saturate(1.0f - t));
            return evalGradient(trail.color_gradient, t, Math::Color::white());
        }

        float ParticleSystem::evaluateTrailWidth(const ECS::TrailRendererComponent &trail, float t)
        {
            t = Math::saturate(t);
            if (!trail.width_curve.empty())
                return std::max(0.0f, trail.width_start * evalCurve(trail.width_curve, t, 1.0f));
            return std::max(0.0f, Math::lerpf(trail.width_start, trail.width_end, t));
        }

        const char *ParticleSystem::gpuFallbackReason(const ECS::ParticleEmitterComponent &e, bool supports_compute)
        {
            if (!supports_compute) return "Compute shaders unavailable on this device";
            if (e.gpu_failed) return "GPU resources unavailable or simulation backlog exceeded. Restart to retry";
            if (e.collision_enabled) return "Physics collisions require CPU simulation";
            if (!e.sub_emitters.empty()) return "Sub-emitter events require CPU simulation";
            if (e.trail_enabled) return "Particle trails require CPU history";
            if (e.local_coords) return "Local space requires CPU simulation";
            if (!e.additive && e.blend_mode != ECS::BlendMode::Additive) return "Alpha blend requires per-particle depth sorting";
            if (e.render_mode != ECS::ParticleRenderMode::Billboard && e.render_mode != ECS::ParticleRenderMode::Mesh)
                return "Select Camera Billboard or Mesh for GPU simulation";
            if (e.render_mode != ECS::ParticleRenderMode::Mesh && (e.sheet_columns > 1 || e.sheet_rows > 1))
                return "Sprite sheets require CPU simulation";
            if (e.color_gradient.size() > 8 || e.size_curve.size() > 8 || e.velocity_curve.size() > 8)
                return "GPU curves support up to eight stops each";
            if (!e.capacity || e.capacity > 131072) return "GPU capacity is 1 to 131072 particles per emitter";
            const float fps = Math::clampf(e.fixed_fps, 1.0f, 240.0f);
            if (e.prewarm * fps > 180.0f) return "GPU prewarm supports up to 180 fixed steps";
            if (!std::isfinite(e.lifetime_min) || !std::isfinite(e.lifetime_max) ||
                std::max(e.lifetime_min, e.lifetime_max) * fps > 10000000.0f)
                return "Particle lifetime exceeds the GPU step range";
            return nullptr;
        }

        bool ParticleSystem::initialize(Physics::PhysicsSystem *physics, bool supports_compute)
        {
            supports_compute_ = supports_compute;
            physics_ = physics;
            pending_sub_spawns_.clear();
            return true;
        }

        void ParticleSystem::shutdown()
        {
            pending_sub_spawns_.clear();
            world_ = nullptr;
            physics_ = nullptr;
        }

        void ParticleSystem::resetRuntime(ECS::ParticleEmitterComponent &e, const Math::Mat4 &transform)
        {
            e.gpu = {};
            if (e.gpu_simulation && !gpuFallbackReason(e))
            {
                static std::atomic<uint64_t> serial{1};
                e.gpu.id = serial.fetch_add(1, std::memory_order_relaxed);
                e.gpu.capacity = e.capacity;
                e.gpu.fps = e.fixed_fps;
                std::vector<ECS::Particle>().swap(e.particles);
            }
            else e.particles.assign(std::max(1u, e.capacity), ECS::Particle{});
            e.trail_stride = 0;
            e.trail_samples.clear();
            e.trail_counts.clear();
            ensureTrailBuffers(e);
            e.alive_count = 0;
            e.emitted = e.sub_emitted = e.collisions = e.expired = e.dropped = e.fixed_steps = 0;
            e.emission_accumulator = e.time_accumulator = e.simulation_time = e.cycle_time = 0.0;
            e.rng_state = e.seed ? e.seed : 1;
            e.next_particle_id = 0;
            e.one_shot_fired = false;
            e.duration_completed = false;
            e.prewarm_remaining = e.prewarm;
            e.emitter_transform = transform;
            e.burst_states.assign(e.bursts.size(), ECS::ParticleBurstState{});
            for (size_t i = 0; i < e.bursts.size(); ++i)
                e.burst_states[i].next_time = std::max(0.0f, e.bursts[i].time);
            e.initialized = true;
        }

        void ParticleSystem::prepare(ECS::World &world, ECS::Entity entity, ECS::ParticleEmitterComponent &e,
                                     const Math::Mat4 &transform, bool allow_prewarm)
        {
            if (!e.gpu_simulation) e.gpu_failed = false;
            const bool gpu = e.gpu_simulation && !gpuFallbackReason(e);
            if (!e.initialized || gpu != (e.gpu.id != 0) ||
                (gpu ? (e.gpu.capacity != e.capacity || e.gpu.fps != e.fixed_fps)
                     : e.particles.size() != std::max(1u, e.capacity)))
                resetRuntime(e, transform);
            else ensureTrailBuffers(e);
            if (!allow_prewarm || e.prewarm_remaining <= 0.0f) return;
            const float seconds = std::min(e.prewarm_remaining, 60.0f);
            e.prewarm_remaining = 0.0f;
            const float step_dt = 1.0f / Math::clampf(e.fixed_fps, 1.0f, 240.0f);
            const uint32_t steps = std::min(14400u, (uint32_t)std::ceil(seconds / step_dt));
            for (uint32_t i = 0; i < steps; ++i)
            {
                step(world, entity, e, transform, transform, step_dt);
                flushSubSpawns(world);
            }
            e.time_accumulator = 0.0;
        }

        void ParticleSystem::queueSubEmitters(ECS::Entity source, ECS::ParticleEmitterComponent &e,
                                              ECS::SubEmitterTrigger trigger, const ECS::Particle &p, uint32_t depth)
        {
            if (depth >= 2u || e.sub_emitters.empty() || pending_sub_spawns_.size() >= 256u) return;
            for (const auto &se : e.sub_emitters)
            {
                if (se.trigger != trigger || se.target.empty() || se.count == 0) continue;
                const float prob = Math::saturate(se.probability);
                if (prob <= 0.0f) continue;
                if (prob < 1.0f && random01(e) > prob) continue;
                if (pending_sub_spawns_.size() >= 256u) break;
                pending_sub_spawns_.push_back({
                    source,
                    se.target,
                    p.position,
                    p.velocity * Math::clampf(se.inherit_velocity, 0.0f, 2.0f),
                    se.count,
                    depth + 1u,
                });
            }
        }

        void ParticleSystem::flushSubSpawns(ECS::World &world)
        {
            if (pending_sub_spawns_.empty()) return;
            uint32_t total_spawned = 0;
            size_t cursor = 0;
            while (cursor < pending_sub_spawns_.size() && total_spawned < 2048u)
            {
                const PendingSubSpawn req = pending_sub_spawns_[cursor++];
                if (req.depth > 2u || req.count == 0) continue;
                const ECS::Entity target = world.findEntity(req.target_name);
                if (!target.valid() || !world.isAlive(target)) continue;
                if (target == req.source && req.depth > 1u) continue;
                auto *te = world.getComponent<ECS::ParticleEmitterComponent>(target);
                if (!te || !te->enabled) continue;
                const auto *tt = world.getComponent<ECS::TransformComponent>(target);
                const Math::Mat4 tmat = tt ? tt->world_matrix : Math::Mat4::identity();
                prepare(world, target, *te, tmat, false);
                const uint32_t allowed = std::min(req.count, 2048u - total_spawned);
                const uint32_t created = spawn(target, *te, tmat, allowed, true, &req.position, &req.velocity, req.depth);
                total_spawned += created;
                if (auto *se = world.getComponent<ECS::ParticleEmitterComponent>(req.source))
                    se->sub_emitted += created;
            }
            pending_sub_spawns_.clear();
        }

        uint32_t ParticleSystem::spawn(ECS::Entity entity, ECS::ParticleEmitterComponent &e, const Math::Mat4 &transform,
                                       uint32_t requested, bool count_dropped,
                                       const Math::Vec3 *override_pos,
                                       const Math::Vec3 *inherited_velocity,
                                       uint32_t sub_depth)
        {
            uint32_t created = 0;
            const uint32_t total_frames = std::max(1u, e.sheet_columns) * std::max(1u, e.sheet_rows);
            for (; created < requested; ++created)
            {
                if (e.alive_count >= e.capacity || (!e.gpu.id && e.alive_count >= e.particles.size()))
                {
                    if (count_dropped) e.dropped += requested - created;
                    break;
                }
                Math::Vec3 local_position(0.0f);
                Math::Vec3 local_direction = e.direction;
                switch (e.shape)
                {
                case ECS::EmissionShape::Point: break;
                case ECS::EmissionShape::Sphere:
                    local_position = randomUnit(e) * (e.shape_radius * std::cbrt(random01(e)));
                    break;
                case ECS::EmissionShape::SphereSurface:
                    local_position = randomUnit(e) * e.shape_radius;
                    break;
                case ECS::EmissionShape::Box:
                    local_position = Math::Vec3((random01(e) * 2.0f - 1.0f) * e.shape_extents.x,
                                                (random01(e) * 2.0f - 1.0f) * e.shape_extents.y,
                                                (random01(e) * 2.0f - 1.0f) * e.shape_extents.z);
                    break;
                case ECS::EmissionShape::Cone:
                {
                    const float angle = random01(e) * Math::TWO_PI;
                    const float radius = e.shape_radius * std::sqrt(random01(e));
                    local_position = Math::Vec3(std::cos(angle) * radius, 0.0f, std::sin(angle) * radius);
                    local_direction = coneDirection(e, Math::Vec3(0, 1, 0), e.shape_angle);
                    break;
                }
                case ECS::EmissionShape::Ring:
                {
                    const float angle = random01(e) * Math::TWO_PI;
                    local_position = Math::Vec3(std::cos(angle) * e.shape_radius, 0.0f, std::sin(angle) * e.shape_radius);
                    break;
                }
                }
                if (e.shape != ECS::EmissionShape::Cone && e.spread > 0.0f)
                    local_direction = coneDirection(e, local_direction, e.spread);
                const float speed = Math::lerpf(std::max(0.0f, e.speed_min), std::max(0.0f, e.speed_max), random01(e));
                const Math::Vec3 world_direction = Math::normalize(transform.transformDirection(local_direction));
                const uint32_t slot = e.alive_count++;
                ECS::Particle newborn;
                ECS::Particle &p = e.gpu.id ? newborn : e.particles[slot];
                if (!e.gpu.id) p = ECS::Particle{};
                p.position = override_pos ? (*override_pos + transform.transformDirection(local_position))
                                          : transform.transformPoint(local_position);
                p.previous_position = p.position;
                p.velocity = world_direction * speed;
                if (inherited_velocity) p.velocity += *inherited_velocity;
                p.lifetime = Math::lerpf(std::max(0.001f, e.lifetime_min),
                                         std::max(std::max(0.001f, e.lifetime_min), e.lifetime_max), random01(e));
                p.age = 0.0f;
                if (!e.gpu.id)
                {
                    p.size = evaluateSize(e, 0.0f);
                    p.color = evaluateColor(e, 0.0f);
                }
                p.angular_velocity = e.angular_velocity * (random01(e) * 2.0f - 1.0f);
                if (e.start_rotation_min == 0.0f && e.start_rotation_max == 360.0f)
                    p.rotation = random01(e) * Math::TWO_PI;
                else
                    p.rotation = Math::toRadians(Math::lerpf(e.start_rotation_min, e.start_rotation_max, random01(e)));
                p.frame_offset = (e.sheet_random_start && total_frames > 1u)
                                     ? (uint32_t)std::floor(random01(e) * (float)total_frames) % total_frames
                                     : 0u;
                p.alive = true;
                p.seed = (uint32_t)e.rng_state;
                p.id = e.next_particle_id++;
                ++e.emitted;
                if (e.gpu.id)
                {
                    auto &g = e.gpu;
                    const auto first = uint32_t(g.steps.size());
                    // Reclaim pending births which died during prewarm/skipped frames.
                    if (g.births.size() >= e.capacity) pruneBirths(g);
                    const float dt = 1.f / Math::clampf(e.fixed_fps, 1.f, 240.f);
                    const uint32_t life = std::max(1u, uint32_t(std::ceil(p.lifetime / dt)));
                    g.births.push_back({{p.position.x, p.position.y, p.position.z, 0},
                                        {p.velocity.x, p.velocity.y, p.velocity.z, p.lifetime},
                                        {p.rotation, p.angular_velocity, 0, 0}, first, life, p.seed & 1023u, 0});
                    g.deadlines.push_back(e.fixed_steps + life);
                    std::push_heap(g.deadlines.begin(), g.deadlines.end(), std::greater<uint64_t>());
                    continue;
                }
                initParticleTrail(e, slot, p);
                queueSubEmitters(entity, e, ECS::SubEmitterTrigger::OnBirth, p, sub_depth);
            }
            return created;
        }

        void ParticleSystem::kill(ECS::Entity entity, ECS::ParticleEmitterComponent &e, uint32_t index,
                                  bool expired, uint32_t sub_depth)
        {
            if (index >= e.alive_count) return;
            const ECS::Particle dying = e.particles[index];
            const uint32_t last = e.alive_count - 1;
            if (index != last)
            {
                std::swap(e.particles[index], e.particles[last]);
                swapParticleTrails(e, index, last);
            }
            if (e.trail_stride > 0 && last < e.trail_counts.size()) e.trail_counts[last] = 0u;
            e.particles[last].alive = false;
            --e.alive_count;
            if (expired) ++e.expired;
            queueSubEmitters(entity, e, ECS::SubEmitterTrigger::OnDeath, dying, sub_depth);
        }

        void ParticleSystem::step(ECS::World &world, ECS::Entity entity, ECS::ParticleEmitterComponent &e,
                                  const Math::Mat4 &previous_transform, const Math::Mat4 &transform, float dt)
        {
            if (e.local_coords)
            {
                const Math::Mat4 delta = transform * previous_transform.inversed();
                for (uint32_t i = 0; i < e.alive_count; ++i)
                {
                    e.particles[i].position = delta.transformPoint(e.particles[i].position);
                    e.particles[i].previous_position = delta.transformPoint(e.particles[i].previous_position);
                    e.particles[i].velocity = delta.transformDirection(e.particles[i].velocity);
                    if (e.trail_stride > 0 && i < e.trail_counts.size())
                    {
                        ECS::ParticleTrailSample *ring = e.trail_samples.data() + (size_t)i * e.trail_stride;
                        const uint32_t cnt = e.trail_counts[i];
                        for (uint32_t k = 0; k < cnt; ++k) ring[k].position = delta.transformPoint(ring[k].position);
                    }
                }
            }

            const double delay = std::max(0.0, (double)e.start_delay);
            const bool past_delay = e.simulation_time + dt > delay + 1e-9 || delay <= 0.0;
            const double active_prev = std::max(0.0, e.simulation_time - delay);
            const double active_next = std::max(0.0, e.simulation_time + dt - delay);
            const double active_dt = active_next - active_prev;

            bool can_emit = e.emitting && past_delay && active_dt > 0.0;
            double window_start = active_prev;
            double window_end = active_next;
            if (e.duration > 0.0f && past_delay)
            {
                const double dur = std::max(0.001, (double)e.duration);
                if (e.looping)
                {
                    const uint64_t prev_cycle = (uint64_t)std::floor(e.cycle_time / dur);
                    e.cycle_time += active_dt;
                    const uint64_t cur_cycle = (uint64_t)std::floor(e.cycle_time / dur);
                    window_end = std::fmod(e.cycle_time, dur);
                    if (cur_cycle > prev_cycle)
                    {
                        e.one_shot_fired = false;
                        for (size_t i = 0; i < e.burst_states.size() && i < e.bursts.size(); ++i)
                        {
                            e.burst_states[i].cycles_completed = 0;
                            e.burst_states[i].next_time = std::max(0.0f, e.bursts[i].time);
                        }
                    }
                    window_start = std::max(0.0, window_end - active_dt);
                }
                else
                {
                    e.cycle_time += active_dt;
                    window_start = active_prev;
                    window_end = std::min(active_next, dur);
                    if (active_prev >= dur - 1e-9)
                    {
                        can_emit = false;
                        e.duration_completed = true;
                    }
                    else if (active_next >= dur - 1e-9)
                    {
                        e.duration_completed = true;
                    }
                }
            }

            if (can_emit)
            {
                if (e.one_shot && !e.one_shot_fired)
                {
                    spawn(entity, e, transform, e.capacity, true);
                    e.one_shot_fired = true;
                }
                else if (!e.one_shot)
                {
                    const double emit_dt = std::max(0.0, window_end - window_start);
                    e.emission_accumulator += std::max(0.0, (double)e.emission_rate * emit_dt);
                    const uint32_t count = (uint32_t)std::floor(e.emission_accumulator);
                    if (count)
                    {
                        e.emission_accumulator -= count;
                        spawn(entity, e, transform, count, true);
                    }
                }
                if (e.burst_states.size() != e.bursts.size())
                {
                    const size_t previous_size = e.burst_states.size();
                    e.burst_states.resize(e.bursts.size());
                    for (size_t index = previous_size; index < e.bursts.size(); ++index)
                        e.burst_states[index].next_time = window_start + std::max(0.0f, e.bursts[index].time);
                }
                for (size_t i = 0; i < e.bursts.size(); ++i)
                {
                    auto &state = e.burst_states[i];
                    const auto &burst = e.bursts[i];
                    uint32_t guard = 0;
                    while (state.next_time <= window_end + 1e-9 &&
                           (burst.cycles == 0 || state.cycles_completed < burst.cycles) && guard++ < 1024)
                    {
                        spawn(entity, e, transform, burst.count, true);
                        ++state.cycles_completed;
                        state.next_time += std::max(0.001f, burst.interval);
                    }
                }
            }

            const Math::Vec3 emitter_origin = transform.translation();
            const Math::Vec3 emitter_up = [&] {
                const Math::Vec3 y = transform.yAxis();
                return Math::lengthSquared(y) > 1e-6f ? Math::normalize(y) : Math::Vec3(0.0f, 1.0f, 0.0f);
            }();

            if (e.gpu.id)
            {
                auto &g = e.gpu;
                g.steps.push_back({{e.gravity.x, e.gravity.y, e.gravity.z, std::max(0.f, 1.f - std::max(0.f, e.damping) * dt)},
                                   {emitter_origin.x, emitter_origin.y, emitter_origin.z, e.radial_acceleration},
                                   {emitter_up.x, emitter_up.y, emitter_up.z, e.vortex_strength},
                                   {float(e.simulation_time), dt, std::max(0.f, e.turbulence), std::max(0.01f, e.turbulence_frequency)}});
                e.simulation_time += dt;
                ++e.fixed_steps;
                while (!g.deadlines.empty() && g.deadlines.front() <= e.fixed_steps)
                {
                    std::pop_heap(g.deadlines.begin(), g.deadlines.end(), std::greater<uint64_t>());
                    g.deadlines.pop_back();
                    --e.alive_count;
                    ++e.expired;
                }
                return;
            }

            uint32_t i = 0;
            while (i < e.alive_count)
            {
                ECS::Particle &p = e.particles[i];
                p.age += dt;
                if (p.age >= p.lifetime || !finite3(p.position) || !finite3(p.velocity))
                {
                    kill(entity, e, i, true);
                    continue;
                }
                p.previous_position = p.position;
                p.velocity += e.gravity * dt;
                if (e.radial_acceleration != 0.0f || e.vortex_strength != 0.0f)
                {
                    const Math::Vec3 offset = p.position - emitter_origin;
                    const float dist = Math::length(offset);
                    if (dist > 1e-4f)
                    {
                        if (e.radial_acceleration != 0.0f)
                            p.velocity += (offset / dist) * (e.radial_acceleration * dt);
                        if (e.vortex_strength != 0.0f)
                        {
                            const Math::Vec3 tangent = Math::cross(emitter_up, offset);
                            const float tlen = Math::length(tangent);
                            if (tlen > 1e-4f)
                                p.velocity += (tangent / tlen) * (e.vortex_strength * dt);
                        }
                    }
                }
                if (e.turbulence > 0.0f)
                {
                    const float freq = std::max(0.01f, e.turbulence_frequency);
                    const float phase = (float)e.simulation_time * freq + (float)(p.seed & 1023u) * 0.0061359f;
                    const Math::Vec3 q = p.position * freq;
                    const Math::Vec3 curl(
                        std::sin(q.y + phase * 1.13f) - std::cos(q.z - phase * 0.79f),
                        std::sin(q.z + phase * 0.97f) - std::cos(q.x + phase * 1.21f),
                        std::sin(q.x - phase * 0.83f) - std::cos(q.y + phase * 1.07f));
                    p.velocity += curl * (e.turbulence * 0.5f * dt);
                }
                p.velocity *= std::max(0.0f, 1.0f - std::max(0.0f, e.damping) * dt);
                const float normalized_age = Math::saturate(p.age / std::max(0.001f, p.lifetime));
                const float vel_scale = e.velocity_curve.empty() ? 1.0f : evaluateVelocity(e, normalized_age);
                Math::Vec3 proposed = p.position + p.velocity * (vel_scale * dt);
                if (e.collision_enabled && physics_)
                {
                    Physics::SweepHit hit;
                    if (physics_->sweepSphere(world, p.position, proposed, std::max(0.0f, e.collision_radius), hit))
                    {
                        ++e.collisions;
                        p.position = hit.point + hit.normal * (std::max(0.0f, e.collision_radius) + 1e-3f);
                        queueSubEmitters(entity, e, ECS::SubEmitterTrigger::OnCollision, p, 0u);
                        if (e.kill_on_collision)
                        {
                            kill(entity, e, i, false);
                            continue;
                        }
                        const float normal_speed = Math::dot(p.velocity, hit.normal);
                        if (normal_speed < 0.0f)
                            p.velocity -= hit.normal * ((1.0f + Math::saturate(e.bounce)) * normal_speed);
                        const Math::Vec3 normal_velocity = hit.normal * Math::dot(p.velocity, hit.normal);
                        const Math::Vec3 tangent = p.velocity - normal_velocity;
                        p.velocity = normal_velocity + tangent * (1.0f - Math::saturate(e.friction));
                    }
                    else p.position = proposed;
                }
                else p.position = proposed;
                p.color = evaluateColor(e, normalized_age);
                p.size = evaluateSize(e, normalized_age);
                p.rotation += p.angular_velocity * dt;
                updateParticleTrail(e, i, p, dt);
                ++i;
            }
            e.simulation_time += dt;
            ++e.fixed_steps;
        }

        void ParticleSystem::resetTrailRuntime(ECS::TrailRendererComponent &trail, const Math::Mat4 &transform)
        {
            trail.points.clear();
            trail.points.reserve(std::clamp(trail.max_points, 2u, 2048u));
            trail.time_accumulator = 0.0;
            trail.simulation_time = 0.0;
            trail.total_distance = 0.0f;
            trail.fixed_steps = 0;
            trail.last_transform = transform;
            trail.initialized = true;
        }

        void ParticleSystem::stepTrail(ECS::TrailRendererComponent &trail, const Math::Mat4 &previous_transform,
                                       const Math::Mat4 &transform, float dt)
        {
            if (trail.local_coords && !trail.points.empty())
            {
                const Math::Mat4 delta = transform * previous_transform.inversed();
                for (auto &pt : trail.points)
                {
                    pt.position = delta.transformPoint(pt.position);
                    const Math::Vec3 u = delta.transformDirection(pt.up);
                    pt.up = Math::lengthSquared(u) > 1e-6f ? Math::normalize(u) : Math::Vec3(0.0f, 1.0f, 0.0f);
                }
            }
            const float max_age = std::max(0.01f, trail.lifetime);
            for (auto &pt : trail.points) pt.age += dt;
            while (!trail.points.empty() && trail.points.back().age >= max_age) trail.points.pop_back();

            if (trail.emitting)
            {
                const Math::Vec3 pos = transform.translation();
                const Math::Vec3 y = transform.yAxis();
                const Math::Vec3 up = Math::lengthSquared(y) > 1e-6f ? Math::normalize(y) : Math::Vec3(0.0f, 1.0f, 0.0f);
                const float min_d = std::max(1e-4f, trail.min_vertex_distance);
                const uint32_t cap = std::clamp(trail.max_points, 2u, 2048u);
                if (trail.points.empty())
                {
                    trail.points.push_back({pos, up, 0.0f, trail.total_distance});
                }
                else
                {
                    const float dist = Math::length(pos - trail.points.front().position);
                    if (dist >= min_d)
                    {
                        trail.total_distance += dist;
                        if (trail.points.size() >= cap) trail.points.resize(cap - 1);
                        trail.points.insert(trail.points.begin(), {pos, up, 0.0f, trail.total_distance});
                    }
                }
            }
            trail.simulation_time += dt;
            ++trail.fixed_steps;
        }

        void ParticleSystem::updateTrails(ECS::World &world, float delta_time)
        {
            world.each<ECS::TrailRendererComponent>([&](ECS::Entity entity, ECS::TrailRendererComponent &trail)
            {
                const auto *tc = world.getComponent<ECS::TransformComponent>(entity);
                const Math::Mat4 transform = tc ? tc->world_matrix : Math::Mat4::identity();
                if (!trail.initialized) resetTrailRuntime(trail, transform);
                if (!trail.enabled)
                {
                    trail.last_transform = transform;
                    return;
                }
                Math::Mat4 previous = trail.last_transform;
                trail.time_accumulator += std::min(0.25, std::max(0.0, (double)delta_time));
                const double step_dt = 1.0 / Math::clampf(trail.fixed_fps, 1.0f, 240.0f);
                uint32_t steps = 0;
                while (trail.time_accumulator + 1e-12 >= step_dt && steps++ < 4096)
                {
                    stepTrail(trail, previous, transform, (float)step_dt);
                    trail.time_accumulator -= step_dt;
                    previous = transform;
                }
                if (steps >= 4096) trail.time_accumulator = 0.0;
                if (steps > 0) trail.last_transform = transform;
            });
        }

        void ParticleSystem::update(ECS::World &world, float delta_time)
        {
            world_ = &world;
            world.each<ECS::ParticleEmitterComponent>([&](ECS::Entity entity, ECS::ParticleEmitterComponent &e)
            {
                const ECS::TransformComponent *transform_component = world.getComponent<ECS::TransformComponent>(entity);
                const Math::Mat4 transform = transform_component ? transform_component->world_matrix : Math::Mat4::identity();
                prepare(world, entity, e, transform, true);
                if (!e.enabled)
                {
                    e.emitter_transform = transform;
                    return;
                }
                Math::Mat4 previous = e.emitter_transform;
                e.time_accumulator += std::min(0.25, std::max(0.0, (double)delta_time));
                const double step_dt = 1.0 / Math::clampf(e.fixed_fps, 1.0f, 240.0f);
                uint32_t steps = 0;
                while (e.time_accumulator + 1e-12 >= step_dt && steps++ < 4096)
                {
                    step(world, entity, e, previous, transform, (float)step_dt);
                    e.time_accumulator -= step_dt;
                    previous = transform;
                }
                if (e.gpu.id && e.gpu.steps.size() > 256 && !trimHistory(e))
                {
                    // A headless world without a renderer must not accumulate work indefinitely.
                    e.gpu_failed = true;
                    resetRuntime(e, transform);
                }
                if (steps >= 4096) e.time_accumulator = 0.0;
                if (steps > 0) e.emitter_transform = transform;
            });
            flushSubSpawns(world);
            updateTrails(world, delta_time);
        }

        void ParticleSystem::restart(ECS::World &world, ECS::Entity entity)
        {
            ECS::ParticleEmitterComponent *e = world.getComponent<ECS::ParticleEmitterComponent>(entity);
            const ECS::TransformComponent *t = world.getComponent<ECS::TransformComponent>(entity);
            const Math::Mat4 transform = t ? t->world_matrix : Math::Mat4::identity();
            if (e)
            {
                e->gpu_failed = false;
                resetRuntime(*e, transform);
                prepare(world, entity, *e, transform, true);
            }
            if (auto *trail = world.getComponent<ECS::TrailRendererComponent>(entity))
                resetTrailRuntime(*trail, transform);
        }

        void ParticleSystem::restartHierarchy(ECS::World &world, ECS::Entity root)
        {
            for (ECS::Entity e : collectSubtree(world, root)) restart(world, e);
        }

        uint32_t ParticleSystem::burst(ECS::World &world, ECS::Entity entity, uint32_t count)
        {
            ECS::ParticleEmitterComponent *e = world.getComponent<ECS::ParticleEmitterComponent>(entity);
            if (!e || !e->enabled) return 0;
            const ECS::TransformComponent *t = world.getComponent<ECS::TransformComponent>(entity);
            const Math::Mat4 transform = t ? t->world_matrix : Math::Mat4::identity();
            prepare(world, entity, *e, transform, false);
            const uint32_t spawned = spawn(entity, *e, transform, count, true);
            flushSubSpawns(world);
            return spawned;
        }

        uint32_t ParticleSystem::spawnAt(ECS::World &world, ECS::Entity entity, const Math::Vec3 &world_pos,
                                         const Math::Vec3 &inherited_velocity, uint32_t count)
        {
            ECS::ParticleEmitterComponent *e = world.getComponent<ECS::ParticleEmitterComponent>(entity);
            if (!e || !e->enabled || count == 0) return 0;
            const ECS::TransformComponent *t = world.getComponent<ECS::TransformComponent>(entity);
            const Math::Mat4 transform = t ? t->world_matrix : Math::Mat4::identity();
            prepare(world, entity, *e, transform, false);
            const uint32_t spawned = spawn(entity, *e, transform, count, true, &world_pos, &inherited_velocity, 0u);
            flushSubSpawns(world);
            return spawned;
        }

        void ParticleSystem::clearTrail(ECS::World &world, ECS::Entity entity)
        {
            auto *trail = world.getComponent<ECS::TrailRendererComponent>(entity);
            if (!trail) return;
            const auto *t = world.getComponent<ECS::TransformComponent>(entity);
            resetTrailRuntime(*trail, t ? t->world_matrix : Math::Mat4::identity());
        }

        bool ParticleSystem::finished(const ECS::World &world, ECS::Entity entity) const
        {
            const ECS::ParticleEmitterComponent *e = world.getComponent<ECS::ParticleEmitterComponent>(entity);
            if (!e)
            {
                if (const auto *trail = world.getComponent<ECS::TrailRendererComponent>(entity))
                    return !trail->emitting && trail->points.empty();
                return false;
            }
            if (e->alive_count) return false;
            if (e->duration > 0.0f)
            {
                if (e->looping) return false;
                return e->duration_completed;
            }
            if (!e->one_shot || !e->one_shot_fired) return false;
            for (size_t i = 0; i < e->bursts.size() && i < e->burst_states.size(); ++i)
                if (e->bursts[i].cycles == 0 || e->burst_states[i].cycles_completed < e->bursts[i].cycles) return false;
            return true;
        }

        bool ParticleSystem::finished(ECS::Entity entity) const
        {
            return world_ && finished(*world_, entity);
        }

        bool ParticleSystem::finishedHierarchy(const ECS::World &world, ECS::Entity root) const
        {
            bool found_any = false;
            for (ECS::Entity e : collectSubtree(world, root))
            {
                if (world.hasComponent<ECS::ParticleEmitterComponent>(e) ||
                    world.hasComponent<ECS::TrailRendererComponent>(e))
                {
                    found_any = true;
                    if (!finished(world, e)) return false;
                }
            }
            return found_any;
        }

        const char *particlePresetName(ParticlePreset preset)
        {
            switch (preset)
            {
                case ParticlePreset::Fountain: return "Fountain";
                case ParticlePreset::Fire: return "Fire";
                case ParticlePreset::Smoke: return "Smoke";
                case ParticlePreset::Sparks: return "Sparks";
                case ParticlePreset::Snow: return "Snow";
                case ParticlePreset::Magic: return "Magic";
                case ParticlePreset::Explosion: return "Explosion";
                case ParticlePreset::Trail: return "Trail";
                case ParticlePreset::SkillNova: return "SkillNova";
                case ParticlePreset::HitImpact: return "HitImpact";
            }
            return "Fountain";
        }

        bool parseParticlePreset(const std::string &name, ParticlePreset &out)
        {
            const std::string v = lowerAscii(name);
            if (v == "fountain") { out = ParticlePreset::Fountain; return true; }
            if (v == "fire" || v == "flame") { out = ParticlePreset::Fire; return true; }
            if (v == "smoke" || v == "fog") { out = ParticlePreset::Smoke; return true; }
            if (v == "sparks" || v == "spark") { out = ParticlePreset::Sparks; return true; }
            if (v == "snow" || v == "blizzard") { out = ParticlePreset::Snow; return true; }
            if (v == "magic" || v == "portal" || v == "aura" || v == "energy") { out = ParticlePreset::Magic; return true; }
            if (v == "explosion" || v == "blast" || v == "boom") { out = ParticlePreset::Explosion; return true; }
            if (v == "trail" || v == "ribbon" || v == "comet") { out = ParticlePreset::Trail; return true; }
            if (v == "skillnova" || v == "skill_nova" || v == "nova" || v == "skill") { out = ParticlePreset::SkillNova; return true; }
            if (v == "hitimpact" || v == "hit_impact" || v == "impact" || v == "hit") { out = ParticlePreset::HitImpact; return true; }
            return false;
        }

        const char *trailPresetName(TrailPreset preset)
        {
            switch (preset)
            {
                case TrailPreset::EnergyRibbon: return "EnergyRibbon";
                case TrailPreset::FireTrail: return "FireTrail";
                case TrailPreset::BladeSlash: return "BladeSlash";
                case TrailPreset::SmokeWake: return "SmokeWake";
            }
            return "EnergyRibbon";
        }

        void applyTrailPreset(ECS::TrailRendererComponent &t, TrailPreset preset)
        {
            t = ECS::TrailRendererComponent{};
            switch (preset)
            {
                case TrailPreset::EnergyRibbon:
                    t.lifetime = 0.65f; t.min_vertex_distance = 0.03f; t.max_points = 128;
                    t.width_start = 0.26f; t.width_end = 0.01f;
                    t.texture = "builtin:soft"; t.blend_mode = ECS::BlendMode::Additive;
                    t.alignment = ECS::TrailAlignment::View;
                    t.color_gradient = {{0.0f, {0.45f, 0.92f, 1.0f, 1.0f}},
                                        {0.45f, {0.25f, 0.48f, 1.0f, 0.8f}},
                                        {1.0f, {0.45f, 0.08f, 0.9f, 0.0f}}};
                    t.width_curve = {{0.0f, 1.0f}, {0.4f, 0.72f}, {1.0f, 0.04f}};
                    break;
                case TrailPreset::FireTrail:
                    t.lifetime = 0.45f; t.min_vertex_distance = 0.035f; t.max_points = 96;
                    t.width_start = 0.34f; t.width_end = 0.04f;
                    t.texture = "builtin:smoke"; t.blend_mode = ECS::BlendMode::Additive;
                    t.alignment = ECS::TrailAlignment::View;
                    t.color_gradient = {{0.0f, {1.0f, 0.95f, 0.55f, 1.0f}},
                                        {0.35f, {1.0f, 0.42f, 0.06f, 0.85f}},
                                        {1.0f, {0.45f, 0.04f, 0.01f, 0.0f}}};
                    t.width_curve = {{0.0f, 0.9f}, {0.25f, 1.15f}, {1.0f, 0.1f}};
                    break;
                case TrailPreset::BladeSlash:
                    t.lifetime = 0.22f; t.min_vertex_distance = 0.02f; t.max_points = 64;
                    t.width_start = 0.42f; t.width_end = 0.06f;
                    t.texture = "builtin:spark"; t.blend_mode = ECS::BlendMode::Additive;
                    t.alignment = ECS::TrailAlignment::LocalY;
                    t.color_gradient = {{0.0f, {1.0f, 0.98f, 0.88f, 1.0f}},
                                        {0.5f, {0.55f, 0.85f, 1.0f, 0.78f}},
                                        {1.0f, {0.15f, 0.35f, 0.95f, 0.0f}}};
                    t.width_curve = {{0.0f, 1.0f}, {0.6f, 0.85f}, {1.0f, 0.05f}};
                    break;
                case TrailPreset::SmokeWake:
                    t.lifetime = 1.1f; t.min_vertex_distance = 0.06f; t.max_points = 128;
                    t.width_start = 0.18f; t.width_end = 0.52f;
                    t.texture = "builtin:smoke"; t.blend_mode = ECS::BlendMode::Alpha;
                    t.alignment = ECS::TrailAlignment::View;
                    t.color_gradient = {{0.0f, {0.62f, 0.65f, 0.70f, 0.45f}},
                                        {0.4f, {0.42f, 0.45f, 0.50f, 0.32f}},
                                        {1.0f, {0.25f, 0.27f, 0.30f, 0.0f}}};
                    t.width_curve = {{0.0f, 0.75f}, {0.5f, 1.6f}, {1.0f, 2.4f}};
                    break;
            }
        }

        const char *particleRenderModeName(ECS::ParticleRenderMode mode)
        {
            switch (mode)
            {
                case ECS::ParticleRenderMode::Billboard: return "billboard";
                case ECS::ParticleRenderMode::StretchedBillboard: return "stretched";
                case ECS::ParticleRenderMode::HorizontalBillboard: return "horizontal";
                case ECS::ParticleRenderMode::VerticalBillboard: return "vertical";
                case ECS::ParticleRenderMode::Mesh: return "mesh";
            }
            return "billboard";
        }

        bool parseParticleRenderMode(const std::string &name, ECS::ParticleRenderMode &out)
        {
            const std::string v = lowerAscii(name);
            if (v == "billboard" || v == "camera") { out = ECS::ParticleRenderMode::Billboard; return true; }
            if (v == "mesh") { out = ECS::ParticleRenderMode::Mesh; return true; }
            if (v == "stretched" || v == "stretched_billboard" || v == "velocity")
            {
                out = ECS::ParticleRenderMode::StretchedBillboard;
                return true;
            }
            if (v == "horizontal" || v == "horizontal_billboard" || v == "ground")
            {
                out = ECS::ParticleRenderMode::HorizontalBillboard;
                return true;
            }
            if (v == "vertical" || v == "vertical_billboard" || v == "upright")
            {
                out = ECS::ParticleRenderMode::VerticalBillboard;
                return true;
            }
            return false;
        }

        const char *subEmitterTriggerName(ECS::SubEmitterTrigger trigger)
        {
            switch (trigger)
            {
                case ECS::SubEmitterTrigger::OnBirth: return "on_birth";
                case ECS::SubEmitterTrigger::OnCollision: return "on_collision";
                case ECS::SubEmitterTrigger::OnDeath: return "on_death";
            }
            return "on_death";
        }

        bool parseSubEmitterTrigger(const std::string &name, ECS::SubEmitterTrigger &out)
        {
            const std::string v = lowerAscii(name);
            if (v == "on_birth" || v == "birth") { out = ECS::SubEmitterTrigger::OnBirth; return true; }
            if (v == "on_collision" || v == "collision" || v == "impact") { out = ECS::SubEmitterTrigger::OnCollision; return true; }
            if (v == "on_death" || v == "death" || v == "expire") { out = ECS::SubEmitterTrigger::OnDeath; return true; }
            return false;
        }

        const char *trailAlignmentName(ECS::TrailAlignment alignment)
        {
            switch (alignment)
            {
                case ECS::TrailAlignment::View: return "view";
                case ECS::TrailAlignment::WorldUp: return "world_up";
                case ECS::TrailAlignment::LocalY: return "local_y";
            }
            return "view";
        }

        bool parseTrailAlignment(const std::string &name, ECS::TrailAlignment &out)
        {
            const std::string v = lowerAscii(name);
            if (v == "view" || v == "camera") { out = ECS::TrailAlignment::View; return true; }
            if (v == "world_up" || v == "up" || v == "horizontal") { out = ECS::TrailAlignment::WorldUp; return true; }
            if (v == "local_y" || v == "local" || v == "blade") { out = ECS::TrailAlignment::LocalY; return true; }
            return false;
        }

        const char *trailUVModeName(ECS::TrailUVMode mode)
        {
            switch (mode)
            {
                case ECS::TrailUVMode::Stretch: return "stretch";
                case ECS::TrailUVMode::Tile: return "tile";
            }
            return "stretch";
        }

        bool parseTrailUVMode(const std::string &name, ECS::TrailUVMode &out)
        {
            const std::string v = lowerAscii(name);
            if (v == "stretch") { out = ECS::TrailUVMode::Stretch; return true; }
            if (v == "tile" || v == "repeat") { out = ECS::TrailUVMode::Tile; return true; }
            return false;
        }

        void applyPreset(ECS::ParticleEmitterComponent &e, ParticlePreset preset)
        {
            const std::string prev_texture = e.texture;
            const uint32_t prev_seed = e.seed;
            const bool gpu = e.gpu_simulation;
            e = ECS::ParticleEmitterComponent();
            e.seed = prev_seed ? prev_seed : 1u;
            e.gpu_simulation = gpu;
            e.texture = prev_texture.empty() ? std::string("builtin:soft") : prev_texture;

            switch (preset)
            {
                case ParticlePreset::Fountain:
                    e.capacity = 1400; e.emission_rate = 150.0f;
                    e.shape = ECS::EmissionShape::Cone; e.shape_radius = 0.08f; e.shape_angle = 32.0f;
                    e.lifetime_min = 1.6f; e.lifetime_max = 2.8f;
                    e.speed_min = 2.8f; e.speed_max = 4.8f;
                    e.gravity = Math::Vec3(0.0f, -4.6f, 0.0f); e.damping = 0.08f;
                    e.base_size = 0.16f; e.blend_mode = ECS::BlendMode::Additive; e.additive = true;
                    e.color_gradient = {{0.0f, {1.0f, 0.75f, 0.25f, 0.95f}},
                                        {0.55f, {1.0f, 0.25f, 0.05f, 0.75f}},
                                        {1.0f, {0.5f, 0.02f, 0.01f, 0.0f}}};
                    e.size_curve = {{0.0f, 0.65f}, {0.25f, 1.0f}, {1.0f, 0.05f}};
                    e.collision_enabled = true; e.collision_radius = 0.035f; e.bounce = 0.38f; e.friction = 0.18f;
                    break;
                case ParticlePreset::Fire:
                    e.capacity = 1200; e.emission_rate = 180.0f;
                    e.shape = ECS::EmissionShape::Cone; e.shape_radius = 0.22f; e.shape_angle = 18.0f;
                    e.lifetime_min = 0.7f; e.lifetime_max = 1.4f;
                    e.speed_min = 1.2f; e.speed_max = 2.6f;
                    e.gravity = Math::Vec3(0.0f, 1.4f, 0.0f); e.damping = 0.45f;
                    e.turbulence = 2.2f; e.turbulence_frequency = 2.4f;
                    e.base_size = 0.32f; e.blend_mode = ECS::BlendMode::Additive; e.additive = true;
                    e.color_gradient = {{0.0f, {1.0f, 0.92f, 0.45f, 0.85f}},
                                        {0.4f, {1.0f, 0.38f, 0.06f, 0.75f}},
                                        {1.0f, {0.25f, 0.02f, 0.0f, 0.0f}}};
                    e.size_curve = {{0.0f, 0.55f}, {0.35f, 1.0f}, {1.0f, 0.15f}};
                    break;
                case ParticlePreset::Smoke:
                    e.capacity = 800; e.emission_rate = 48.0f;
                    e.shape = ECS::EmissionShape::Sphere; e.shape_radius = 0.25f;
                    e.direction = Math::Vec3(0.0f, 1.0f, 0.0f); e.spread = 28.0f;
                    e.lifetime_min = 2.4f; e.lifetime_max = 4.2f;
                    e.speed_min = 0.6f; e.speed_max = 1.3f;
                    e.gravity = Math::Vec3(0.0f, 0.35f, 0.0f); e.damping = 0.35f;
                    e.turbulence = 1.2f; e.turbulence_frequency = 1.1f; e.angular_velocity = 0.6f;
                    e.base_size = 0.48f; e.blend_mode = ECS::BlendMode::Alpha; e.additive = false;
                    e.color_gradient = {{0.0f, {0.35f, 0.37f, 0.40f, 0.0f}},
                                        {0.2f, {0.42f, 0.44f, 0.48f, 0.45f}},
                                        {1.0f, {0.22f, 0.24f, 0.27f, 0.0f}}};
                    e.size_curve = {{0.0f, 0.45f}, {0.5f, 1.0f}, {1.0f, 1.65f}};
                    break;
                case ParticlePreset::Sparks:
                    e.capacity = 900; e.emission_rate = 110.0f;
                    e.shape = ECS::EmissionShape::Point;
                    e.direction = Math::Vec3(0.0f, 1.0f, 0.0f); e.spread = 75.0f;
                    e.lifetime_min = 0.6f; e.lifetime_max = 1.5f;
                    e.speed_min = 4.0f; e.speed_max = 7.5f;
                    e.gravity = Math::Vec3(0.0f, -9.81f, 0.0f); e.damping = 0.15f;
                    e.base_size = 0.075f; e.blend_mode = ECS::BlendMode::Additive; e.additive = true;
                    e.collision_enabled = true; e.collision_radius = 0.02f; e.bounce = 0.55f; e.friction = 0.15f;
                    e.color_gradient = {{0.0f, {1.0f, 0.95f, 0.7f, 1.0f}},
                                        {0.6f, {1.0f, 0.45f, 0.1f, 0.9f}},
                                        {1.0f, {0.6f, 0.08f, 0.02f, 0.0f}}};
                    e.size_curve = {{0.0f, 1.0f}, {1.0f, 0.1f}};
                    break;
                case ParticlePreset::Snow:
                    e.capacity = 1500; e.emission_rate = 140.0f;
                    e.shape = ECS::EmissionShape::Box; e.shape_extents = Math::Vec3(3.5f, 0.2f, 3.5f);
                    e.direction = Math::Vec3(0.0f, -1.0f, 0.0f); e.spread = 15.0f;
                    e.lifetime_min = 3.5f; e.lifetime_max = 5.5f;
                    e.speed_min = 0.5f; e.speed_max = 1.1f;
                    e.gravity = Math::Vec3(0.0f, -0.35f, 0.0f); e.damping = 0.25f;
                    e.turbulence = 0.9f; e.turbulence_frequency = 0.85f;
                    e.base_size = 0.09f; e.blend_mode = ECS::BlendMode::Alpha; e.additive = false;
                    e.collision_enabled = true; e.collision_radius = 0.03f; e.bounce = 0.05f; e.friction = 0.8f;
                    e.color_gradient = {{0.0f, {0.92f, 0.96f, 1.0f, 0.0f}},
                                        {0.15f, {0.95f, 0.98f, 1.0f, 0.88f}},
                                        {1.0f, {0.90f, 0.95f, 1.0f, 0.0f}}};
                    e.size_curve = {{0.0f, 0.8f}, {0.5f, 1.0f}, {1.0f, 0.3f}};
                    break;
                case ParticlePreset::Magic:
                    e.capacity = 1000; e.emission_rate = 120.0f;
                    e.shape = ECS::EmissionShape::Ring; e.shape_radius = 1.1f;
                    e.direction = Math::Vec3(0.0f, 1.0f, 0.0f); e.spread = 22.0f;
                    e.lifetime_min = 1.4f; e.lifetime_max = 2.4f;
                    e.speed_min = 0.8f; e.speed_max = 1.8f;
                    e.gravity = Math::Vec3(0.0f, 0.4f, 0.0f); e.damping = 0.2f;
                    e.turbulence = 2.6f; e.turbulence_frequency = 1.8f; e.angular_velocity = 2.0f;
                    e.base_size = 0.15f; e.blend_mode = ECS::BlendMode::Additive; e.additive = true;
                    e.color_gradient = {{0.0f, {0.35f, 0.85f, 1.0f, 0.95f}},
                                        {0.5f, {0.65f, 0.30f, 1.0f, 0.85f}},
                                        {1.0f, {1.0f, 0.20f, 0.75f, 0.0f}}};
                    e.size_curve = {{0.0f, 0.4f}, {0.35f, 1.0f}, {1.0f, 0.0f}};
                    break;
                case ParticlePreset::Explosion:
                    e.capacity = 600; e.emission_rate = 0.0f; e.duration = 2.4f; e.looping = true;
                    e.shape = ECS::EmissionShape::SphereSurface; e.shape_radius = 0.14f;
                    e.direction = Math::Vec3(0.0f, 1.0f, 0.0f); e.spread = 180.0f;
                    e.lifetime_min = 0.45f; e.lifetime_max = 1.05f;
                    e.speed_min = 3.2f; e.speed_max = 7.4f;
                    e.gravity = Math::Vec3(0.0f, -5.2f, 0.0f); e.damping = 1.4f;
                    e.radial_acceleration = 1.5f; e.turbulence = 1.4f; e.turbulence_frequency = 2.2f;
                    e.base_size = 0.20f; e.texture = "builtin:spark";
                    e.blend_mode = ECS::BlendMode::Additive; e.additive = true;
                    e.render_mode = ECS::ParticleRenderMode::StretchedBillboard;
                    e.velocity_stretch = 0.09f; e.length_scale = 1.4f;
                    e.collision_enabled = true; e.collision_radius = 0.03f; e.bounce = 0.42f; e.friction = 0.25f;
                    e.bursts = {{0.0f, 96, 1, 0.1f}};
                    e.color_gradient = {{0.0f, {1.0f, 0.98f, 0.78f, 1.0f}},
                                        {0.25f, {1.0f, 0.56f, 0.10f, 0.95f}},
                                        {0.7f, {0.85f, 0.16f, 0.03f, 0.65f}},
                                        {1.0f, {0.20f, 0.04f, 0.02f, 0.0f}}};
                    e.size_curve = {{0.0f, 1.25f}, {0.3f, 0.9f}, {1.0f, 0.1f}};
                    e.velocity_curve = {{0.0f, 1.35f}, {0.35f, 0.65f}, {1.0f, 0.25f}};
                    break;
                case ParticlePreset::Trail:
                    e.capacity = 320; e.emission_rate = 34.0f;
                    e.shape = ECS::EmissionShape::Sphere; e.shape_radius = 0.12f;
                    e.direction = Math::Vec3(0.0f, 1.0f, 0.0f); e.spread = 55.0f;
                    e.lifetime_min = 0.8f; e.lifetime_max = 1.5f;
                    e.speed_min = 1.8f; e.speed_max = 3.4f;
                    e.gravity = Math::Vec3(0.0f, -0.8f, 0.0f); e.damping = 0.3f;
                    e.vortex_strength = 4.2f; e.turbulence = 1.0f;
                    e.base_size = 0.13f; e.texture = "builtin:star";
                    e.blend_mode = ECS::BlendMode::Additive; e.additive = true;
                    e.trail_enabled = true; e.trail_segments = 10; e.trail_lifetime = 0.42f;
                    e.trail_width_scale = 0.65f; e.trail_min_distance = 0.035f;
                    e.color_gradient = {{0.0f, {0.65f, 0.96f, 1.0f, 1.0f}},
                                        {0.55f, {0.28f, 0.60f, 1.0f, 0.85f}},
                                        {1.0f, {0.55f, 0.12f, 0.95f, 0.0f}}};
                    e.size_curve = {{0.0f, 0.6f}, {0.25f, 1.0f}, {1.0f, 0.15f}};
                    break;
                case ParticlePreset::SkillNova:
                    e.capacity = 240; e.emission_rate = 0.0f; e.duration = 2.0f; e.looping = true;
                    e.shape = ECS::EmissionShape::Point;
                    e.direction = Math::Vec3(0.0f, 1.0f, 0.0f); e.spread = 0.0f;
                    e.lifetime_min = 1.1f; e.lifetime_max = 1.1f;
                    e.speed_min = 0.0f; e.speed_max = 0.0f;
                    e.angular_velocity = 1.2f; e.base_size = 1.8f; e.texture = "builtin:ring";
                    e.blend_mode = ECS::BlendMode::Additive; e.additive = true;
                    e.render_mode = ECS::ParticleRenderMode::HorizontalBillboard;
                    e.bursts = {{0.0f, 2, 1, 0.1f}, {0.18f, 1, 1, 0.1f}};
                    e.color_gradient = {{0.0f, {0.45f, 0.95f, 1.0f, 0.95f}},
                                        {0.45f, {0.35f, 0.55f, 1.0f, 0.78f}},
                                        {1.0f, {0.65f, 0.15f, 1.0f, 0.0f}}};
                    e.size_curve = {{0.0f, 0.2f}, {0.35f, 1.15f}, {1.0f, 2.2f}};
                    break;
                case ParticlePreset::HitImpact:
                    e.capacity = 256; e.emission_rate = 0.0f; e.one_shot = true;
                    e.shape = ECS::EmissionShape::Point;
                    e.direction = Math::Vec3(0.0f, 1.0f, 0.0f); e.spread = 115.0f;
                    e.lifetime_min = 0.22f; e.lifetime_max = 0.55f;
                    e.speed_min = 3.5f; e.speed_max = 8.5f;
                    e.gravity = Math::Vec3(0.0f, -9.81f, 0.0f); e.damping = 1.1f;
                    e.base_size = 0.12f; e.texture = "builtin:spark";
                    e.blend_mode = ECS::BlendMode::Additive; e.additive = true;
                    e.render_mode = ECS::ParticleRenderMode::StretchedBillboard;
                    e.velocity_stretch = 0.10f; e.length_scale = 1.5f;
                    e.collision_enabled = true; e.collision_radius = 0.02f; e.bounce = 0.5f; e.friction = 0.2f;
                    e.color_gradient = {{0.0f, {1.0f, 1.0f, 0.82f, 1.0f}},
                                        {0.4f, {1.0f, 0.65f, 0.18f, 0.92f}},
                                        {1.0f, {0.9f, 0.15f, 0.04f, 0.0f}}};
                    e.size_curve = {{0.0f, 1.1f}, {1.0f, 0.05f}};
                    break;
            }
        }

        std::string saveEmitterConfig(const ECS::ParticleEmitterComponent &e, int indent)
        {
            nlohmann::json j;
            j["version"] = 1;
            j["enabled"] = e.enabled; j["emitting"] = e.emitting; j["capacity"] = e.capacity;
            if (e.gpu_simulation) j["gpu_simulation"] = true;
            j["emission_rate"] = e.emission_rate; j["lifetime_min"] = e.lifetime_min; j["lifetime_max"] = e.lifetime_max;
            j["speed_min"] = e.speed_min; j["speed_max"] = e.speed_max;
            j["direction"] = {e.direction.x, e.direction.y, e.direction.z};
            j["spread"] = e.spread; j["gravity"] = {e.gravity.x, e.gravity.y, e.gravity.z};
            j["damping"] = e.damping;
            j["turbulence"] = e.turbulence; j["turbulence_frequency"] = e.turbulence_frequency;
            j["radial_acceleration"] = e.radial_acceleration; j["vortex_strength"] = e.vortex_strength;
            j["angular_velocity"] = e.angular_velocity;
            j["start_rotation_min"] = e.start_rotation_min; j["start_rotation_max"] = e.start_rotation_max;
            j["shape"] = (uint32_t)e.shape; j["shape_extents"] = {e.shape_extents.x, e.shape_extents.y, e.shape_extents.z};
            j["shape_radius"] = e.shape_radius; j["shape_angle"] = e.shape_angle;
            j["local_coords"] = e.local_coords; j["one_shot"] = e.one_shot; j["prewarm"] = e.prewarm;
            j["start_delay"] = e.start_delay; j["duration"] = e.duration; j["looping"] = e.looping;
            j["seed"] = e.seed; j["fixed_fps"] = e.fixed_fps; j["base_size"] = e.base_size;
            j["texture"] = e.texture; j["blend_mode"] = (uint32_t)e.blend_mode; j["additive"] = e.additive;
            j["render_mode"] = (uint32_t)e.render_mode;
            if (!e.mesh_source.empty()) j["mesh_source"] = e.mesh_source;
            if (e.soft_distance > 0.f) j["soft_distance"] = e.soft_distance;
            j["velocity_stretch"] = e.velocity_stretch; j["length_scale"] = e.length_scale;
            j["sheet_columns"] = e.sheet_columns; j["sheet_rows"] = e.sheet_rows;
            j["sheet_fps"] = e.sheet_fps; j["sheet_random_start"] = e.sheet_random_start;
            j["trail_enabled"] = e.trail_enabled; j["trail_segments"] = e.trail_segments;
            j["trail_lifetime"] = e.trail_lifetime; j["trail_width_scale"] = e.trail_width_scale;
            j["trail_min_distance"] = e.trail_min_distance;
            j["collision_enabled"] = e.collision_enabled; j["collision_radius"] = e.collision_radius;
            j["bounce"] = e.bounce; j["friction"] = e.friction; j["kill_on_collision"] = e.kill_on_collision;
            j["vfx_asset"] = e.vfx_asset;
            for (const auto &stop : e.color_gradient)
                j["color_gradient"].push_back({{"time", stop.time}, {"color", {stop.color.r, stop.color.g, stop.color.b, stop.color.a}}});
            for (const auto &stop : e.size_curve) j["size_curve"].push_back({{"time", stop.time}, {"size", stop.size}});
            for (const auto &stop : e.velocity_curve) j["velocity_curve"].push_back({{"time", stop.time}, {"size", stop.size}});
            for (const auto &burst : e.bursts)
                j["bursts"].push_back({{"time", burst.time}, {"count", burst.count}, {"cycles", burst.cycles}, {"interval", burst.interval}});
            for (const auto &sub : e.sub_emitters)
                j["sub_emitters"].push_back({{"trigger", subEmitterTriggerName(sub.trigger)}, {"target", sub.target},
                                             {"count", sub.count}, {"probability", sub.probability},
                                             {"inherit_velocity", sub.inherit_velocity}});
            return j.dump(indent);
        }

        bool loadEmitterConfig(const std::string &text, ECS::ParticleEmitterComponent &e, std::string *error)
        {
            try
            {
                const auto j = nlohmann::json::parse(text);
                if (!j.is_object() || j.value("version", 0) != 1) throw std::runtime_error("expected particle config version 1");
                auto vec3 = [&](const char *name, Math::Vec3 &out)
                {
                    if (!j.contains(name)) return;
                    const auto &v = j.at(name);
                    if (!v.is_array() || v.size() != 3) throw std::runtime_error(std::string(name) + " must be Vec3");
                    out = Math::Vec3(v[0].get<float>(), v[1].get<float>(), v[2].get<float>());
                };
                e.enabled = j.value("enabled", true); e.emitting = j.value("emitting", true);
                e.gpu_simulation = j.value("gpu_simulation", false);
                e.gpu_failed = false;
                e.gpu = {};
                e.capacity = j.value("capacity", 1024u); e.emission_rate = j.value("emission_rate", 10.0f);
                e.lifetime_min = j.value("lifetime_min", 1.0f); e.lifetime_max = j.value("lifetime_max", 1.0f);
                e.speed_min = j.value("speed_min", 1.0f); e.speed_max = j.value("speed_max", 1.0f);
                vec3("direction", e.direction); vec3("gravity", e.gravity); vec3("shape_extents", e.shape_extents);
                e.spread = j.value("spread", 0.0f); e.damping = j.value("damping", 0.0f);
                e.turbulence = j.value("turbulence", 0.0f);
                e.turbulence_frequency = j.value("turbulence_frequency", 1.5f);
                e.radial_acceleration = j.value("radial_acceleration", 0.0f);
                e.vortex_strength = j.value("vortex_strength", 0.0f);
                e.angular_velocity = j.value("angular_velocity", 0.0f); e.shape = (ECS::EmissionShape)j.value("shape", 0u);
                e.start_rotation_min = j.value("start_rotation_min", 0.0f);
                e.start_rotation_max = j.value("start_rotation_max", 360.0f);
                e.shape_radius = j.value("shape_radius", 1.0f); e.shape_angle = j.value("shape_angle", 30.0f);
                e.local_coords = j.value("local_coords", false); e.one_shot = j.value("one_shot", false);
                e.prewarm = j.value("prewarm", 0.0f); e.seed = j.value("seed", 1u); e.fixed_fps = j.value("fixed_fps", 60.0f);
                e.start_delay = std::max(0.0f, j.value("start_delay", 0.0f));
                e.duration = std::max(0.0f, j.value("duration", 0.0f));
                e.looping = j.value("looping", true);
                e.base_size = j.value("base_size", 1.0f); e.texture = j.value("texture", "");
                e.blend_mode = (ECS::BlendMode)j.value("blend_mode", 0u); e.additive = j.value("additive", false);
                if (j.contains("render_mode") && j["render_mode"].is_string())
                {
                    if (!parseParticleRenderMode(j["render_mode"].get<std::string>(), e.render_mode))
                        throw std::runtime_error("invalid render_mode");
                }
                else e.render_mode = (ECS::ParticleRenderMode)j.value("render_mode", 0u);
                e.mesh_source = j.value("mesh_source", std::string());
                e.soft_distance = std::max(0.f, j.value("soft_distance", 0.f));
                e.velocity_stretch = j.value("velocity_stretch", 0.08f);
                e.length_scale = j.value("length_scale", 1.0f);
                e.sheet_columns = std::clamp(j.value("sheet_columns", 1u), 1u, 64u);
                e.sheet_rows = std::clamp(j.value("sheet_rows", 1u), 1u, 64u);
                e.sheet_fps = std::max(0.0f, j.value("sheet_fps", 0.0f));
                e.sheet_random_start = j.value("sheet_random_start", false);
                e.trail_enabled = j.value("trail_enabled", false);
                e.trail_segments = std::clamp(j.value("trail_segments", 8u), 2u, 32u);
                e.trail_lifetime = std::max(0.01f, j.value("trail_lifetime", 0.35f));
                e.trail_width_scale = std::max(0.01f, j.value("trail_width_scale", 0.55f));
                e.trail_min_distance = std::max(0.001f, j.value("trail_min_distance", 0.04f));
                e.collision_enabled = j.value("collision_enabled", false); e.collision_radius = j.value("collision_radius", 0.05f);
                e.bounce = j.value("bounce", 0.5f); e.friction = j.value("friction", 0.0f);
                e.kill_on_collision = j.value("kill_on_collision", false);
                e.vfx_asset = j.value("vfx_asset", std::string());
                e.color_gradient.clear(); e.size_curve.clear(); e.velocity_curve.clear();
                e.bursts.clear(); e.sub_emitters.clear();
                for (const auto &stop : j.value("color_gradient", nlohmann::json::array()))
                    e.color_gradient.push_back({stop.at("time"), {stop.at("color")[0], stop.at("color")[1], stop.at("color")[2], stop.at("color")[3]}});
                for (const auto &stop : j.value("size_curve", nlohmann::json::array()))
                    e.size_curve.push_back({stop.at("time"), stop.at("size")});
                for (const auto &stop : j.value("velocity_curve", nlohmann::json::array()))
                    e.velocity_curve.push_back({stop.at("time"), stop.at("size")});
                for (const auto &burst : j.value("bursts", nlohmann::json::array()))
                    e.bursts.push_back({burst.at("time"), burst.at("count"), burst.at("cycles"), burst.at("interval")});
                for (const auto &sub : j.value("sub_emitters", nlohmann::json::array()))
                {
                    ECS::ParticleSubEmitter se;
                    if (sub.contains("trigger") && sub["trigger"].is_string())
                    {
                        if (!parseSubEmitterTrigger(sub["trigger"].get<std::string>(), se.trigger))
                            throw std::runtime_error("invalid sub_emitter trigger");
                    }
                    else se.trigger = (ECS::SubEmitterTrigger)sub.value("trigger", 2u);
                    if ((uint32_t)se.trigger > (uint32_t)ECS::SubEmitterTrigger::OnDeath)
                        throw std::runtime_error("invalid sub_emitter trigger");
                    se.target = sub.value("target", std::string());
                    se.count = std::min(sub.value("count", 8u), 512u);
                    se.probability = Math::saturate(sub.value("probability", 1.0f));
                    se.inherit_velocity = Math::clampf(sub.value("inherit_velocity", 0.0f), 0.0f, 2.0f);
                    e.sub_emitters.push_back(std::move(se));
                }
                sortGradient(e.color_gradient);
                sortCurve(e.size_curve);
                sortCurve(e.velocity_curve);
                if (!e.capacity || e.capacity > 1000000 || e.lifetime_min <= 0.0f || e.lifetime_max < e.lifetime_min ||
                    (uint32_t)e.shape > (uint32_t)ECS::EmissionShape::Ring || (uint32_t)e.blend_mode > 1 ||
                    (uint32_t)e.render_mode > (uint32_t)ECS::ParticleRenderMode::Mesh)
                    throw std::runtime_error("invalid capacity, lifetime, shape, blend mode or render mode");
                e.initialized = false;
                return true;
            }
            catch (const std::exception &ex)
            {
                if (error) *error = ex.what();
                return false;
            }
        }

        std::string saveTrailConfig(const ECS::TrailRendererComponent &trail, int indent)
        {
            nlohmann::json t;
            t["version"] = 1;
            t["enabled"] = trail.enabled;
            t["emitting"] = trail.emitting;
            t["lifetime"] = trail.lifetime;
            t["min_vertex_distance"] = trail.min_vertex_distance;
            t["max_points"] = trail.max_points;
            t["width_start"] = trail.width_start;
            t["width_end"] = trail.width_end;
            t["texture"] = trail.texture;
            t["blend_mode"] = trail.blend_mode == ECS::BlendMode::Additive ? "additive" : "alpha";
            t["alignment"] = trailAlignmentName(trail.alignment);
            t["uv_mode"] = trailUVModeName(trail.uv_mode);
            t["tile_length"] = trail.tile_length;
            t["local_coords"] = trail.local_coords;
            t["fixed_fps"] = trail.fixed_fps;
            for (const auto &stop : trail.width_curve)
                t["width_curve"].push_back({{"time", stop.time}, {"size", stop.size}});
            for (const auto &stop : trail.color_gradient)
                t["color_gradient"].push_back({{"time", stop.time}, {"color", {stop.color.r, stop.color.g, stop.color.b, stop.color.a}}});
            return t.dump(indent);
        }

        bool loadTrailConfig(const std::string &text, ECS::TrailRendererComponent &trail, std::string *error)
        {
            try
            {
                const auto j = nlohmann::json::parse(text);
                if (!j.is_object() || j.value("version", 1) != 1)
                    throw std::runtime_error("expected trail_renderer config version 1");
                trail = ECS::TrailRendererComponent{};
                trail.enabled = j.value("enabled", true);
                trail.emitting = j.value("emitting", true);
                trail.lifetime = j.value("lifetime", 0.55f);
                trail.min_vertex_distance = j.value("min_vertex_distance", 0.04f);
                trail.max_points = j.value("max_points", 96u);
                trail.width_start = j.value("width_start", 0.28f);
                trail.width_end = j.value("width_end", 0.02f);
                trail.texture = j.value("texture", std::string("builtin:soft"));
                if (j.contains("blend_mode"))
                {
                    if (j["blend_mode"].is_string())
                    {
                        const std::string bm = lowerAscii(j["blend_mode"].get<std::string>());
                        if (bm == "additive") trail.blend_mode = ECS::BlendMode::Additive;
                        else if (bm == "alpha") trail.blend_mode = ECS::BlendMode::Alpha;
                        else throw std::runtime_error("invalid trail blend_mode");
                    }
                    else
                    {
                        const uint32_t bv = j["blend_mode"].get<uint32_t>();
                        if (bv > 1u) throw std::runtime_error("invalid trail blend_mode");
                        trail.blend_mode = (ECS::BlendMode)bv;
                    }
                }
                if (j.contains("alignment"))
                {
                    if (j["alignment"].is_string())
                    {
                        if (!parseTrailAlignment(j["alignment"].get<std::string>(), trail.alignment))
                            throw std::runtime_error("invalid trail alignment");
                    }
                    else
                    {
                        const uint32_t av = j["alignment"].get<uint32_t>();
                        if (av > (uint32_t)ECS::TrailAlignment::LocalY) throw std::runtime_error("invalid trail alignment");
                        trail.alignment = (ECS::TrailAlignment)av;
                    }
                }
                if (j.contains("uv_mode"))
                {
                    if (j["uv_mode"].is_string())
                    {
                        if (!parseTrailUVMode(j["uv_mode"].get<std::string>(), trail.uv_mode))
                            throw std::runtime_error("invalid trail uv_mode");
                    }
                    else
                    {
                        const uint32_t uv = j["uv_mode"].get<uint32_t>();
                        if (uv > (uint32_t)ECS::TrailUVMode::Tile) throw std::runtime_error("invalid trail uv_mode");
                        trail.uv_mode = (ECS::TrailUVMode)uv;
                    }
                }
                trail.tile_length = j.value("tile_length", 1.0f);
                trail.local_coords = j.value("local_coords", false);
                trail.fixed_fps = j.value("fixed_fps", 60.0f);
                trail.width_curve.clear();
                trail.color_gradient.clear();
                for (const auto &stop : j.value("width_curve", nlohmann::json::array()))
                    trail.width_curve.push_back({stop.at("time"), stop.at("size")});
                for (const auto &stop : j.value("color_gradient", nlohmann::json::array()))
                    trail.color_gradient.push_back({stop.at("time"), {stop.at("color")[0], stop.at("color")[1], stop.at("color")[2], stop.at("color")[3]}});
                sortCurve(trail.width_curve);
                sortGradient(trail.color_gradient);
                if (trail.lifetime <= 0.0f || trail.max_points < 2u || trail.max_points > 2048u ||
                    trail.min_vertex_distance <= 0.0f || trail.width_start < 0.0f || trail.width_end < 0.0f ||
                    trail.tile_length <= 0.0f)
                    throw std::runtime_error("invalid trail lifetime, max_points, distance, width or tile_length");
                trail.initialized = false;
                return true;
            }
            catch (const std::exception &ex)
            {
                if (error) *error = ex.what();
                return false;
            }
        }
    } // namespace Particles
} // namespace Genesis
