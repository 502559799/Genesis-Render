/*
 * Genesis Render - ECS Audio Components (Godot master node parity)
 *
 * Pure data components processed by Audio::AudioSystem (order 105):
 *   - AudioListener2DComponent / AudioListener3DComponent
 *   - AudioStreamPlayerComponent (Global 1D)
 *   - AudioStreamPlayer2DComponent (2D distance + pan)
 *   - AudioStreamPlayer3DComponent (3D attenuation + azimuth + cone + air LPF + Doppler)
 *   - AudioReactiveComponent (bus spectrum & beat-sequence -> ParticleSystem / Transform coupling)
 */
#ifndef __GENESIS_AUDIO_COMPONENTS_HPP__
#define __GENESIS_AUDIO_COMPONENTS_HPP__

#include "audio/audio_stream.hpp"
#include "audio/audio_types.hpp"
#include "foundation_layer/math/math.hpp"

#include <cstdint>
#include <string>

namespace Genesis
{
    namespace ECS
    {
        struct AudioListener2DComponent
        {
            static constexpr const char *kComponentName = "AudioListener2D";

            bool current = true;
            float pan_range = 520.0f;
        };

        struct AudioListener3DComponent
        {
            static constexpr const char *kComponentName = "AudioListener3D";

            bool current = true;
            Audio::DopplerTracking doppler_tracking = Audio::DopplerTracking::IdleStep;

            // Runtime bookkeeping for velocity estimation
            Math::Vec3 prev_world_pos = Math::Vec3(0.0f);
            bool has_prev_pos = false;
        };

        struct AudioStreamPlayerComponent
        {
            static constexpr const char *kComponentName = "AudioStreamPlayer";

            std::string stream_path;
            Audio::AudioStreamPtr stream;
            std::string bus = "Master";

            float volume_db = 0.0f;
            float pitch_scale = 1.0f;
            float pan = 0.0f;
            bool autoplay = false;
            bool loop = false;
            bool playing = false;
            bool paused = false;
            double seek_to_seconds = -1.0; // >= 0 triggers a seek on next AudioSystem update

            // Runtime state managed by AudioSystem
            Audio::VoiceId runtime_voice = Audio::kInvalidVoiceId;
            std::string loaded_stream_path;
            bool autoplay_consumed = false;
            double playback_position = 0.0;
            // A fresh play command, distinct from a stale playing flag after
            // the audio callback has already retired the voice.
            bool play_requested = false;
        };

        struct AudioStreamPlayer2DComponent
        {
            static constexpr const char *kComponentName = "AudioStreamPlayer2D";

            std::string stream_path;
            Audio::AudioStreamPtr stream;
            std::string bus = "SFX";

            float volume_db = 0.0f;
            float pitch_scale = 1.0f;
            float max_distance = 900.0f;
            float attenuation = 1.0f;
            float panning_strength = 1.0f;
            bool use_transform_xy = true;
            Math::Vec2 custom_position_2d = Math::Vec2(0.0f);

            bool autoplay = false;
            bool loop = false;
            bool playing = false;
            bool paused = false;
            double seek_to_seconds = -1.0;

            Audio::VoiceId runtime_voice = Audio::kInvalidVoiceId;
            std::string loaded_stream_path;
            bool autoplay_consumed = false;
            double playback_position = 0.0;
            bool play_requested = false;
        };

        struct AudioStreamPlayer3DComponent
        {
            static constexpr const char *kComponentName = "AudioStreamPlayer3D";

            std::string stream_path;
            Audio::AudioStreamPtr stream;
            std::string bus = "SFX";

            float volume_db = 0.0f;
            float pitch_scale = 1.0f;
            Audio::AttenuationModel attenuation_model = Audio::AttenuationModel::InverseDistance;
            float unit_size = 4.5f;
            float max_db = 3.0f;
            float max_distance = 0.0f; // 0 == unlimited inverse rolloff
            float panning_strength = 1.0f;
            float attenuation_exponent = 1.0f;

            bool emission_angle_enabled = false;
            float emission_angle_degrees = 45.0f;
            float emission_angle_filter_attenuation_db = -12.0f;

            float attenuation_filter_cutoff_hz = 5000.0f;
            float attenuation_filter_db = -18.0f;

            Audio::DopplerTracking doppler_tracking = Audio::DopplerTracking::IdleStep;
            float doppler_scale = 1.0f;

            // 3D acoustic occlusion (listener -> source ray against colliders / static meshes)
            bool occlusion_enabled = false;
            float occlusion_damp_db = -12.0f;
            float occlusion_cutoff_hz = 900.0f;
            float occlusion_smoothing = 0.14f;

            // Spatial reverb zone auxiliary send scale (0 disables zone sends)
            float reverb_send_scale = 1.0f;
            bool debug_draw = false;

            bool autoplay = false;
            bool loop = false;
            bool playing = false;
            bool paused = false;
            double seek_to_seconds = -1.0;

            // Runtime state managed by AudioSystem
            Audio::VoiceId runtime_voice = Audio::kInvalidVoiceId;
            std::string loaded_stream_path;
            bool autoplay_consumed = false;
            double playback_position = 0.0;
            Math::Vec3 prev_world_pos = Math::Vec3(0.0f);
            Math::Vec3 estimated_velocity = Math::Vec3(0.0f);
            bool has_prev_pos = false;
            bool play_requested = false;
            float current_occlusion = 0.0f;
            float current_distance = 0.0f;
            float current_reverb_send = 0.0f;
            std::string active_reverb_bus;
        };

        //======================================================================
        // AudioReverbZoneComponent: defines a 3D acoustic space (Sphere or Box)
        // that routes nearby 3D emitters to a Reverb auxiliary bus and smoothly
        // modulates that bus's Reverb DSP parameters as the listener enters.
        //======================================================================
        struct AudioReverbZoneComponent
        {
            static constexpr const char *kComponentName = "AudioReverbZone";

            bool enabled = true;
            Audio::ReverbZoneShape shape = Audio::ReverbZoneShape::Box;
            float radius = 6.0f;
            Math::Vec3 half_extents = Math::Vec3(4.5f, 3.0f, 4.5f);
            float blend_distance = 2.0f;
            std::string reverb_bus = "Reverb";
            float send_level = 0.85f;
            bool override_bus_reverb = true;
            float room_size = 0.82f;
            float damping = 0.35f;
            float wet = 0.65f;
            float spread = 0.90f;
            int32_t priority = 0;
            bool debug_draw = true;

            // Runtime telemetry (listener blend weight in [0..1])
            float current_weight = 0.0f;
        };

        //======================================================================
        // AudioReactiveComponent: drives ParticleEmitterComponent & Transform
        // directly in the same frame before ParticleSystem::update (order 130).
        //======================================================================
        struct AudioReactiveComponent
        {
            static constexpr const char *kComponentName = "AudioReactive";

            bool enabled = true;
            std::string bus = "Master";
            Audio::ReactiveBand band = Audio::ReactiveBand::Bass;

            float gain = 1.0f;
            float smoothing = 0.25f;

            // Continuous ParticleEmitterComponent modulation
            bool drive_particles = true;
            float base_emission_rate = 12.0f;
            float reactive_emission_rate = 160.0f;
            float base_speed_min = 1.0f;
            float base_speed_max = 2.4f;
            float reactive_speed_boost = 5.5f;
            float base_particle_size = 0.08f;
            float reactive_size_boost = 0.14f;
            float base_turbulence = 0.35f;
            float reactive_turbulence_boost = 2.2f;

            // Color shift on peaks
            bool modulate_color = false;
            Math::Color idle_color = Math::Color(0.20f, 0.72f, 1.0f, 0.92f);
            Math::Color peak_color = Math::Color(1.0f, 0.36f, 0.85f, 1.0f);

            // Monotonic-sequence gated beat burst (never fires twice for the same beat!)
            bool burst_on_beat = true;
            uint32_t beat_burst_count = 36;
            float min_beat_energy = 0.08f;

            // Optional Transform uniform / axis scale pulse
            bool drive_scale = false;
            Math::Vec3 base_scale = Math::Vec3(1.0f);
            Math::Vec3 reactive_scale_add = Math::Vec3(0.0f, 1.5f, 0.0f);

            // Runtime telemetry
            float current_level = 0.0f;
            uint64_t last_beat_sequence = 0;
            uint64_t total_beat_bursts = 0;
            bool beat_initialized = false;
        };

    } // namespace ECS
} // namespace Genesis

#endif /* __GENESIS_AUDIO_COMPONENTS_HPP__ */
