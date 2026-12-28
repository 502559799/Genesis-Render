/* Genesis Render - deterministic particle emission, CPU simulation and GPU command scheduling. */
#ifndef __GENESIS_PARTICLE_SYSTEM_HPP__
#define __GENESIS_PARTICLE_SYSTEM_HPP__

#include "particles/particle_types.hpp"

#include <cstdint>
#include <string>

namespace Genesis
{
    namespace Physics
    {
        class PhysicsSystem;
    }

    namespace Particles
    {
        class ParticleSystem : public ECS::System
        {
        public:
            ParticleSystem() = default;
            ~ParticleSystem() override = default;

            const char *name() const override { return "ParticleSystem"; }
            int32_t order() const override { return 130; }

            // physics is optional. A null pointer gives collision-free motion.
            bool initialize(Physics::PhysicsSystem *physics = nullptr, bool supports_compute = false);
            // nullptr means that the GPU path can represent this configuration.
            static const char *gpuFallbackReason(const ECS::ParticleEmitterComponent &e, bool supports_compute);
            const char *gpuFallbackReason(const ECS::ParticleEmitterComponent &e) const
            {
                return gpuFallbackReason(e, supports_compute_);
            }
            void shutdown();
            void update(ECS::World &world, float delta_time) override;

            // Restart clears live particles/statistics and rewinds bursts/RNG.
            void restart(ECS::World &world, ECS::Entity entity);
            // Restarts entity and all descendants containing emitters or trails.
            void restartHierarchy(ECS::World &world, ECS::Entity root);
            // Immediate manual burst; returns the number actually emitted.
            // It requires enabled, but deliberately ignores emitting/one_shot.
            uint32_t burst(ECS::World &world, ECS::Entity entity, uint32_t count);
            // Spawn particles at an explicit world position (used by sub-emitters & gameplay).
            uint32_t spawnAt(ECS::World &world, ECS::Entity entity, const Math::Vec3 &world_pos,
                             const Math::Vec3 &inherited_velocity, uint32_t count);
            // Clears live ribbon samples on a TrailRendererComponent (e.g. after teleport).
            void clearTrail(ECS::World &world, ECS::Entity entity);

            bool finished(ECS::Entity entity) const;
            bool finished(const ECS::World &world, ECS::Entity entity) const;
            bool finishedHierarchy(const ECS::World &world, ECS::Entity root) const;

            static Math::Color evaluateColor(const ECS::ParticleEmitterComponent &emitter, float t);
            static float evaluateSize(const ECS::ParticleEmitterComponent &emitter, float t);
            static float evaluateVelocity(const ECS::ParticleEmitterComponent &emitter, float t);
            static Math::Color evaluateTrailColor(const ECS::TrailRendererComponent &trail, float t);
            static float evaluateTrailWidth(const ECS::TrailRendererComponent &trail, float t);

        private:
            struct PendingSubSpawn
            {
                ECS::Entity source = ECS::nullEntity();
                std::string target_name;
                Math::Vec3 position = Math::Vec3(0.0f);
                Math::Vec3 velocity = Math::Vec3(0.0f);
                uint32_t count = 0;
                uint32_t depth = 0;
            };

            void resetRuntime(ECS::ParticleEmitterComponent &emitter, const Math::Mat4 &transform);
            void prepare(ECS::World &world, ECS::Entity entity,
                         ECS::ParticleEmitterComponent &emitter, const Math::Mat4 &transform,
                         bool allow_prewarm);
            void step(ECS::World &world, ECS::Entity entity,
                      ECS::ParticleEmitterComponent &emitter,
                      const Math::Mat4 &previous_transform, const Math::Mat4 &transform,
                      float dt);
            uint32_t spawn(ECS::Entity entity, ECS::ParticleEmitterComponent &emitter, const Math::Mat4 &transform,
                           uint32_t requested, bool count_dropped,
                           const Math::Vec3 *override_pos = nullptr,
                           const Math::Vec3 *inherited_velocity = nullptr,
                           uint32_t sub_depth = 0);
            void kill(ECS::Entity entity, ECS::ParticleEmitterComponent &emitter, uint32_t index,
                      bool expired, uint32_t sub_depth = 0);
            void queueSubEmitters(ECS::Entity source, ECS::ParticleEmitterComponent &emitter,
                                  ECS::SubEmitterTrigger trigger, const ECS::Particle &p, uint32_t depth);
            void flushSubSpawns(ECS::World &world);
            void updateTrails(ECS::World &world, float delta_time);
            void resetTrailRuntime(ECS::TrailRendererComponent &trail, const Math::Mat4 &transform);
            void stepTrail(ECS::TrailRendererComponent &trail, const Math::Mat4 &previous_transform,
                           const Math::Mat4 &transform, float dt);

            bool supports_compute_ = false;
            Physics::PhysicsSystem *physics_ = nullptr;
            ECS::World *world_ = nullptr; // last updated world, for finished(entity)
            std::vector<PendingSubSpawn> pending_sub_spawns_;
        };

        enum class ParticlePreset : uint32_t
        {
            Fountain = 0,
            Fire,
            Smoke,
            Sparks,
            Snow,
            Magic,
            Explosion,
            Trail,
            SkillNova,
            HitImpact,
        };

        constexpr uint32_t kParticlePresetCount = 10;
        const char *particlePresetName(ParticlePreset preset);
        bool parseParticlePreset(const std::string &name, ParticlePreset &out);
        void applyPreset(ECS::ParticleEmitterComponent &emitter, ParticlePreset preset);

        enum class TrailPreset : uint32_t
        {
            EnergyRibbon = 0,
            FireTrail,
            BladeSlash,
            SmokeWake,
        };
        constexpr uint32_t kTrailPresetCount = 4;
        const char *trailPresetName(TrailPreset preset);
        void applyTrailPreset(ECS::TrailRendererComponent &trail, TrailPreset preset);

        const char *particleRenderModeName(ECS::ParticleRenderMode mode);
        bool parseParticleRenderMode(const std::string &name, ECS::ParticleRenderMode &out);
        const char *subEmitterTriggerName(ECS::SubEmitterTrigger trigger);
        bool parseSubEmitterTrigger(const std::string &name, ECS::SubEmitterTrigger &out);
        const char *trailAlignmentName(ECS::TrailAlignment alignment);
        bool parseTrailAlignment(const std::string &name, ECS::TrailAlignment &out);
        const char *trailUVModeName(ECS::TrailUVMode mode);
        bool parseTrailUVMode(const std::string &name, ECS::TrailUVMode &out);

        // Configuration-only JSON. Runtime particles, counters and accumulators
        // are neither written nor preserved by loadEmitterConfig.
        std::string saveEmitterConfig(const ECS::ParticleEmitterComponent &emitter, int indent = 2);
        bool loadEmitterConfig(const std::string &json, ECS::ParticleEmitterComponent &emitter,
                               std::string *error = nullptr);

        std::string saveTrailConfig(const ECS::TrailRendererComponent &trail, int indent = 2);
        bool loadTrailConfig(const std::string &json, ECS::TrailRendererComponent &trail,
                             std::string *error = nullptr);
    } // namespace Particles

    // Convenient alias matching the other engine-level system names.
    using ParticleSystem = Particles::ParticleSystem;
} // namespace Genesis

#endif /* __GENESIS_PARTICLE_SYSTEM_HPP__ */
