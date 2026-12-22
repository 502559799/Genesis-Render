/*
 * Genesis Render - AudioServer (Godot master AudioServer architecture)
 *
 * Central real-time & deterministic lockstep audio mixing engine:
 *  - Dynamic topological DAG bus graph with cycle-safe Send routing
 *  - Strict DAW Solo isolation & Mute cascade
 *  - Per-bus ordered DSP AudioEffect chains + two-phase JSON layout I/O
 *  - Global (1D), 2D spatial, and 3D spatial + Doppler + cone + air-LPF voices
 *  - Per-bus & Master dual-real FFT spectrum + monotonic beat sequence tracking
 *  - Hardware SDL2 callback output with automatic headless/record lockstep mode
 */
#ifndef __GENESIS_AUDIO_SERVER_HPP__
#define __GENESIS_AUDIO_SERVER_HPP__

#include "audio/audio_analysis.hpp"
#include "audio/audio_effect.hpp"
#include "audio/audio_stream.hpp"
#include "audio/audio_types.hpp"
#include "assets/memory_budget.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace Genesis
{
    namespace Audio
    {
        struct AudioServerConfig
        {
            uint32_t sample_rate = kDefaultSampleRate;
            uint32_t buffer_frames = kDefaultMixBlockFrames;
            // When true (headless tests, offline renders, --fixed-dt recordings),
            // mixing advances deterministically via stepDeterministic(dt) / mixFrames()
            // instead of an asynchronous hardware audio callback thread.
            bool deterministic = false;
            bool open_output_device = true;
            std::string default_bus_layout_path;
        };

        enum class VoiceSpatialMode : uint32_t
        {
            Global = 0,
            Spatial2D = 1,
            Spatial3D = 2,
        };

        struct VoiceParams
        {
            std::string bus = "Master";
            float volume_db = 0.0f;
            float pitch_scale = 1.0f;
            bool loop = false;
            bool paused = false;
            double start_offset_sec = 0.0;

            VoiceSpatialMode spatial_mode = VoiceSpatialMode::Global;

            // Global 1D pan [-1..+1]
            float pan = 0.0f;

            // 2D spatial parameters
            Math::Vec2 position_2d = Math::Vec2(0.0f);
            float max_distance_2d = 900.0f;
            float attenuation_2d = 1.0f;
            float panning_strength_2d = 1.0f;

            // 3D spatial parameters (Godot AudioStreamPlayer3D parity)
            Math::Vec3 position_3d = Math::Vec3(0.0f);
            Math::Vec3 velocity_3d = Math::Vec3(0.0f);
            Math::Vec3 forward_3d = Math::Vec3(0.0f, 0.0f, -1.0f);
            AttenuationModel attenuation_model = AttenuationModel::InverseDistance;
            float unit_size = 4.0f;
            float max_db = 3.0f;
            float max_distance_3d = 0.0f; // 0 == unlimited (natural inverse rolloff)
            float panning_strength_3d = 1.0f;
            float attenuation_exponent = 1.0f; // used for Logarithmic rolloff

            // 3D directional cone
            bool emission_angle_enabled = false;
            float emission_angle_degrees = 45.0f;
            float emission_angle_filter_attenuation_db = -12.0f;

            // 3D distance high-frequency air absorption
            float attenuation_filter_cutoff_hz = 5000.0f;
            float attenuation_filter_db = -18.0f;

            // 3D Doppler
            DopplerTracking doppler_tracking = DopplerTracking::Disabled;
            float doppler_scale = 1.0f;

            // 3D acoustic occlusion (0 = clear LOS, 1 = fully occluded)
            float occlusion_factor = 0.0f;
            float occlusion_damp_db = -12.0f;
            float occlusion_cutoff_hz = 900.0f;

            // Optional auxiliary send (e.g. spatial ReverbZone -> "Reverb" bus)
            std::string aux_send_bus;
            float aux_send_level = 0.0f;
        };

        struct Listener2DState
        {
            Math::Vec2 position = Math::Vec2(0.0f);
            float pan_range = 520.0f;
        };

        struct Listener3DState
        {
            Math::Vec3 position = Math::Vec3(0.0f);
            Math::Vec3 forward = Math::Vec3(0.0f, 0.0f, -1.0f);
            Math::Vec3 right = Math::Vec3(1.0f, 0.0f, 0.0f);
            Math::Vec3 up = Math::Vec3(0.0f, 1.0f, 0.0f);
            Math::Vec3 velocity = Math::Vec3(0.0f);
        };

        class AudioServer
        {
        public:
            AudioServer();
            ~AudioServer();

            AudioServer(const AudioServer &) = delete;
            AudioServer &operator=(const AudioServer &) = delete;

            bool initialize(const AudioServerConfig &config = AudioServerConfig{});
            void shutdown();
            bool isInitialized() const { return initialized_; }

            uint32_t sampleRate() const { return sample_rate_; }
            uint32_t bufferFrames() const { return buffer_frames_; }
            bool isDeterministic() const { return deterministic_; }
            void setDeterministic(bool deterministic);
            // Host-level pause: output silence without changing voice, bus or playback state.
            void setSuspended(bool suspended);
            // Independent of any existing host pause, including for the hardware callback.
            void setSimulationSuspended(bool suspended);
            // Editor live audition override: permits audio preview even when simulation is suspended.
            void setPreviewMonitor(bool enabled);
            bool previewMonitor() const;
            bool hasHardwareDevice() const { return sdl_device_id_ != 0; }
            const std::string &driverName() const { return driver_name_; }

            // Master playback speed scale (Godot AudioServer::playback_speed_scale)
            float playbackSpeedScale() const;
            void setPlaybackSpeedScale(float scale);

            //------------------------------------------------------------------
            // Stream cache & loading
            //------------------------------------------------------------------
            using StreamLoadHook = std::function<AudioStreamPtr(const std::string &path, std::string *error)>;
            void setStreamLoadHook(StreamLoadHook hook);
            AudioStreamPtr loadStream(const std::string &path, bool cache = true, std::string *error = nullptr);
            void invalidateStream(const std::string &path);
            void clearStreamCache();
            uint64_t streamCacheBytes() const;
            void collectStreamMemoryStats(Assets::MemoryCategoryStats &out_stats,
                                          std::vector<Assets::ResidentResourceInfo> *out_items = nullptr) const;
            Assets::EvictionResult trimStreamCache(uint64_t max_bytes);

            //------------------------------------------------------------------
            // Bus Graph Management (index 0 is always "Master")
            //------------------------------------------------------------------
            int busCount() const;
            int getBusIndex(const std::string &name) const;
            std::string getBusName(int bus_idx) const;

            int addBus(const std::string &name = "", int at_position = -1);
            bool removeBus(int bus_idx);
            bool moveBus(int bus_idx, int to_idx);
            bool renameBus(int bus_idx, const std::string &new_name);

            std::string getBusSend(int bus_idx) const;
            bool setBusSend(int bus_idx, const std::string &send_bus_name);
            bool canBusSendTo(int bus_idx, const std::string &send_bus_name) const;

            float getBusVolumeDb(int bus_idx) const;
            void setBusVolumeDb(int bus_idx, float volume_db);

            bool isBusMute(int bus_idx) const;
            void setBusMute(int bus_idx, bool mute);

            bool isBusSolo(int bus_idx) const;
            void setBusSolo(int bus_idx, bool solo);

            bool isBusBypassingEffects(int bus_idx) const;
            void setBusBypassEffects(int bus_idx, bool bypass);

            BusDuckingConfig getBusDucking(int bus_idx) const;
            void setBusDucking(int bus_idx, const BusDuckingConfig &config);

            BusMeterSnapshot getBusMeter(int bus_idx) const;
            std::vector<BusMeterSnapshot> getAllBusMeters() const;

            //------------------------------------------------------------------
            // Bus Effects Chain
            //------------------------------------------------------------------
            int getBusEffectCount(int bus_idx) const;
            AudioEffectType getBusEffectType(int bus_idx, int effect_idx) const;
            std::string getBusEffectName(int bus_idx, int effect_idx) const;
            bool isBusEffectEnabled(int bus_idx, int effect_idx) const;
            void setBusEffectEnabled(int bus_idx, int effect_idx, bool enabled);

            int addBusEffect(int bus_idx, AudioEffectPtr effect, int at_position = -1);
            int addBusEffectByType(int bus_idx, AudioEffectType type, int at_position = -1);
            bool removeBusEffect(int bus_idx, int effect_idx);
            bool moveBusEffect(int bus_idx, int effect_idx, int to_idx);
            void clearBusEffects(int bus_idx);

            std::vector<EffectParamDesc> getBusEffectParamDescriptors(int bus_idx, int effect_idx) const;
            float getBusEffectParam(int bus_idx, int effect_idx, const std::string &key) const;
            bool setBusEffectParam(int bus_idx, int effect_idx, const std::string &key, float value);

            //------------------------------------------------------------------
            // Bus Layout Persistence (two-phase order-independent JSON)
            //------------------------------------------------------------------
            void resetDefaultBusLayout();
            std::string saveBusLayoutJson(int indent = 2) const;
            bool loadBusLayoutJson(const std::string &json_text, std::string *error = nullptr);
            bool saveBusLayoutFile(const std::string &path, std::string *error = nullptr) const;
            bool loadBusLayoutFile(const std::string &path, std::string *error = nullptr);
            std::string busLayoutPath() const;
            void setBusLayoutPath(const std::string &path);

            //------------------------------------------------------------------
            // Mix Snapshots & Smooth Crossfade Transitions
            //------------------------------------------------------------------
            void saveSnapshot(const std::string &name);
            bool removeSnapshot(const std::string &name);
            bool hasSnapshot(const std::string &name) const;
            std::vector<std::string> snapshotNames() const;
            bool getSnapshot(const std::string &name, AudioMixSnapshot &out) const;
            void setSnapshot(const AudioMixSnapshot &snapshot);
            bool applySnapshot(const std::string &name, float fade_seconds = 0.0f);
            std::string activeSnapshotName() const;
            bool isSnapshotTransitioning() const;
            float snapshotTransitionProgress() const;
            void advanceTransitions(float dt_seconds);

            // Bus rename / removal observer so ECS components stay in sync automatically
            using BusRemapCallback = std::function<void(const std::string &old_name, const std::string &new_name)>;
            void addBusRemapCallback(BusRemapCallback cb);
            void clearBusRemapCallbacks();

            //------------------------------------------------------------------
            // Listeners (2D & 3D)
            //------------------------------------------------------------------
            void setListener2D(const Listener2DState &state);
            Listener2DState listener2D() const;

            void setListener3D(const Listener3DState &state);
            Listener3DState listener3D() const;

            //------------------------------------------------------------------
            // Voice Playback Control (1D / 2D / 3D)
            //------------------------------------------------------------------
            VoiceId play(const AudioStreamPtr &stream, const VoiceParams &params = VoiceParams{});
            void stop(VoiceId voice_id);
            void stopAll();

            bool isPlaying(VoiceId voice_id, double *position_sec = nullptr) const;
            void setPaused(VoiceId voice_id, bool paused);
            bool isPaused(VoiceId voice_id) const;

            void seek(VoiceId voice_id, double position_sec);
            double playbackPosition(VoiceId voice_id) const;
            uint64_t voiceLoopCount(VoiceId voice_id) const;

            // Apply an optional seek in the same mixer transaction. False if the voice has ended.
            bool updateVoiceParams(VoiceId voice_id, const VoiceParams &params, double seek_sec = -1.0);
            bool getVoiceParams(VoiceId voice_id, VoiceParams &out_params) const;
            void setVoiceBus(VoiceId voice_id, const std::string &bus_name);
            void setVoiceVolumeDb(VoiceId voice_id, float volume_db);
            void setVoicePitchScale(VoiceId voice_id, float pitch_scale);
            void setVoiceLoop(VoiceId voice_id, bool loop);
            void setVoicePosition3D(VoiceId voice_id, const Math::Vec3 &pos, const Math::Vec3 &vel = Math::Vec3(0.0f));
            void setVoicePosition2D(VoiceId voice_id, const Math::Vec2 &pos);

            uint32_t activeVoiceCount() const;

            //------------------------------------------------------------------
            // Real-time Spectrum & Beat Queries
            //------------------------------------------------------------------
            SpectrumSnapshot busSpectrum(int bus_idx = 0) const;
            SpectrumSnapshot busSpectrumByName(const std::string &bus_name) const;
            float busMagnitudeForFrequencyRange(int bus_idx, float hz_begin, float hz_end, int mode = 1) const;

            //------------------------------------------------------------------
            // Mixing Entry Points (Deterministic / Test / Callback)
            //------------------------------------------------------------------
            // Advances exact sample count corresponding to `dt_seconds` (fractional
            // sub-sample accumulator guarantees drift-free lockstep over hours).
            void stepDeterministic(double dt_seconds, std::vector<StereoFrame> *captured_out = nullptr);
            // Silently advances meters/FFT/voices for Editor 3D viewport preview while suspended.
            void stepPreviewMeters(double dt_seconds);

            // Mixes an exact number of stereo frames immediately and returns them.
            void mixFrames(StereoFrame *out_frames, uint32_t frame_count);
            std::vector<StereoFrame> mixFramesToVector(uint32_t frame_count);

            uint64_t totalMixedFrames() const;
            uint64_t callbackCount() const;

        private:
            struct BusState
            {
                std::string name;
                std::string send; // "" for Master
                float volume_db = 0.0f;
                bool mute = false;
                bool solo = false;
                bool bypass_effects = false;

                BusDuckingConfig ducking{};
                float duck_env_db = 0.0f;

                std::vector<AudioEffectPtr> effects;
                std::vector<StereoFrame> mix_buffer;
                SpectrumAnalyzerProcessor analyzer;

                float peak_l_lin = 0.0f;
                float peak_r_lin = 0.0f;
                float rms_l_lin = 0.0f;
                float rms_r_lin = 0.0f;
            };

            struct VoiceState
            {
                VoiceId id = kInvalidVoiceId;
                AudioStreamPtr stream;
                AudioStreamPlaybackPtr playback;
                VoiceParams params;

                float prev_gain_l = 0.0f;
                float prev_gain_r = 0.0f;
                float prev_aux_gain_l = 0.0f;
                float prev_aux_gain_r = 0.0f;
                bool gain_initialized = false;

                // One-pole 3D air/cone high-frequency absorption filter state
                float lpf_state_l = 0.0f;
                float lpf_state_r = 0.0f;
            };

            struct SnapshotTransition
            {
                bool active = false;
                std::string target_name;
                AudioMixSnapshot from;
                AudioMixSnapshot to;
                float elapsed = 0.0f;
                float duration = 0.0f;
            };

            static void sdlAudioCallback(void *userdata, uint8_t *stream, int len);

            bool suspendedLocked() const { return suspended_ || (simulation_suspended_ && !preview_monitor_); }
            int findBusIndexLocked(const std::string &name) const;
            std::string makeUniqueBusNameLocked(const std::string &desired, int ignore_idx = -1) const;
            bool wouldCreateCycleLocked(int src_idx, int dst_idx) const;
            bool isDirectVoiceAudibleLocked(int bus_idx, bool any_solo) const;
            AudioMixSnapshot captureSnapshotLocked(const std::string &name) const;
            void applySnapshotInterpolatedLocked(const AudioMixSnapshot &from, const AudioMixSnapshot &to, float t);
            void advanceSnapshotTransitionLocked(float dt_seconds);
            void computeVoiceSpatialLocked(const VoiceState &v,
                                           float &out_gain_l,
                                           float &out_gain_r,
                                           float &out_pitch_mult,
                                           float &out_lpf_alpha) const;
            void mixBlockLocked(StereoFrame *out_frames, uint32_t frame_count, bool ignore_simulation_suspend = false);
            void notifyBusRemapUnlocked(const std::vector<BusRemapCallback> &cbs,
                                        const std::string &old_name,
                                        const std::string &new_name);

            mutable std::mutex mutex_;
            bool initialized_ = false;
            bool sdl_audio_inited_ = false;
            uint32_t sdl_device_id_ = 0;
            std::string driver_name_ = "offline";

            uint32_t sample_rate_ = kDefaultSampleRate;
            uint32_t buffer_frames_ = kDefaultMixBlockFrames;
            bool deterministic_ = false;
            bool suspended_ = false;
            bool simulation_suspended_ = false;
            bool preview_monitor_ = false;
            float playback_speed_scale_ = 1.0f;
            double deterministic_frame_accum_ = 0.0;
            double preview_frame_accum_ = 0.0;
            std::string current_bus_layout_path_;
            std::vector<AudioMixSnapshot> snapshots_;
            std::string active_snapshot_name_;
            SnapshotTransition snapshot_transition_{};

            std::vector<BusState> buses_;
            std::vector<VoiceState> voices_;
            std::vector<StereoFrame> voice_scratch_;
            VoiceId next_voice_id_ = 1;

            Listener2DState listener_2d_{};
            Listener3DState listener_3d_{};

            std::unordered_map<std::string, AudioStreamPtr> stream_cache_;
            mutable std::unordered_map<std::string, uint64_t> stream_lru_;
            mutable uint64_t stream_lru_clock_ = 0;
            uint64_t stream_peak_bytes_ = 0;
            size_t stream_evicted_items_ = 0;
            uint64_t stream_evicted_bytes_ = 0;
            StreamLoadHook stream_load_hook_;
            std::vector<BusRemapCallback> remap_callbacks_;

            uint64_t total_mixed_frames_ = 0;
            uint64_t callback_count_ = 0;
        };

    } // namespace Audio
} // namespace Genesis

#endif /* __GENESIS_AUDIO_SERVER_HPP__ */
