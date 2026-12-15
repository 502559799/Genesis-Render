/*
 * Genesis Render - ECS AudioSystem (order 105)
 *
 * Runs immediately after TransformSystem (order 100) and before
 * ParticleSystem (order 130) & RenderSystem (order 200), guaranteeing:
 *   1. Up-to-date world matrices for 3D Listener, 2D/3D Players, and Doppler;
 *   2. Exact lockstep audio mixing in headless / fixed-dt recording modes;
 *   3. Zero-frame-lag audio-reactive particle modulation & beat burst emission.
 */
#ifndef __GENESIS_AUDIO_SYSTEM_HPP__
#define __GENESIS_AUDIO_SYSTEM_HPP__

#include "audio/audio_components.hpp"
#include "audio/audio_server.hpp"
#include "ecs/ecs.hpp"

#include <unordered_map>

namespace Genesis
{
    namespace Particles
    {
        class ParticleSystem;
    }

    namespace Audio
    {
        class AudioSystem final : public ECS::System
        {
        public:
            AudioSystem() = default;
            ~AudioSystem() override { shutdown(); }

            const char *name() const override { return "AudioSystem"; }
            int32_t order() const override { return 105; }

            bool initialize(AudioServer *server, Particles::ParticleSystem *particles = nullptr, ECS::World *world = nullptr);
            void shutdown();

            void update(ECS::World &world, float delta_time) override;

            AudioServer *server() const { return server_; }

        private:
            struct OwnedVoices
            {
                VoiceId global_voice = kInvalidVoiceId;
                VoiceId voice_2d = kInvalidVoiceId;
                VoiceId voice_3d = kInvalidVoiceId;
            };

            void syncListeners(ECS::World &world, float dt);
            template <typename Player, typename Configure>
            void syncPlayer(ECS::Entity entity, Player &player, VoiceId OwnedVoices::*slot, Configure configure);
            void syncPlayers1D(ECS::World &world);
            void syncPlayers2D(ECS::World &world);
            void syncPlayers3D(ECS::World &world, float dt);
            void cleanupOrphanVoices(ECS::World &world);
            void updateAudioReactive(ECS::World &world, float dt);
            void remapWorldBusNames(const std::string &old_name, const std::string &new_name);

            AudioServer *server_ = nullptr;
            Particles::ParticleSystem *particles_ = nullptr;
            ECS::World *bound_world_ = nullptr;
            std::unordered_map<uint64_t, OwnedVoices> entity_voices_;
        };

    } // namespace Audio
} // namespace Genesis

#endif /* __GENESIS_AUDIO_SYSTEM_HPP__ */
