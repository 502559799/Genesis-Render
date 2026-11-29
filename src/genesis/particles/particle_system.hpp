/* Genesis Render - deterministic backend-neutral CPU particle simulation. */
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
            bool initialize(Physics::PhysicsSystem *physics = nullptr);
            void shutdown();
            void update(ECS::World &world, float delta_time) override;

            // Restart clears live particles/statistics and rewinds bursts/RNG.
            void restart(ECS::World &world, ECS::Entity entity);
            // Immediate manual burst; returns the number actually emitted.
            // It requires enabled, but deliberately ignores emitting/one_shot.
            uint32_t burst(ECS::World &world, ECS::Entity entity, uint32_t count);

            bool finished(ECS::Entity entity) const;
            bool finished(const ECS::World &world, ECS::Entity entity) const;

            static Math::Color evaluateColor(const ECS::ParticleEmitterComponent &emitter, float t);
            static float evaluateSize(const ECS::ParticleEmitterComponent &emitter, float t);

        private:
            void resetRuntime(ECS::ParticleEmitterComponent &emitter, const Math::Mat4 &transform);
            void prepare(ECS::World &world, ECS::Entity entity,
                         ECS::ParticleEmitterComponent &emitter, const Math::Mat4 &transform,
                         bool allow_prewarm);
            void step(ECS::World &world, ECS::Entity entity,
                      ECS::ParticleEmitterComponent &emitter,
                      const Math::Mat4 &previous_transform, const Math::Mat4 &transform,
                      float dt);
            uint32_t spawn(ECS::ParticleEmitterComponent &emitter, const Math::Mat4 &transform,
                           uint32_t requested, bool count_dropped);
            void kill(ECS::ParticleEmitterComponent &emitter, uint32_t index, bool expired);

            Physics::PhysicsSystem *physics_ = nullptr;
            ECS::World *world_ = nullptr; // last updated world, for finished(entity)
        };

        enum class ParticlePreset : uint32_t
        {
            Fountain = 0,
            Fire,
            Smoke,
            Sparks,
            Snow,
            Magic
        };

        const char *particlePresetName(ParticlePreset preset);
        void applyPreset(ECS::ParticleEmitterComponent &emitter, ParticlePreset preset);

        // Configuration-only JSON. Runtime particles, counters and accumulators
        // are neither written nor preserved by loadEmitterConfig.
        std::string saveEmitterConfig(const ECS::ParticleEmitterComponent &emitter, int indent = 2);
        bool loadEmitterConfig(const std::string &json, ECS::ParticleEmitterComponent &emitter,
                               std::string *error = nullptr);
    } // namespace Particles

    // Convenient alias matching the other engine-level system names.
    using ParticleSystem = Particles::ParticleSystem;
} // namespace Genesis

#endif /* __GENESIS_PARTICLE_SYSTEM_HPP__ */
