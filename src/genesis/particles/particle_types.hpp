/*
 * Genesis Render - backend-neutral 3D CPU particle data.
 *
 * Renderer contract: particles[0, alive_count) are live and densely packed.
 * position/previous_position are WORLD SPACE, including when local_coords is
 * true; color is straight (not premultiplied) RGBA and size is in world units.
 * local_coords makes existing particles follow the emitter's TRS each fixed
 * step.  No ParticleSystem pointer or renderer-specific type is required.
 */
#ifndef __GENESIS_PARTICLE_TYPES_HPP__
#define __GENESIS_PARTICLE_TYPES_HPP__

#include "ecs/ecs.hpp"
#include "foundation_layer/math/math.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace Genesis
{
    namespace ECS
    {
        enum class EmissionShape : uint32_t
        {
            Point = 0,
            Sphere,
            SphereSurface,
            Box,
            Cone,
            Ring,
        };

        enum class BlendMode : uint32_t
        {
            Alpha = 0,
            Additive,
        };

        struct Particle
        {
            Math::Vec3 position = Math::Vec3(0.0f);
            Math::Vec3 previous_position = Math::Vec3(0.0f);
            Math::Vec3 velocity = Math::Vec3(0.0f);
            Math::Color color = Math::Color::white();
            float size = 1.0f;
            float age = 0.0f;
            float lifetime = 1.0f;
            float rotation = 0.0f;          // radians, for billboard roll
            float angular_velocity = 0.0f; // radians / second
            bool alive = false;
            uint32_t seed = 0;
            uint64_t id = 0;
        };

        struct ParticleGradientStop
        {
            float time = 0.0f; // normalized lifetime [0, 1]
            Math::Color color = Math::Color::white();
        };
        using ParticleColorStop = ParticleGradientStop;

        struct ParticleSizeStop
        {
            float time = 0.0f; // normalized lifetime [0, 1]
            float size = 1.0f; // multiplier of base_size
        };

        struct ParticleBurst
        {
            float time = 0.0f;       // seconds since (re)start
            uint32_t count = 0;
            uint32_t cycles = 1;     // total firings; 0 = unlimited
            float interval = 0.0f;   // seconds; <= 0 means a single firing
        };

        struct ParticleBurstState
        {
            double next_time = 0.0;
            uint32_t cycles_completed = 0;
        };

        struct ParticleEmitterComponent
        {
            static constexpr const char *kComponentName = "Particles";

            // Configuration. Angles are degrees; extents are box half-extents.
            bool enabled = true;
            bool emitting = true;
            uint32_t capacity = 1024;
            float emission_rate = 10.0f; // particles / second
            float lifetime_min = 1.0f;
            float lifetime_max = 1.0f;
            float speed_min = 1.0f;
            float speed_max = 1.0f;
            Math::Vec3 direction = Math::Vec3(0.0f, 1.0f, 0.0f);
            float spread = 0.0f; // full cone angle for non-Cone shapes
            Math::Vec3 gravity = Math::Vec3(0.0f);
            float damping = 0.0f;               // non-negative linear damping / second
            float turbulence = 0.0f;            // curl-like sinusoidal velocity field strength
            float turbulence_frequency = 1.5f;  // spatial/temporal frequency of turbulence
            float angular_velocity = 0.0f;
            EmissionShape shape = EmissionShape::Point;
            Math::Vec3 shape_extents = Math::Vec3(0.5f);
            float shape_radius = 1.0f;
            float shape_angle = 30.0f; // full Cone angle
            bool local_coords = false;
            bool one_shot = false; // emit capacity once, then finish after expiry
            float prewarm = 0.0f;  // seconds simulated on first update/restart
            uint32_t seed = 1;
            float fixed_fps = 60.0f;
            std::vector<ParticleGradientStop> color_gradient;
            std::vector<ParticleSizeStop> size_curve;
            float base_size = 1.0f;
            std::string texture;
            BlendMode blend_mode = BlendMode::Alpha;
            bool additive = false; // legacy/convenience alias for blend_mode
            bool collision_enabled = false;
            float collision_radius = 0.05f;
            float bounce = 0.5f;
            float friction = 0.0f; // tangent velocity removed on impact [0, 1]
            bool kill_on_collision = false;
            std::vector<ParticleBurst> bursts;

            // Public runtime. The system reserves/resizes particles to capacity
            // and performs no per-particle allocation during steady updates.
            std::vector<Particle> particles;
            uint32_t alive_count = 0;
            uint64_t emitted = 0;
            uint64_t collisions = 0;
            uint64_t expired = 0;
            uint64_t dropped = 0; // emissions rejected because the pool was full
            uint64_t fixed_steps = 0;
            double emission_accumulator = 0.0;
            double time_accumulator = 0.0;
            double simulation_time = 0.0;
            uint64_t rng_state = 0;
            uint64_t next_particle_id = 0;
            bool initialized = false;
            bool one_shot_fired = false;
            float prewarm_remaining = 0.0f;
            Math::Mat4 emitter_transform = Math::Mat4::identity();
            std::vector<ParticleBurstState> burst_states;
        };
    } // namespace ECS
} // namespace Genesis

#endif /* __GENESIS_PARTICLE_TYPES_HPP__ */
