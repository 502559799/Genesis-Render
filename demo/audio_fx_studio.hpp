/*
 * Genesis Render - Audio Reactive Studio & DAW Workbench (`--scene audio`)
 *
 * Interactive validation showcase for the Godot-inspired Audio subsystem:
 *   - Built-in & external MP3 / WAV / Procedural Generator playback (+ drag & drop)
 *   - Multi-bus DAG mixer (Master / Music / SFX / Ambient / UI + dynamic buses,
 *     Solo / Mute / Bypass / cycle-safe Send routing, JSON layout save & load)
 *   - 17 real-time DSP effects with live add / remove / reorder / parameter editing
 *   - 1D Global, 2D Spatial radar pad, and 3D Orbiting Doppler + Cone point sources
 *   - Real-time 32-band stereo power FFT + beat onset detector driving a 3D radial
 *     spectrum reactor and 6 synchronized GPU-rendered 3D particle emitters
 */
#ifndef __GENESIS_DEMO_AUDIO_FX_STUDIO_HPP__
#define __GENESIS_DEMO_AUDIO_FX_STUDIO_HPP__

#include "audio/audio.hpp"
#include "engine/engine.hpp"
#include "renderer/command_buffer.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Demo
{
    struct AudioLaunchOptions
    {
        std::string initial_audio_path; // Optional CLI `--audio <path.mp3|.wav>`
        int preset_index = 0;
    };

    class AudioFXStudio
    {
    public:
        AudioFXStudio();
        ~AudioFXStudio();

        AudioFXStudio(const AudioFXStudio &) = delete;
        AudioFXStudio &operator=(const AudioFXStudio &) = delete;

        bool activate(Genesis::Engine &engine,
                      const std::string &asset_dir,
                      const AudioLaunchOptions &options = AudioLaunchOptions{});
        void deactivate(Genesis::Engine &engine);
        bool isActive() const { return active_; }

        void update(Genesis::Engine &engine, float dt);
        void recordCommands(Genesis::Engine &engine);
        void drawControlPanel(Genesis::Engine &engine, bool *p_open);

        // Programmatic hooks for `--selftest` & automated verification
        bool loadTrackFromFile(Genesis::Engine &engine, const std::string &path);
        bool selectTrackPreset(Genesis::Engine &engine, int index);
        void applyDspShowcasePreset(Genesis::Engine &engine, int preset_id);
        void triggerOneShot2D(Genesis::Engine &engine, const Genesis::Math::Vec2 &pos_2d);
        uint32_t totalAliveParticles(Genesis::Engine &engine) const;

        Genesis::Render::CommandBufferPtr commandBuffer() const { return overlay_cb_; }

    private:
        struct TrackPreset
        {
            std::string label;
            std::string rel_path; // Empty => procedural generator
            Genesis::Audio::AudioWaveform waveform = Genesis::Audio::AudioWaveform::SynthChord;
            float freq_hz = 220.0f;
        };

        struct ShockwaveRing
        {
            float radius = 0.8f;
            float age = 0.0f;
            float lifetime = 1.15f;
            float intensity = 1.0f;
        };

        void buildStageGeometry(Genesis::Engine &engine);
        void buildAudioPlayersAndParticles(Genesis::Engine &engine, const AudioLaunchOptions &launch);
        void refreshDirectoryAudioFiles(const std::string &dir_path);

        bool active_ = false;
        std::string asset_dir_;
        std::string active_track_label_ = "Neon Pulse (120 BPM Synthwave MP3)";
        std::string status_message_;

        std::vector<TrackPreset> track_presets_;
        int selected_preset_ = 0;

        // External MP3/WAV browser state
        char custom_audio_path_[512] = "";
        char browse_dir_buf_[512] = "";
        std::vector<std::string> browsed_audio_files_;
        int selected_browsed_file_ = -1;

        // Bus & Effect UI state
        int selected_bus_idx_ = 1; // Default to "Music"
        int add_effect_type_idx_ = static_cast<int>(Genesis::Audio::AudioEffectType::Reverb);
        char new_bus_name_[64] = "SubMix";
        char rename_bus_buf_[64] = "";
        int rename_synced_bus_idx_ = -1;
        char layout_file_path_[512] = "audio_bus_layout_custom.json";

        // Stage & 3D spatial animation state
        double stage_time_ = 0.0;
        bool orbit_sources_enabled_ = true;
        float orbit_speed_ = 0.85f;
        float orbit_radius_a_ = 5.1f;
        float orbit_radius_b_ = 4.2f;
        bool show_spatial_gizmos_ = true;
        bool show_hud_banner_ = true;
        std::string spectrum_view_bus_ = "Master";

        // 2D radar pad state
        Genesis::Math::Vec2 pad_2d_pos_ = Genesis::Math::Vec2(120.0f, -60.0f);
        Genesis::Audio::AudioStreamPtr ui_blip_stream_;

        // Beat shockwave visual rings
        uint64_t last_visual_beat_seq_ = 0;
        bool visual_beat_inited_ = false;
        std::vector<ShockwaveRing> shockwaves_;

        // Scene ECS handles
        Genesis::ECS::Entity main_player_entity_ = Genesis::ECS::nullEntity();
        Genesis::ECS::Entity player_2d_entity_ = Genesis::ECS::nullEntity();
        Genesis::ECS::Entity orbit_a_entity_ = Genesis::ECS::nullEntity();
        Genesis::ECS::Entity orbit_b_entity_ = Genesis::ECS::nullEntity();

        Genesis::ECS::Entity reactor_core_ = Genesis::ECS::nullEntity();
        Genesis::ECS::Entity gyro_ring_a_ = Genesis::ECS::nullEntity();
        Genesis::ECS::Entity gyro_ring_b_ = Genesis::ECS::nullEntity();
        Genesis::Render::MaterialPtr core_mat_;
        Genesis::Render::MaterialPtr gyro_a_mat_;
        Genesis::Render::MaterialPtr gyro_b_mat_;

        std::array<Genesis::ECS::Entity, Genesis::Audio::kSpectrumBandCount> bar_entities_{};
        std::array<Genesis::ECS::Entity, Genesis::Audio::kSpectrumBandCount> cap_entities_{};
        std::array<Genesis::Render::MaterialPtr, Genesis::Audio::kSpectrumBandCount> bar_materials_{};

        Genesis::ECS::Entity fountain_particles_ = Genesis::ECS::nullEntity();
        Genesis::ECS::Entity ring_particles_ = Genesis::ECS::nullEntity();
        Genesis::ECS::Entity swirl_particles_ = Genesis::ECS::nullEntity();
        Genesis::ECS::Entity star_particles_ = Genesis::ECS::nullEntity();

        Genesis::Render::CommandBufferPtr overlay_cb_;
    };

} // namespace Demo

#endif /* __GENESIS_DEMO_AUDIO_FX_STUDIO_HPP__ */
