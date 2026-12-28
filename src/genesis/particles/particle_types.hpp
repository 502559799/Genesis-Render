/*
 * Genesis Render - backend-neutral 3D particle data.
 *
 * CPU contract: particles[0, alive_count) are live and densely packed.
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

        enum class ParticleRenderMode : uint32_t
        {
            Billboard = 0,
            StretchedBillboard,
            HorizontalBillboard,
            VerticalBillboard,
            Mesh,
        };

        enum class SubEmitterTrigger : uint32_t
        {
            OnBirth = 0,
            OnCollision,
            OnDeath,
        };

        enum class TrailAlignment : uint32_t
        {
            View = 0,
            WorldUp,
            LocalY,
        };

        enum class TrailUVMode : uint32_t
        {
            Stretch = 0,
            Tile,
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
            uint32_t frame_offset = 0;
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

        struct ParticleSubEmitter
        {
            SubEmitterTrigger trigger = SubEmitterTrigger::OnDeath;
            std::string target;              // target entity name in the same World
            uint32_t count = 8;
            float probability = 1.0f;        // [0, 1]
            float inherit_velocity = 0.0f;   // fraction of parent velocity inherited [0, 2]
        };

        struct ParticleTrailSample
        {
            Math::Vec3 position = Math::Vec3(0.0f);
            float age = 0.0f;
            float size = 0.1f;
            Math::Color color = Math::Color::white();
        };

        // GPU simulation keeps only spawn commands, per-step forces and expiry
        // deadlines here. Live positions and velocities stay on the device.
        struct ParticleBirth
        {
            Math::Vec4 position, velocity_life, spin;
            uint32_t first_step, life_steps, seed, pad;
        };

        struct ParticleForces
        {
            Math::Vec4 gravity_damping, origin_radial, axis_vortex, noise;
        };

        struct ParticleStream
        {
            uint64_t id = 0;
            uint32_t capacity = 0;
            float fps = 0;
            bool discard_previous = false;
            std::vector<ParticleBirth> births;
            std::vector<ParticleForces> steps;
            std::vector<uint64_t> deadlines; // min heap, one per live particle

            // Copies (e.g. duplicated nodes) must never alias a live GPU stream.
            ParticleStream() = default;
            ParticleStream(const ParticleStream &) {}
            ParticleStream &operator=(const ParticleStream &) { return *this = ParticleStream{}; }
            ParticleStream(ParticleStream &&) noexcept = default;
            ParticleStream &operator=(ParticleStream &&) noexcept = default;
        };

        struct ParticleEmitterComponent
        {
            static constexpr const char *kComponentName = "Particles";

            // Configuration. Angles are degrees; extents are box half-extents.
            bool enabled = true;
            bool emitting = true;
            bool gpu_simulation = false; // opt in, existing assets retain CPU simulation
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
            float radial_acceleration = 0.0f;   // outward (+) or inward (-) acceleration from emitter center
            float vortex_strength = 0.0f;       // tangential swirl acceleration around emitter local Y axis
            float angular_velocity = 0.0f;
            float start_rotation_min = 0.0f;    // degrees
            float start_rotation_max = 360.0f;  // degrees
            EmissionShape shape = EmissionShape::Point;
            Math::Vec3 shape_extents = Math::Vec3(0.5f);
            float shape_radius = 1.0f;
            float shape_angle = 30.0f; // full Cone angle
            bool local_coords = false;
            bool one_shot = false; // emit capacity once, then finish after expiry
            float prewarm = 0.0f;  // seconds simulated on first update/restart
            float start_delay = 0.0f; // seconds before emission & bursts begin
            float duration = 0.0f;    // <= 0 means infinite; > 0 limits active emission cycle
            bool looping = true;      // repeats emission & bursts every duration when duration > 0
            uint32_t seed = 1;
            float fixed_fps = 60.0f;
            std::vector<ParticleGradientStop> color_gradient;
            std::vector<ParticleSizeStop> size_curve;
            std::vector<ParticleSizeStop> velocity_curve;
            float base_size = 1.0f;
            std::string texture;
            BlendMode blend_mode = BlendMode::Alpha;
            bool additive = false; // legacy/convenience alias for blend_mode
            ParticleRenderMode render_mode = ParticleRenderMode::Billboard;
            std::string mesh_source; // named MeshInstance3D, empty selects a unit cube
            float soft_distance = 0.0f; // eye-space intersection fade, zero keeps hardware depth testing
            float velocity_stretch = 0.08f; // extra length per world-unit/s in StretchedBillboard
            float length_scale = 1.0f;      // minimum length multiplier in StretchedBillboard
            uint32_t sheet_columns = 1;
            uint32_t sheet_rows = 1;
            float sheet_fps = 0.0f;         // 0 = advance over normalized lifetime; >0 = fixed FPS
            bool sheet_random_start = false;
            bool trail_enabled = false;
            uint32_t trail_segments = 8;    // max history points per particle [2..32]
            float trail_lifetime = 0.35f;
            float trail_width_scale = 0.55f;
            float trail_min_distance = 0.04f;
            bool collision_enabled = false;
            float collision_radius = 0.05f;
            float bounce = 0.5f;
            float friction = 0.0f; // tangent velocity removed on impact [0, 1]
            bool kill_on_collision = false;
            std::vector<ParticleBurst> bursts;
            std::vector<ParticleSubEmitter> sub_emitters;
            std::string vfx_asset; // optional source .vfx.json path

            // Only CPU emitters store full particles. Both paths expose the same live count.
            ParticleStream gpu;
            bool gpu_failed = false;
            std::vector<Particle> particles;
            std::vector<ParticleTrailSample> trail_samples;
            std::vector<uint32_t> trail_counts;
            uint32_t trail_stride = 0;
            uint32_t alive_count = 0;
            uint64_t emitted = 0;
            uint64_t sub_emitted = 0;
            uint64_t collisions = 0;
            uint64_t expired = 0;
            uint64_t dropped = 0; // emissions rejected because the pool was full
            uint64_t fixed_steps = 0;
            double emission_accumulator = 0.0;
            double time_accumulator = 0.0;
            double simulation_time = 0.0;
            double cycle_time = 0.0;
            uint64_t rng_state = 0;
            uint64_t next_particle_id = 0;
            bool initialized = false;
            bool one_shot_fired = false;
            bool duration_completed = false;
            float prewarm_remaining = 0.0f;
            Math::Mat4 emitter_transform = Math::Mat4::identity();
            std::vector<ParticleBurstState> burst_states;
        };

        struct TrailPoint
        {
            Math::Vec3 position = Math::Vec3(0.0f);
            Math::Vec3 up = Math::Vec3(0.0f, 1.0f, 0.0f);
            float age = 0.0f;
            float distance = 0.0f;
        };

        // World-space ribbon trail attached to a moving entity (weapons, projectiles, spells).
        struct TrailRendererComponent
        {
            static constexpr const char *kComponentName = "TrailRenderer";

            bool enabled = true;
            bool emitting = true;
            float lifetime = 0.55f;
            float min_vertex_distance = 0.04f;
            uint32_t max_points = 96;
            float width_start = 0.28f;
            float width_end = 0.02f;
            std::vector<ParticleSizeStop> width_curve;
            std::vector<ParticleGradientStop> color_gradient;
            std::string texture = "builtin:soft";
            BlendMode blend_mode = BlendMode::Additive;
            TrailAlignment alignment = TrailAlignment::View;
            TrailUVMode uv_mode = TrailUVMode::Stretch;
            float tile_length = 1.0f;
            bool local_coords = false;
            float fixed_fps = 60.0f;

            // Runtime state (never serialized).
            std::vector<TrailPoint> points; // newest at index 0, oldest at back()
            double time_accumulator = 0.0;
            double simulation_time = 0.0;
            float total_distance = 0.0f;
            uint64_t fixed_steps = 0;
            Math::Mat4 last_transform = Math::Mat4::identity();
            bool initialized = false;
        };
    } // namespace ECS
} // namespace Genesis

#endif /* __GENESIS_PARTICLE_TYPES_HPP__ */
