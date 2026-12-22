/*
 * Genesis Render - ECS AudioSystem implementation
 */
#include "audio/audio_system.hpp"
#include "ecs/components.hpp"
#include "particles/particle_system.hpp"
#include "physics/physics.hpp"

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

            Math::Mat4 effectiveWorldMatrix(const ECS::TransformComponent &tr)
            {
                if (tr.world_revision != 0) return tr.world_matrix;
                return Math::Mat4::compose(tr.position, tr.rotation, tr.scale);
            }

            Math::Vec3 effectiveWorldPosition(const ECS::TransformComponent &tr)
            {
                if (tr.world_revision != 0) return tr.worldPosition();
                return tr.position;
            }

            bool rayIntersectsAabbSegment(const Math::Vec3 &origin,
                                          const Math::Vec3 &dir,
                                          float t_min_bound,
                                          float t_max_bound,
                                          const Math::Vec3 &bmin,
                                          const Math::Vec3 &bmax)
            {
                float tmin = t_min_bound;
                float tmax = t_max_bound;
                const float o[3] = {origin.x, origin.y, origin.z};
                const float d[3] = {dir.x, dir.y, dir.z};
                const float mn[3] = {bmin.x, bmin.y, bmin.z};
                const float mx[3] = {bmax.x, bmax.y, bmax.z};
                for (int axis = 0; axis < 3; ++axis)
                {
                    if (std::abs(d[axis]) < 1e-6f)
                    {
                        if (o[axis] < mn[axis] || o[axis] > mx[axis]) return false;
                    }
                    else
                    {
                        const float inv_d = 1.0f / d[axis];
                        float t1 = (mn[axis] - o[axis]) * inv_d;
                        float t2 = (mx[axis] - o[axis]) * inv_d;
                        if (t1 > t2) std::swap(t1, t2);
                        tmin = std::max(tmin, t1);
                        tmax = std::min(tmax, t2);
                        if (tmin > tmax) return false;
                    }
                }
                return tmax >= t_min_bound && tmin <= t_max_bound;
            }

            float computeReverbZoneWeight(const ECS::AudioReverbZoneComponent &zone,
                                          const ECS::TransformComponent &tr,
                                          const Math::Vec3 &world_point)
            {
                if (!zone.enabled) return 0.0f;
                const Math::Vec3 center = effectiveWorldPosition(tr);
                const float blend = std::max(0.0f, zone.blend_distance);

                if (zone.shape == ReverbZoneShape::Sphere)
                {
                    const float s_max = std::max(std::abs(tr.scale.x), std::max(std::abs(tr.scale.y), std::abs(tr.scale.z)));
                    const float inner_r = std::max(0.05f, zone.radius * std::max(0.01f, s_max));
                    const float d = Math::length(world_point - center);
                    if (d <= inner_r) return 1.0f;
                    if (blend <= 1e-4f || d >= inner_r + blend) return 0.0f;
                    return Math::clampf(1.0f - (d - inner_r) / blend, 0.0f, 1.0f);
                }

                // Oriented Box: transform point into zone's unscaled local frame
                const Math::Vec3 delta = world_point - center;
                const Math::Quat inv_rot = tr.rotation.conjugate();
                const Math::Vec3 local = inv_rot.rotate(delta);
                const Math::Vec3 half(
                    std::max(0.05f, zone.half_extents.x * std::max(0.01f, std::abs(tr.scale.x))),
                    std::max(0.05f, zone.half_extents.y * std::max(0.01f, std::abs(tr.scale.y))),
                    std::max(0.05f, zone.half_extents.z * std::max(0.01f, std::abs(tr.scale.z))));
                const float dx = std::max(0.0f, std::abs(local.x) - half.x);
                const float dy = std::max(0.0f, std::abs(local.y) - half.y);
                const float dz = std::max(0.0f, std::abs(local.z) - half.z);
                const float outside_dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (outside_dist <= 1e-5f) return 1.0f;
                if (blend <= 1e-4f || outside_dist >= blend) return 0.0f;
                return Math::clampf(1.0f - outside_dist / blend, 0.0f, 1.0f);
            }
        } // namespace

        bool AudioSystem::initialize(AudioServer *server,
                                     Particles::ParticleSystem *particles,
                                     ECS::World *world,
                                     Physics::PhysicsSystem *physics)
        {
            server_ = server;
            particles_ = particles;
            physics_ = physics;
            bound_world_ = world;
            active_listener_3d_ = ECS::nullEntity();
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
            physics_ = nullptr;
            active_listener_3d_ = ECS::nullEntity();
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
            bound_world_->each<ECS::AudioReverbZoneComponent>(
                [&](ECS::Entity, ECS::AudioReverbZoneComponent &c)
                {
                    if (c.reverb_bus == old_name) c.reverb_bus = new_name;
                });
        }

        void AudioSystem::update(ECS::World &world, float delta_time)
        {
            if (!server_ || !server_->isInitialized()) return;
            bound_world_ = &world;

            const float safe_dt = std::max(0.0f, delta_time);
            cleanupOrphanVoices(world);
            syncListeners(world, safe_dt);
            syncReverbZones(world);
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

        void AudioSystem::stepForPreview(ECS::World &world, float delta_time)
        {
            if (!server_ || !server_->isInitialized()) return;
            bound_world_ = &world;

            const float safe_dt = std::max(0.0f, delta_time);
            cleanupOrphanVoices(world);
            syncListeners(world, safe_dt);
            syncReverbZones(world);
            syncPlayers1D(world);
            syncPlayers2D(world);
            syncPlayers3D(world, safe_dt);
            if (safe_dt > 0.0f)
            {
                if (!server_->previewMonitor())
                    server_->stepPreviewMeters(static_cast<double>(safe_dt));
                else if (server_->isDeterministic())
                    server_->stepDeterministic(static_cast<double>(safe_dt));
            }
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
            active_listener_3d_ = ECS::nullEntity();
            world.each<ECS::AudioListener3DComponent>(
                [&](ECS::Entity e, ECS::AudioListener3DComponent &l3d)
                {
                    if (found_explicit_3d || !l3d.current) return;
                    const auto *tr = world.getComponent<ECS::TransformComponent>(e);
                    if (!tr) return;
                    found_explicit_3d = true;
                    active_listener_3d_ = e;

                    const Math::Vec3 pos = effectiveWorldPosition(*tr);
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
                    active_listener_3d_ = e;
                        Listener3DState s;
                    s.position = effectiveWorldPosition(*tr);
                        s.forward = tr->forward();
                        s.right = tr->right();
                        s.up = tr->up();
                        s.velocity = Math::Vec3(0.0f);
                        server_->setListener3D(s);
                    });
            }
        }

        void AudioSystem::syncReverbZones(ECS::World &world)
        {
            const Math::Vec3 listener_pos = server_->listener3D().position;
            const ECS::AudioReverbZoneComponent *winner = nullptr;
            float winner_weight = 0.0f;

            world.each<ECS::AudioReverbZoneComponent>(
                [&](ECS::Entity e, ECS::AudioReverbZoneComponent &zone)
                {
                    const auto *tr = world.getComponent<ECS::TransformComponent>(e);
                    if (!tr || !zone.enabled)
                    {
                        zone.current_weight = 0.0f;
                        return;
                    }
                    const float w = computeReverbZoneWeight(zone, *tr, listener_pos);
                    zone.current_weight = w;
                    if (zone.override_bus_reverb && w > 0.001f)
                    {
                        if (!winner || zone.priority > winner->priority ||
                            (zone.priority == winner->priority && w > winner_weight))
                        {
                            winner = &zone;
                            winner_weight = w;
                        }
                    }
                });

            if (winner)
            {
                int bus_idx = server_->getBusIndex(winner->reverb_bus);
                if (bus_idx < 0) bus_idx = server_->getBusIndex("Ambient");
                if (bus_idx >= 0)
                {
                    const int fx_count = server_->getBusEffectCount(bus_idx);
                    for (int i = 0; i < fx_count; ++i)
                    {
                        if (server_->getBusEffectType(bus_idx, i) == AudioEffectType::Reverb)
                        {
                            server_->setBusEffectParam(bus_idx, i, "room_size", winner->room_size);
                            server_->setBusEffectParam(bus_idx, i, "damping", winner->damping);
                            server_->setBusEffectParam(bus_idx, i, "wet", winner->wet * winner_weight);
                            server_->setBusEffectParam(bus_idx, i, "spread", winner->spread);
                            break;
                        }
                    }
                }
            }
        }

        void AudioSystem::evaluateBestReverbZone(ECS::World &world,
                                                 const Math::Vec3 &point,
                                                 std::string &out_bus,
                                                 float &out_send) const
        {
            out_bus.clear();
            out_send = 0.0f;
            int32_t best_prio = -2147483647;
            float best_score = 0.0f;

            world.each<ECS::AudioReverbZoneComponent>(
                [&](ECS::Entity e, const ECS::AudioReverbZoneComponent &zone)
                {
                    if (!zone.enabled || zone.send_level <= 1e-4f) return;
                    const auto *tr = world.getComponent<ECS::TransformComponent>(e);
                    if (!tr) return;
                    const float src_w = computeReverbZoneWeight(zone, *tr, point);
                    const float combined_w = std::max(src_w, zone.current_weight * 0.85f);
                    if (combined_w <= 1e-4f) return;

                    const float send_val = Math::clampf(combined_w * zone.send_level, 0.0f, 1.5f);
                    if (zone.priority > best_prio || (zone.priority == best_prio && send_val > best_score))
                    {
                        std::string bus_name = zone.reverb_bus;
                        if (server_->getBusIndex(bus_name) < 0)
                        {
                            if (server_->getBusIndex("Ambient") >= 0) bus_name = "Ambient";
                            else return;
                        }
                        best_prio = zone.priority;
                        best_score = send_val;
                        out_bus = std::move(bus_name);
                        out_send = send_val;
                    }
                });
        }

        float AudioSystem::computeOcclusion(ECS::World &world,
                                            ECS::Entity source_entity,
                                            const Math::Vec3 &listener_pos,
                                            const Math::Vec3 &source_pos) const
        {
            const Math::Vec3 delta = source_pos - listener_pos;
            const float dist = Math::length(delta);
            if (dist < 0.25f) return 0.0f;
            const Math::Vec3 dir = delta * (1.0f / dist);

            // 1. Prefer PhysicsSystem raycast when available (accurate OBB/sphere/capsule hits)
            if (physics_)
            {
                Physics::RayHit hit{};
                if (physics_->rayCast(world, listener_pos, dir, dist - 0.12f, hit))
                {
                    if (hit.entity.valid() && hit.entity != source_entity && hit.entity != active_listener_3d_ &&
                        hit.distance > 0.08f && hit.distance < dist - 0.12f)
                    {
                        const auto *col = world.getComponent<ECS::ColliderComponent>(hit.entity);
                        if (!col || !col->is_trigger) return 1.0f;
                    }
                }
            }

            // 2. Fallback / supplement: test static visible MeshComponent world AABBs
            //    (handles walls without rigidbody colliders or standalone unit tests)
            bool hit_mesh = false;
            const float t_lo = std::min(0.15f, dist * 0.05f);
            const float t_hi = std::max(t_lo, dist - 0.15f);
            world.each<ECS::MeshComponent>(
                [&](ECS::Entity e, const ECS::MeshComponent &mc)
                {
                    if (hit_mesh || !mc.visible || !mc.model || e == source_entity || e == active_listener_3d_) return;
                    if (world.hasComponent<ECS::AudioStreamPlayer3DComponent>(e) ||
                        world.hasComponent<ECS::AudioReverbZoneComponent>(e) ||
                        world.hasComponent<ECS::ParticleEmitterComponent>(e))
                        return;
                    if (const auto *tag = world.getComponent<ECS::TagComponent>(e);
                        tag && tag->tag == "no_audio_occlusion")
                        return;
                    if (const auto *col = world.getComponent<ECS::ColliderComponent>(e); col && col->is_trigger)
                        return;
                    const auto *tr = world.getComponent<ECS::TransformComponent>(e);
                    if (!tr) return;

                    const Math::AABB lb = mc.model->bounds;
                    if (!lb.valid) return;
                    const Math::AABB wb = lb.transformed(effectiveWorldMatrix(*tr));
                    const Math::Vec3 &wmin = wb.minPoint;
                    const Math::Vec3 &wmax = wb.maxPoint;
                    // Ignore flat ground planes (height < 0.15m)
                    if ((wmax.y - wmin.y) < 0.15f) return;
                    if (rayIntersectsAabbSegment(listener_pos, dir, t_lo, t_hi, wmin, wmax))
                    {
                        hit_mesh = true;
                    }
                });
            return hit_mesh ? 1.0f : 0.0f;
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
            const Math::Vec3 listener_pos = server_->listener3D().position;
            world.each<ECS::AudioStreamPlayer3DComponent>(
                [this, &world, dt, listener_pos](ECS::Entity e, ECS::AudioStreamPlayer3DComponent &c)
                {
                    Math::Vec3 pos(0.0f);
                    Math::Vec3 fwd(0.0f, 0.0f, -1.0f);
                    if (const auto *tr = world.getComponent<ECS::TransformComponent>(e))
                    {
                        pos = effectiveWorldPosition(*tr);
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
                    c.current_distance = Math::length(pos - listener_pos);

                    // Acoustic occlusion (smoothed so doors/walls open & close without clicks)
                    const float target_occ = c.occlusion_enabled ? computeOcclusion(world, e, listener_pos, pos) : 0.0f;
                    if (dt <= 1e-5f || c.occlusion_smoothing <= 1e-4f)
                    {
                        c.current_occlusion = target_occ;
                    }
                    else
                    {
                        const float alpha = 1.0f - std::exp(-dt / std::max(0.005f, c.occlusion_smoothing));
                        c.current_occlusion += (target_occ - c.current_occlusion) * alpha;
                        if (std::abs(c.current_occlusion - target_occ) < 1e-3f) c.current_occlusion = target_occ;
                    }

                    // Spatial ReverbZone auxiliary send evaluation
                    std::string rev_bus;
                    float rev_send = 0.0f;
                    if (c.reverb_send_scale > 1e-4f)
                    {
                        evaluateBestReverbZone(world, pos, rev_bus, rev_send);
                        rev_send = Math::clampf(rev_send * c.reverb_send_scale, 0.0f, 1.5f);
                    }
                    c.active_reverb_bus = rev_bus;
                    c.current_reverb_send = rev_send;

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
                        vp.occlusion_factor = c.current_occlusion;
                        vp.occlusion_damp_db = c.occlusion_damp_db;
                        vp.occlusion_cutoff_hz = c.occlusion_cutoff_hz;
                        vp.aux_send_bus = rev_bus;
                        vp.aux_send_level = rev_send;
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
