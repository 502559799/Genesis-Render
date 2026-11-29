#include "particles/particle_system.hpp"

#include "external/json.hpp"
#include "physics/physics.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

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
        }

        Math::Color ParticleSystem::evaluateColor(const ECS::ParticleEmitterComponent &emitter, float t)
        {
            if (emitter.color_gradient.empty()) return Math::Color::white();
            t = Math::saturate(t);
            const auto &stops = emitter.color_gradient;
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

        float ParticleSystem::evaluateSize(const ECS::ParticleEmitterComponent &emitter, float t)
        {
            if (emitter.size_curve.empty()) return std::max(0.0f, emitter.base_size);
            t = Math::saturate(t);
            const auto &stops = emitter.size_curve;
            float scale = stops.back().size;
            if (t <= stops.front().time) scale = stops.front().size;
            else
            {
                for (size_t i = 1; i < stops.size(); ++i)
                {
                    if (t > stops[i].time) continue;
                    const auto &a = stops[i - 1];
                    const auto &b = stops[i];
                    scale = Math::lerpf(a.size, b.size, Math::saturate((t - a.time) / std::max(1e-6f, b.time - a.time)));
                    break;
                }
            }
            return std::max(0.0f, emitter.base_size * scale);
        }

        bool ParticleSystem::initialize(Physics::PhysicsSystem *physics)
        {
            physics_ = physics;
            return true;
        }

        void ParticleSystem::shutdown()
        {
            world_ = nullptr;
            physics_ = nullptr;
        }

        void ParticleSystem::resetRuntime(ECS::ParticleEmitterComponent &e, const Math::Mat4 &transform)
        {
            e.particles.assign(std::max(1u, e.capacity), ECS::Particle{});
            e.alive_count = 0;
            e.emitted = e.collisions = e.expired = e.dropped = e.fixed_steps = 0;
            e.emission_accumulator = e.time_accumulator = e.simulation_time = 0.0;
            e.rng_state = e.seed ? e.seed : 1;
            e.next_particle_id = 0;
            e.one_shot_fired = false;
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
            if (!e.initialized || e.particles.size() != std::max(1u, e.capacity)) resetRuntime(e, transform);
            if (!allow_prewarm || e.prewarm_remaining <= 0.0f) return;
            const float seconds = std::min(e.prewarm_remaining, 60.0f);
            e.prewarm_remaining = 0.0f;
            const float step_dt = 1.0f / Math::clampf(e.fixed_fps, 1.0f, 240.0f);
            const uint32_t steps = std::min(14400u, (uint32_t)std::ceil(seconds / step_dt));
            for (uint32_t i = 0; i < steps; ++i) step(world, entity, e, transform, transform, step_dt);
            e.time_accumulator = 0.0;
        }

        uint32_t ParticleSystem::spawn(ECS::ParticleEmitterComponent &e, const Math::Mat4 &transform,
                                       uint32_t requested, bool count_dropped)
        {
            uint32_t created = 0;
            for (; created < requested; ++created)
            {
                if (e.alive_count >= e.particles.size() || e.alive_count >= e.capacity)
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
                ECS::Particle &p = e.particles[e.alive_count++];
                p = ECS::Particle{};
                p.position = transform.transformPoint(local_position);
                p.previous_position = p.position;
                p.velocity = world_direction * speed;
                p.lifetime = Math::lerpf(std::max(0.001f, e.lifetime_min),
                                         std::max(std::max(0.001f, e.lifetime_min), e.lifetime_max), random01(e));
                p.age = 0.0f;
                p.size = evaluateSize(e, 0.0f);
                p.color = evaluateColor(e, 0.0f);
                p.angular_velocity = e.angular_velocity * (random01(e) * 2.0f - 1.0f);
                p.rotation = random01(e) * Math::TWO_PI;
                p.alive = true;
                p.seed = (uint32_t)e.rng_state;
                p.id = e.next_particle_id++;
                ++e.emitted;
            }
            return created;
        }

        void ParticleSystem::kill(ECS::ParticleEmitterComponent &e, uint32_t index, bool expired)
        {
            if (index >= e.alive_count) return;
            const uint32_t last = e.alive_count - 1;
            if (index != last) std::swap(e.particles[index], e.particles[last]);
            e.particles[last].alive = false;
            --e.alive_count;
            if (expired) ++e.expired;
        }

        void ParticleSystem::step(ECS::World &world, ECS::Entity entity, ECS::ParticleEmitterComponent &e,
                                  const Math::Mat4 &previous_transform, const Math::Mat4 &transform, float dt)
        {
            (void)entity;
            if (e.local_coords)
            {
                const Math::Mat4 delta = transform * previous_transform.inversed();
                for (uint32_t i = 0; i < e.alive_count; ++i)
                {
                    e.particles[i].position = delta.transformPoint(e.particles[i].position);
                    e.particles[i].previous_position = delta.transformPoint(e.particles[i].previous_position);
                    e.particles[i].velocity = delta.transformDirection(e.particles[i].velocity);
                }
            }

            if (e.emitting)
            {
                if (e.one_shot && !e.one_shot_fired)
                {
                    spawn(e, transform, e.capacity, true);
                    e.one_shot_fired = true;
                }
                else if (!e.one_shot)
                {
                    e.emission_accumulator += std::max(0.0, (double)e.emission_rate * dt);
                    const uint32_t count = (uint32_t)std::floor(e.emission_accumulator);
                    if (count)
                    {
                        e.emission_accumulator -= count;
                        spawn(e, transform, count, true);
                    }
                }
                if (e.burst_states.size() != e.bursts.size())
                {
                    const size_t previous_size = e.burst_states.size();
                    e.burst_states.resize(e.bursts.size());
                    for (size_t index = previous_size; index < e.bursts.size(); ++index)
                        e.burst_states[index].next_time = e.simulation_time + std::max(0.0f, e.bursts[index].time);
                }
                const double end_time = e.simulation_time + dt;
                for (size_t i = 0; i < e.bursts.size(); ++i)
                {
                    auto &state = e.burst_states[i];
                    const auto &burst = e.bursts[i];
                    uint32_t guard = 0;
                    while (state.next_time <= end_time + 1e-9 &&
                           (burst.cycles == 0 || state.cycles_completed < burst.cycles) && guard++ < 1024)
                    {
                        spawn(e, transform, burst.count, true);
                        ++state.cycles_completed;
                        state.next_time += std::max(0.001f, burst.interval);
                    }
                }
            }

            uint32_t i = 0;
            while (i < e.alive_count)
            {
                ECS::Particle &p = e.particles[i];
                p.age += dt;
                if (p.age >= p.lifetime || !finite3(p.position) || !finite3(p.velocity))
                {
                    kill(e, i, true);
                    continue;
                }
                p.previous_position = p.position;
                p.velocity += e.gravity * dt;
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
                Math::Vec3 proposed = p.position + p.velocity * dt;
                if (e.collision_enabled && physics_)
                {
                    Physics::SweepHit hit;
                    if (physics_->sweepSphere(world, p.position, proposed, std::max(0.0f, e.collision_radius), hit))
                    {
                        ++e.collisions;
                        if (e.kill_on_collision)
                        {
                            kill(e, i, false);
                            continue;
                        }
                        p.position = hit.point + hit.normal * (std::max(0.0f, e.collision_radius) + 1e-3f);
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
                const float normalized_age = Math::saturate(p.age / std::max(0.001f, p.lifetime));
                p.color = evaluateColor(e, normalized_age);
                p.size = evaluateSize(e, normalized_age);
                p.rotation += p.angular_velocity * dt;
                ++i;
            }
            e.simulation_time += dt;
            ++e.fixed_steps;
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
                if (steps >= 4096) e.time_accumulator = 0.0;
                if (steps > 0) e.emitter_transform = transform;
            });
        }

        void ParticleSystem::restart(ECS::World &world, ECS::Entity entity)
        {
            ECS::ParticleEmitterComponent *e = world.getComponent<ECS::ParticleEmitterComponent>(entity);
            if (!e) return;
            const ECS::TransformComponent *t = world.getComponent<ECS::TransformComponent>(entity);
            const Math::Mat4 transform = t ? t->world_matrix : Math::Mat4::identity();
            resetRuntime(*e, transform);
            prepare(world, entity, *e, transform, true);
        }

        uint32_t ParticleSystem::burst(ECS::World &world, ECS::Entity entity, uint32_t count)
        {
            ECS::ParticleEmitterComponent *e = world.getComponent<ECS::ParticleEmitterComponent>(entity);
            if (!e || !e->enabled) return 0;
            const ECS::TransformComponent *t = world.getComponent<ECS::TransformComponent>(entity);
            const Math::Mat4 transform = t ? t->world_matrix : Math::Mat4::identity();
            prepare(world, entity, *e, transform, false);
            return spawn(*e, transform, count, true);
        }

        bool ParticleSystem::finished(const ECS::World &world, ECS::Entity entity) const
        {
            const ECS::ParticleEmitterComponent *e = world.getComponent<ECS::ParticleEmitterComponent>(entity);
            if (!e || !e->one_shot || !e->one_shot_fired || e->alive_count) return false;
            for (size_t i = 0; i < e->bursts.size() && i < e->burst_states.size(); ++i)
                if (e->bursts[i].cycles == 0 || e->burst_states[i].cycles_completed < e->bursts[i].cycles) return false;
            return true;
        }

        bool ParticleSystem::finished(ECS::Entity entity) const
        {
            return world_ && finished(*world_, entity);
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
            }
            return "Fountain";
        }

        void applyPreset(ECS::ParticleEmitterComponent &e, ParticlePreset preset)
        {
            const std::string prev_texture = e.texture;
            const uint32_t prev_seed = e.seed;
            e = ECS::ParticleEmitterComponent();
            e.seed = prev_seed ? prev_seed : 1u;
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
            }
        }

        std::string saveEmitterConfig(const ECS::ParticleEmitterComponent &e, int indent)
        {
            nlohmann::json j;
            j["version"] = 1;
            j["enabled"] = e.enabled; j["emitting"] = e.emitting; j["capacity"] = e.capacity;
            j["emission_rate"] = e.emission_rate; j["lifetime_min"] = e.lifetime_min; j["lifetime_max"] = e.lifetime_max;
            j["speed_min"] = e.speed_min; j["speed_max"] = e.speed_max;
            j["direction"] = {e.direction.x, e.direction.y, e.direction.z};
            j["spread"] = e.spread; j["gravity"] = {e.gravity.x, e.gravity.y, e.gravity.z};
            j["damping"] = e.damping;
            j["turbulence"] = e.turbulence; j["turbulence_frequency"] = e.turbulence_frequency;
            j["angular_velocity"] = e.angular_velocity;
            j["shape"] = (uint32_t)e.shape; j["shape_extents"] = {e.shape_extents.x, e.shape_extents.y, e.shape_extents.z};
            j["shape_radius"] = e.shape_radius; j["shape_angle"] = e.shape_angle;
            j["local_coords"] = e.local_coords; j["one_shot"] = e.one_shot; j["prewarm"] = e.prewarm;
            j["seed"] = e.seed; j["fixed_fps"] = e.fixed_fps; j["base_size"] = e.base_size;
            j["texture"] = e.texture; j["blend_mode"] = (uint32_t)e.blend_mode; j["additive"] = e.additive;
            j["collision_enabled"] = e.collision_enabled; j["collision_radius"] = e.collision_radius;
            j["bounce"] = e.bounce; j["friction"] = e.friction; j["kill_on_collision"] = e.kill_on_collision;
            for (const auto &stop : e.color_gradient)
                j["color_gradient"].push_back({{"time", stop.time}, {"color", {stop.color.r, stop.color.g, stop.color.b, stop.color.a}}});
            for (const auto &stop : e.size_curve) j["size_curve"].push_back({{"time", stop.time}, {"size", stop.size}});
            for (const auto &burst : e.bursts)
                j["bursts"].push_back({{"time", burst.time}, {"count", burst.count}, {"cycles", burst.cycles}, {"interval", burst.interval}});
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
                e.capacity = j.value("capacity", 1024u); e.emission_rate = j.value("emission_rate", 10.0f);
                e.lifetime_min = j.value("lifetime_min", 1.0f); e.lifetime_max = j.value("lifetime_max", 1.0f);
                e.speed_min = j.value("speed_min", 1.0f); e.speed_max = j.value("speed_max", 1.0f);
                vec3("direction", e.direction); vec3("gravity", e.gravity); vec3("shape_extents", e.shape_extents);
                e.spread = j.value("spread", 0.0f); e.damping = j.value("damping", 0.0f);
                e.turbulence = j.value("turbulence", 0.0f);
                e.turbulence_frequency = j.value("turbulence_frequency", 1.5f);
                e.angular_velocity = j.value("angular_velocity", 0.0f); e.shape = (ECS::EmissionShape)j.value("shape", 0u);
                e.shape_radius = j.value("shape_radius", 1.0f); e.shape_angle = j.value("shape_angle", 30.0f);
                e.local_coords = j.value("local_coords", false); e.one_shot = j.value("one_shot", false);
                e.prewarm = j.value("prewarm", 0.0f); e.seed = j.value("seed", 1u); e.fixed_fps = j.value("fixed_fps", 60.0f);
                e.base_size = j.value("base_size", 1.0f); e.texture = j.value("texture", "");
                e.blend_mode = (ECS::BlendMode)j.value("blend_mode", 0u); e.additive = j.value("additive", false);
                e.collision_enabled = j.value("collision_enabled", false); e.collision_radius = j.value("collision_radius", 0.05f);
                e.bounce = j.value("bounce", 0.5f); e.friction = j.value("friction", 0.0f);
                e.kill_on_collision = j.value("kill_on_collision", false);
                e.color_gradient.clear(); e.size_curve.clear(); e.bursts.clear();
                for (const auto &stop : j.value("color_gradient", nlohmann::json::array()))
                    e.color_gradient.push_back({stop.at("time"), {stop.at("color")[0], stop.at("color")[1], stop.at("color")[2], stop.at("color")[3]}});
                for (const auto &stop : j.value("size_curve", nlohmann::json::array()))
                    e.size_curve.push_back({stop.at("time"), stop.at("size")});
                for (const auto &burst : j.value("bursts", nlohmann::json::array()))
                    e.bursts.push_back({burst.at("time"), burst.at("count"), burst.at("cycles"), burst.at("interval")});
                if (!e.capacity || e.capacity > 1000000 || e.lifetime_min <= 0.0f || e.lifetime_max < e.lifetime_min ||
                    (uint32_t)e.shape > (uint32_t)ECS::EmissionShape::Ring || (uint32_t)e.blend_mode > 1)
                    throw std::runtime_error("invalid capacity, lifetime, shape or blend mode");
                e.initialized = false;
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
