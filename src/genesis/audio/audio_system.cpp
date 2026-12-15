/*
 * Genesis Render - ECS AudioSystem implementation
 */
#include "audio/audio_system.hpp"
#include "ecs/components.hpp"
#include "particles/particle_system.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Genesis
{
    namespace Audio
    {
        namespace
        {
            uint64_t entityKey(ECS::Entity e)
            {
                return (static_cast<uint64_t>(e.generation) << 32) | static_cast<uint64_t>(e.id);
            }

            ECS::Entity entityFromKey(uint64_t k)
            {
                ECS::Entity e;
                e.id = static_cast<ECS::EntityId>(k & 0xFFFFFFFFull);
                e.generation = static_cast<uint32_t>(k >> 32);
                return e;
            }

            template <typename Player>
            void refreshPlayers(ECS::World &world, AudioServer &server)
            {
                world.each<Player>([&](ECS::Entity, Player &c)
                {
                    if (c.runtime_voice == kInvalidVoiceId) return;
                    if (server.isPlaying(c.runtime_voice, &c.playback_position)) return;
                    c.runtime_voice = kInvalidVoiceId;
                    c.playing = false;
                    c.playback_position = 0.0;
                });
            }

            template <typename Player>
            void releaseOrphan(ECS::World &world, ECS::Entity entity, VoiceId &id, AudioServer &server)
            {
                if (id == kInvalidVoiceId) return;
                // A component can be removed and re-added to the same entity between updates.
                const auto *player = world.getComponent<Player>(entity);
                if (player && player->runtime_voice == id) return;
                server.stop(id);
                id = kInvalidVoiceId;
            }
        } // namespace

        bool AudioSystem::initialize(AudioServer *server, Particles::ParticleSystem *particles, ECS::World *world)
        {
            server_ = server;
            particles_ = particles;
            bound_world_ = world;
            entity_voices_.clear();

            if (server_)
            {
                server_->addBusRemapCallback([this](const std::string &old_name, const std::string &new_name)
                                             { remapWorldBusNames(old_name, new_name); });
            }
            return server_ != nullptr;
        }

        void AudioSystem::shutdown()
        {
            if (server_)
            {
                for (const auto &kv : entity_voices_)
                {
                    if (kv.second.global_voice != kInvalidVoiceId) server_->stop(kv.second.global_voice);
                    if (kv.second.voice_2d != kInvalidVoiceId) server_->stop(kv.second.voice_2d);
                    if (kv.second.voice_3d != kInvalidVoiceId) server_->stop(kv.second.voice_3d);
                }
            }
            entity_voices_.clear();
            bound_world_ = nullptr;
            particles_ = nullptr;
            server_ = nullptr;
        }

        void AudioSystem::remapWorldBusNames(const std::string &old_name, const std::string &new_name)
        {
            if (!bound_world_ || old_name.empty() || new_name.empty() || old_name == new_name) return;

            bound_world_->each<ECS::AudioStreamPlayerComponent>(
                [&](ECS::Entity, ECS::AudioStreamPlayerComponent &c)
                {
                    if (c.bus == old_name) c.bus = new_name;
                });
            bound_world_->each<ECS::AudioStreamPlayer2DComponent>(
                [&](ECS::Entity, ECS::AudioStreamPlayer2DComponent &c)
                {
                    if (c.bus == old_name) c.bus = new_name;
                });
            bound_world_->each<ECS::AudioStreamPlayer3DComponent>(
                [&](ECS::Entity, ECS::AudioStreamPlayer3DComponent &c)
                {
                    if (c.bus == old_name) c.bus = new_name;
                });
            bound_world_->each<ECS::AudioReactiveComponent>(
                [&](ECS::Entity, ECS::AudioReactiveComponent &c)
                {
                    if (c.bus == old_name) c.bus = new_name;
                });
        }

        void AudioSystem::update(ECS::World &world, float delta_time)
        {
            if (!server_ || !server_->isInitialized()) return;
            bound_world_ = &world;

            const float safe_dt = std::max(0.0f, delta_time);
            cleanupOrphanVoices(world);
            syncListeners(world, safe_dt);
            syncPlayers1D(world);
            syncPlayers2D(world);
            syncPlayers3D(world, safe_dt);

            // In deterministic mode (headless / --fixed-dt / unit tests), advance
            // the mixer in exact lockstep right now so spectrum & beats update for this frame!
            if (server_->isDeterministic() && safe_dt > 0.0f)
            {
                server_->stepDeterministic(static_cast<double>(safe_dt));
            }

            // Also catch voices that finished during this frame's mix.
            refreshPlayers<ECS::AudioStreamPlayerComponent>(world, *server_);
            refreshPlayers<ECS::AudioStreamPlayer2DComponent>(world, *server_);
            refreshPlayers<ECS::AudioStreamPlayer3DComponent>(world, *server_);

            updateAudioReactive(world, safe_dt);
        }

        void AudioSystem::cleanupOrphanVoices(ECS::World &world)
        {
            for (auto it = entity_voices_.begin(); it != entity_voices_.end();)
            {
                const ECS::Entity e = entityFromKey(it->first);
                OwnedVoices &ov = it->second;
                releaseOrphan<ECS::AudioStreamPlayerComponent>(world, e, ov.global_voice, *server_);
                releaseOrphan<ECS::AudioStreamPlayer2DComponent>(world, e, ov.voice_2d, *server_);
                releaseOrphan<ECS::AudioStreamPlayer3DComponent>(world, e, ov.voice_3d, *server_);

                if (ov.global_voice == kInvalidVoiceId &&
                    ov.voice_2d == kInvalidVoiceId &&
                    ov.voice_3d == kInvalidVoiceId)
                {
                    it = entity_voices_.erase(it);
                }
                else
                {
                    ++it;
                }
            }
        }

        void AudioSystem::syncListeners(ECS::World &world, float dt)
        {
            // 2D listener
            world.each<ECS::AudioListener2DComponent>(
                [this, &world](ECS::Entity e, ECS::AudioListener2DComponent &l2d)
                {
                    if (!l2d.current) return;
                    const auto *tr = world.getComponent<ECS::TransformComponent>(e);
                    if (!tr) return;
                    const Math::Vec3 wp = tr->worldPosition();
                    Listener2DState s;
                    s.position = Math::Vec2(wp.x, wp.y);
                    s.pan_range = std::max(10.0f, l2d.pan_range);
                    server_->setListener2D(s);
                });

            // 3D listener: explicit AudioListener3DComponent takes priority, otherwise active CameraComponent
            bool found_explicit_3d = false;
            world.each<ECS::AudioListener3DComponent>(
                [&](ECS::Entity e, ECS::AudioListener3DComponent &l3d)
                {
                    if (found_explicit_3d || !l3d.current) return;
                    const auto *tr = world.getComponent<ECS::TransformComponent>(e);
                    if (!tr) return;
                    found_explicit_3d = true;

                    const Math::Vec3 pos = tr->worldPosition();
                    Math::Vec3 vel(0.0f);
                    if (l3d.doppler_tracking != DopplerTracking::Disabled && l3d.has_prev_pos && dt > 1e-5f)
                    {
                        vel = (pos - l3d.prev_world_pos) * (1.0f / dt);
                    }
                    l3d.prev_world_pos = pos;
                    l3d.has_prev_pos = true;

                    Listener3DState s;
                    s.position = pos;
                    s.forward = tr->forward();
                    s.right = tr->right();
                    s.up = tr->up();
                    s.velocity = vel;
                    server_->setListener3D(s);
                });

            if (!found_explicit_3d)
            {
                world.each<ECS::CameraComponent>(
                    [&](ECS::Entity e, ECS::CameraComponent &cam)
                    {
                        if (found_explicit_3d || !cam.active) return;
                        const auto *tr = world.getComponent<ECS::TransformComponent>(e);
                        if (!tr) return;
                        found_explicit_3d = true;
                        Listener3DState s;
                        s.position = tr->worldPosition();
                        s.forward = tr->forward();
                        s.right = tr->right();
                        s.up = tr->up();
                        s.velocity = Math::Vec3(0.0f);
                        server_->setListener3D(s);
                    });
            }
        }

        template <typename Player, typename Configure>
        void AudioSystem::syncPlayer(ECS::Entity entity, Player &c, VoiceId OwnedVoices::*slot, Configure configure)
        {
            if (!c.stream_path.empty() && c.stream_path != c.loaded_stream_path)
            {
                server_->stop(c.runtime_voice);
                c.runtime_voice = kInvalidVoiceId;
                c.stream = server_->loadStream(c.stream_path);
                c.loaded_stream_path = c.stream_path;
            }

            bool requested = std::exchange(c.play_requested, false);
            if (c.autoplay && !c.autoplay_consumed)
            {
                requested = c.playing = true;
                c.autoplay_consumed = true;
            }
            if (!c.playing)
            {
                server_->stop(c.runtime_voice);
                c.runtime_voice = kInvalidVoiceId;
                c.playback_position = 0.0;
                return;
            }

            VoiceParams vp;
            vp.bus = c.bus;
            vp.volume_db = c.volume_db;
            vp.pitch_scale = c.pitch_scale;
            vp.loop = c.loop;
            vp.paused = c.paused;
            configure(vp);

            const double seek = std::exchange(c.seek_to_seconds, -1.0);
            if (c.runtime_voice != kInvalidVoiceId)
            {
                if (server_->updateVoiceParams(c.runtime_voice, vp, seek)) return;

                // SDL can retire a one-shot between ECS ticks. The old playing
                // flag is not a new request, but play() during that gap is.
                c.runtime_voice = kInvalidVoiceId;
                c.playback_position = 0.0;
                if (!requested)
                {
                    c.playing = false;
                    return;
                }
            }

            vp.start_offset_sec = std::max(0.0, seek);
            c.runtime_voice = server_->play(c.stream, vp);
            c.playing = c.runtime_voice != kInvalidVoiceId;
            if (c.playing) entity_voices_[entityKey(entity)].*slot = c.runtime_voice;
        }

        void AudioSystem::syncPlayers1D(ECS::World &world)
        {
            world.each<ECS::AudioStreamPlayerComponent>(
                [this](ECS::Entity e, ECS::AudioStreamPlayerComponent &c)
                {
                    syncPlayer(e, c, &OwnedVoices::global_voice, [&](VoiceParams &vp)
                    {
                        vp.spatial_mode = VoiceSpatialMode::Global;
                        vp.pan = c.pan;
                    });
                });
        }

        void AudioSystem::syncPlayers2D(ECS::World &world)
        {
            world.each<ECS::AudioStreamPlayer2DComponent>(
                [this, &world](ECS::Entity e, ECS::AudioStreamPlayer2DComponent &c)
                {
                    syncPlayer(e, c, &OwnedVoices::voice_2d, [&](VoiceParams &vp)
                    {
                        vp.spatial_mode = VoiceSpatialMode::Spatial2D;
                        vp.position_2d = c.custom_position_2d;
                        if (c.use_transform_xy)
                        {
                            if (const auto *tr = world.getComponent<ECS::TransformComponent>(e))
                            {
                                const Math::Vec3 wp = tr->worldPosition();
                                vp.position_2d = Math::Vec2(wp.x, wp.y);
                            }
                        }
                        vp.max_distance_2d = c.max_distance;
                        vp.attenuation_2d = c.attenuation;
                        vp.panning_strength_2d = c.panning_strength;
                    });
                });
        }

        void AudioSystem::syncPlayers3D(ECS::World &world, float dt)
        {
            world.each<ECS::AudioStreamPlayer3DComponent>(
                [this, &world, dt](ECS::Entity e, ECS::AudioStreamPlayer3DComponent &c)
                {
                    Math::Vec3 pos(0.0f);
                    Math::Vec3 fwd(0.0f, 0.0f, -1.0f);
                    if (const auto *tr = world.getComponent<ECS::TransformComponent>(e))
                    {
                        pos = tr->worldPosition();
                        fwd = tr->forward();
                    }

                    if (const auto *rb = world.getComponent<ECS::RigidBodyComponent>(e);
                        rb && c.doppler_tracking == DopplerTracking::PhysicsStep)
                    {
                        c.estimated_velocity = rb->linear_velocity;
                    }
                    else if (c.has_prev_pos && dt > 1e-5f)
                    {
                        const Math::Vec3 raw_vel = (pos - c.prev_world_pos) * (1.0f / dt);
                        c.estimated_velocity = c.estimated_velocity * 0.45f + raw_vel * 0.55f;
                    }
                    else
                    {
                        c.estimated_velocity = Math::Vec3(0.0f);
                    }
                    c.prev_world_pos = pos;
                    c.has_prev_pos = true;

                    syncPlayer(e, c, &OwnedVoices::voice_3d, [&](VoiceParams &vp)
                    {
                        vp.spatial_mode = VoiceSpatialMode::Spatial3D;
                        vp.position_3d = pos;
                        vp.velocity_3d = c.estimated_velocity;
                        vp.forward_3d = fwd;
                        vp.attenuation_model = c.attenuation_model;
                        vp.unit_size = c.unit_size;
                        vp.max_db = c.max_db;
                        vp.max_distance_3d = c.max_distance;
                        vp.panning_strength_3d = c.panning_strength;
                        vp.attenuation_exponent = c.attenuation_exponent;
                        vp.emission_angle_enabled = c.emission_angle_enabled;
                        vp.emission_angle_degrees = c.emission_angle_degrees;
                        vp.emission_angle_filter_attenuation_db = c.emission_angle_filter_attenuation_db;
                        vp.attenuation_filter_cutoff_hz = c.attenuation_filter_cutoff_hz;
                        vp.attenuation_filter_db = c.attenuation_filter_db;
                        vp.doppler_tracking = c.doppler_tracking;
                        vp.doppler_scale = c.doppler_scale;
                    });
                });
        }

        void AudioSystem::updateAudioReactive(ECS::World &world, float /*dt*/)
        {
            world.each<ECS::AudioReactiveComponent>(
                [this, &world](ECS::Entity e, ECS::AudioReactiveComponent &rc)
                {
                    if (!rc.enabled) return;

                    const SpectrumSnapshot spec = server_->busSpectrumByName(rc.bus);
                    const float raw_energy = Math::clampf(spec.summary.levelForBand(rc.band) * rc.gain, 0.0f, 2.5f);
                    const float s = Math::clampf(rc.smoothing, 0.0f, 0.96f);
                    rc.current_level = rc.current_level * s + raw_energy * (1.0f - s);
                    if (rc.current_level < 1e-4f) rc.current_level = 0.0f;

                    const float norm_lvl = Math::clampf(rc.current_level, 0.0f, 1.5f);

                    if (rc.drive_scale)
                    {
                        if (auto *tr = world.getComponent<ECS::TransformComponent>(e))
                        {
                            tr->setScale(rc.base_scale + rc.reactive_scale_add * norm_lvl);
                        }
                    }

                    if (rc.drive_particles)
                    {
                        if (auto *pe = world.getComponent<ECS::ParticleEmitterComponent>(e))
                        {
                            pe->emission_rate = std::max(0.0f, rc.base_emission_rate + rc.reactive_emission_rate * norm_lvl);
                            pe->speed_min = std::max(0.01f, rc.base_speed_min + rc.reactive_speed_boost * 0.55f * norm_lvl);
                            pe->speed_max = std::max(pe->speed_min, rc.base_speed_max + rc.reactive_speed_boost * norm_lvl);
                            pe->base_size = std::max(0.005f, rc.base_particle_size + rc.reactive_size_boost * norm_lvl);
                            pe->turbulence = std::max(0.0f, rc.base_turbulence + rc.reactive_turbulence_boost * norm_lvl);

                            if (rc.modulate_color)
                            {
                                const float ct = Math::clampf(norm_lvl, 0.0f, 1.0f);
                                const Math::Color head{
                                    rc.idle_color.r + (rc.peak_color.r - rc.idle_color.r) * ct,
                                    rc.idle_color.g + (rc.peak_color.g - rc.idle_color.g) * ct,
                                    rc.idle_color.b + (rc.peak_color.b - rc.idle_color.b) * ct,
                                    rc.idle_color.a,
                                };
                                if (pe->color_gradient.size() >= 2)
                                {
                                    pe->color_gradient[0].color = head;
                                }
                            }

                            // Monotonic beat-sequence gate: guarantees a single burst per beat event!
                            if (!rc.beat_initialized)
                            {
                                rc.last_beat_sequence = spec.summary.beat_sequence;
                                rc.beat_initialized = true;
                            }
                            else if (spec.summary.beat_sequence > rc.last_beat_sequence)
                            {
                                rc.last_beat_sequence = spec.summary.beat_sequence;
                                if (rc.burst_on_beat && particles_ && rc.beat_burst_count > 0 &&
                                    raw_energy >= rc.min_beat_energy)
                                {
                                    particles_->burst(world, e, rc.beat_burst_count);
                                    ++rc.total_beat_bursts;
                                }
                            }
                        }
                    }
                });
        }

    } // namespace Audio
} // namespace Genesis
